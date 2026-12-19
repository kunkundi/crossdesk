#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "features/devices/camera_capture_backend.h"

namespace crossdesk {
namespace {

template <typename T>
void SafeRelease(T** value) {
  if (*value) {
    (*value)->Release();
    *value = nullptr;
  }
}

std::string HrMessage(const char* what, HRESULT hr) {
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer), "%s (0x%08lX)", what,
                static_cast<unsigned long>(hr));
  return buffer;
}

constexpr uint32_t kMaxCameraWidth = 640;
constexpr uint32_t kMaxCameraHeight = 480;

class WindowsCameraCaptureBackend final : public CameraCaptureBackend {
 public:
  ~WindowsCameraCaptureBackend() override { Stop(); }

  bool Start(std::string* error) override {
    Stop();
    {
      std::lock_guard lock(mutex_);
      error_.clear();
      has_frame_ = false;
      latest_.clear();
    }
    running_.store(true);
    thread_ = std::thread([this] { Run(); });
    // Wait briefly for the thread to report a synchronous open failure.
    for (int i = 0; i < 100; ++i) {
      {
        std::lock_guard lock(mutex_);
        if (!error_.empty()) {
          if (error) *error = error_;
          return false;
        }
        if (opened_) return true;
      }
      if (!running_.load()) {
        std::lock_guard lock(mutex_);
        if (error) *error = error_.empty() ? "Cannot open the default camera." : error_;
        return false;
      }
      Sleep(10);
    }
    return true;
  }

  bool Drain(const FrameCallback& send, std::string* error) override {
    std::lock_guard lock(mutex_);
    if (!error_.empty()) {
      if (error) *error = error_;
      return false;
    }
    if (!has_frame_) return true;
    if (send) send(latest_.data(), latest_.size(), width_, height_);
    return true;
  }

  void Stop() override {
    if (!running_.exchange(false)) {
      if (thread_.joinable()) thread_.join();
      return;
    }
    {
      std::lock_guard lock(mutex_);
      if (active_reader_) active_reader_->Flush(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    }
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    opened_ = false;
    has_frame_ = false;
    latest_.clear();
  }

 private:
  void SetError(const std::string& error) {
    std::lock_guard lock(mutex_);
    if (error_.empty()) error_ = error;
  }

  HRESULT SetNv12Type(IMFSourceReader* reader, uint32_t width, uint32_t height) {
    IMFMediaType* type = nullptr;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) return hr;
    hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_FRAME_RATE, 30, 1);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) {
      hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, type);
    }
    SafeRelease(&type);
    return hr;
  }

  HRESULT OpenReader(IMFSourceReader** reader_out) {
    IMFAttributes* attributes = nullptr;
    HRESULT hr = MFCreateAttributes(&attributes, 1);
    if (FAILED(hr)) return hr;
    hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                             MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    if (SUCCEEDED(hr)) hr = MFEnumDeviceSources(attributes, &devices, &count);
    SafeRelease(&attributes);
    if (FAILED(hr) || !devices || !count) {
      if (devices) {
        for (UINT32 i = 0; i < count; ++i) SafeRelease(&devices[i]);
        CoTaskMemFree(devices);
      }
      return FAILED(hr) ? hr : E_FAIL;
    }

    IMFMediaSource* source = nullptr;
    for (UINT32 i = 0; i < count && !source; ++i) {
      if (SUCCEEDED(devices[i]->ActivateObject(IID_PPV_ARGS(&source))) && source)
        break;
    }
    for (UINT32 i = 0; i < count; ++i) SafeRelease(&devices[i]);
    CoTaskMemFree(devices);
    if (!source) return E_FAIL;

    IMFAttributes* reader_attributes = nullptr;
    hr = MFCreateAttributes(&reader_attributes, 2);
    if (SUCCEEDED(hr)) {
      reader_attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
      reader_attributes->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, FALSE);
      hr = MFCreateSourceReaderFromMediaSource(source, reader_attributes, reader_out);
    }
    SafeRelease(&reader_attributes);
    SafeRelease(&source);
    if (FAILED(hr) || !*reader_out) return FAILED(hr) ? hr : E_FAIL;

    IMFSourceReader* reader = *reader_out;
    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    hr = SetNv12Type(reader, kMaxCameraWidth, kMaxCameraHeight);
    if (FAILED(hr)) hr = SetNv12Type(reader, 320, 240);
    if (FAILED(hr)) {
      SafeRelease(reader_out);
      return hr;
    }

    IMFMediaType* current = nullptr;
    hr = reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current);
    uint32_t width = 0, height = 0;
    if (SUCCEEDED(hr)) {
      MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &width, &height);
      SafeRelease(&current);
    }
    if (FAILED(hr) || !width || !height || (width & 1) || (height & 1) ||
        width > kMaxCameraWidth || height > kMaxCameraHeight) {
      SafeRelease(reader_out);
      return hr;
    }
    width_ = width;
    height_ = height;
    return S_OK;
  }

  bool CopyNv12(IMFSample* sample) {
    IMFMediaBuffer* buffer = nullptr;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(hr) || !buffer) return false;

    IMF2DBuffer* buffer2d = nullptr;
    BYTE* scanline0 = nullptr;
    LONG pitch = 0;
    BYTE* raw = nullptr;
    DWORD max_length = 0, current_length = 0;
    bool locked2d = false;
    if (SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&buffer2d))) && buffer2d) {
      hr = buffer2d->Lock2D(&scanline0, &pitch);
      if (SUCCEEDED(hr) && scanline0 && pitch > 0) {
        raw = scanline0;
        locked2d = true;
      } else {
        if (SUCCEEDED(hr)) buffer2d->Unlock2D();
        SafeRelease(&buffer2d);
        hr = E_FAIL;
      }
    }
    if (!locked2d) {
      hr = buffer->Lock(&raw, &max_length, &current_length);
      if (FAILED(hr) || !raw) {
        SafeRelease(&buffer);
        return false;
      }
      pitch = static_cast<LONG>(width_);
    }
    const size_t y_bytes = static_cast<size_t>(width_) * height_;
    const size_t total = y_bytes + y_bytes / 2;
    const uint32_t stride = static_cast<uint32_t>(pitch);
    if (stride < width_) {
      if (locked2d) buffer2d->Unlock2D(); else buffer->Unlock();
      SafeRelease(&buffer2d);
      SafeRelease(&buffer);
      return false;
    }
    // Reject a buffer that does not hold the rows we are about to copy.
    const unsigned char* y_plane = raw;
    const unsigned char* uv_plane = raw + static_cast<size_t>(stride) * height_;
    {
      std::lock_guard lock(mutex_);
      latest_.resize(total);
      uint8_t* dst = latest_.data();
      for (uint32_t row = 0; row < height_; ++row)
        std::memcpy(dst + static_cast<size_t>(row) * width_,
                    y_plane + static_cast<size_t>(row) * stride, width_);
      uint8_t* uv_dst = dst + y_bytes;
      for (uint32_t row = 0; row < height_ / 2; ++row)
        std::memcpy(uv_dst + static_cast<size_t>(row) * width_,
                    uv_plane + static_cast<size_t>(row) * stride, width_);
      has_frame_ = true;
    }
    if (locked2d) buffer2d->Unlock2D(); else buffer->Unlock();
    SafeRelease(&buffer2d);
    SafeRelease(&buffer);
    return true;
  }

  void Run() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool com_initialized = SUCCEEDED(hr);
    hr = MFStartup(MF_VERSION);
    const bool mf_started = SUCCEEDED(hr);
    IMFSourceReader* reader = nullptr;
    if (!mf_started) {
      SetError(HrMessage("Cannot initialize Media Foundation", hr));
    } else if (FAILED(hr = OpenReader(&reader))) {
      SetError(HrMessage("Cannot open the default camera", hr));
    } else {
      {
        std::lock_guard lock(mutex_);
        opened_ = true;
        active_reader_ = reader;
      }
      RunLoop(reader);
      {
        std::lock_guard lock(mutex_);
        active_reader_ = nullptr;
      }
    }
    if (reader) SafeRelease(&reader);
    if (mf_started) MFShutdown();
    if (com_initialized) CoUninitialize();
    running_.store(false);
  }

  void RunLoop(IMFSourceReader* reader) {
    while (running_.load()) {
      DWORD stream_index = 0;
      DWORD flags = 0;
      LONGLONG timestamp = 0;
      IMFSample* sample = nullptr;
      HRESULT hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                      &stream_index, &flags, &timestamp, &sample);
      if (!running_.load()) {
        SafeRelease(&sample);
        break;
      }
      if (FAILED(hr)) {
        SetError(HrMessage("Camera capture failed", hr));
        SafeRelease(&sample);
        break;
      }
      if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
        SetError("The camera stopped delivering frames.");
        SafeRelease(&sample);
        break;
      }
      if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
        IMFMediaType* current = nullptr;
        if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current))) {
          uint32_t width = 0, height = 0;
          MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &width, &height);
          SafeRelease(&current);
          if (!width || !height || (width & 1) || (height & 1) ||
              width > kMaxCameraWidth || height > kMaxCameraHeight) {
            SetError("The camera switched to an unsupported resolution.");
            SafeRelease(&sample);
            break;
          }
          width_ = width;
          height_ = height;
        }
      }
      if (sample) {
        if (!CopyNv12(sample)) {
          SetError("Cannot read the camera frame format.");
          SafeRelease(&sample);
          break;
        }
      }
      SafeRelease(&sample);
    }
  }

  std::thread thread_;
  std::atomic<bool> running_{false};
  std::mutex mutex_;
  IMFSourceReader* active_reader_ = nullptr;
  std::vector<uint8_t> latest_;
  uint32_t width_ = kMaxCameraWidth;
  uint32_t height_ = kMaxCameraHeight;
  bool opened_ = false;
  bool has_frame_ = false;
  std::string error_;
};

}  // namespace

std::unique_ptr<CameraCaptureBackend> CreateCameraCaptureBackend() {
  return std::make_unique<WindowsCameraCaptureBackend>();
}

}  // namespace crossdesk
