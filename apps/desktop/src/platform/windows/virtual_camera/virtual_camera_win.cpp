#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A00000B
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <objbase.h>
#include <sddl.h>
#include <winternl.h>

#if __has_include(<mfvirtualcamera.h>)
#include <mfvirtualcamera.h>
#else
// LLVM-MinGW used for local builds ships no Windows 11 virtual camera header.
// The ABI below mirrors the Windows SDK's mfvirtualcamera.h; the MSVC build
// includes the real SDK header.
enum MFVirtualCameraType { MFVirtualCameraType_SoftwareCameraSource = 0 };
enum MFVirtualCameraLifetime { MFVirtualCameraLifetime_Session = 0, MFVirtualCameraLifetime_System = 1 };
enum MFVirtualCameraAccess { MFVirtualCameraAccess_CurrentUser = 0, MFVirtualCameraAccess_AllUsers = 1 };
struct IMFVirtualCamera : public IMFAttributes {
  virtual HRESULT STDMETHODCALLTYPE AddDeviceSourceInfo(LPCWSTR info) = 0;
  virtual HRESULT STDMETHODCALLTYPE AddProperty(const void* key, ULONG type,
                                                 const BYTE* data, ULONG size) = 0;
  virtual HRESULT STDMETHODCALLTYPE AddRegistryEntry(LPCWSTR name, LPCWSTR subkey,
                                                      DWORD type, const BYTE* data,
                                                      ULONG size) = 0;
  virtual HRESULT STDMETHODCALLTYPE Start(IMFAsyncCallback* callback) = 0;
  virtual HRESULT STDMETHODCALLTYPE Stop() = 0;
  virtual HRESULT STDMETHODCALLTYPE Remove() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource** source) = 0;
};
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "features/devices/virtual_camera_backend.h"
#include "nv12_scaler.h"
#include "platform/windows/virtual_camera/vcam_dshow.h"
#include "platform/windows/virtual_camera/vcam_protocol.h"

namespace crossdesk {
bool PlatformVirtualCameraAvailable();

namespace {

constexpr GUID kSourceClsid = {0xd2f6a3c4, 0x7e1b, 0x4b8a,
                               {0x9c, 0x5d, 0x3f, 0x0e, 0x6a, 0x7b, 0x8c, 0x91}};
constexpr wchar_t kFriendlyName[] = L"CrossDesk Camera";
constexpr DWORD kMinBuildNumber = 22000;
constexpr DWORD kPipeBufferBytes = 512 * 1024;

using MfCreateVirtualCameraFn = HRESULT (WINAPI*)(
    MFVirtualCameraType, MFVirtualCameraLifetime, MFVirtualCameraAccess,
    LPCWSTR, LPCWSTR, const GUID*, UINT32, IMFVirtualCamera**);

std::wstring ClsidString(REFGUID clsid) {
  wchar_t buffer[64] = {};
  if (StringFromGUID2(clsid, buffer, static_cast<int>(std::size(buffer))) <= 0)
    return {};
  return buffer;
}

DWORD OsBuildNumber() {
  RTL_OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll) {
    auto get_version = reinterpret_cast<RtlGetVersionFn>(
        reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
    if (get_version && get_version(&version) == 0) return version.dwBuildNumber;
  }
  return 0;
}

MfCreateVirtualCameraFn ResolveCreateVirtualCamera() {
  static std::once_flag once;
  static MfCreateVirtualCameraFn function = nullptr;
  std::call_once(once, [] {
    HMODULE module = LoadLibraryW(L"mfsensorgroup.dll");
    if (!module) return;
    function = reinterpret_cast<MfCreateVirtualCameraFn>(
        reinterpret_cast<void*>(GetProcAddress(module, "MFCreateVirtualCamera")));
  });
  return function;
}

bool RegisteredDllReadable(REFGUID clsid) {
  const std::wstring clsid_text = ClsidString(clsid);
  if (clsid_text.empty()) return false;
  const std::wstring key =
      L"Software\\Classes\\CLSID\\" + clsid_text + L"\\InprocServer32";
  HKEY handle = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0,
                    KEY_READ | KEY_WOW64_64KEY, &handle) != ERROR_SUCCESS)
    return false;
  wchar_t value[MAX_PATH * 2] = {};
  DWORD type = 0;
  DWORD bytes = sizeof(value);
  const LONG result = RegQueryValueExW(handle, nullptr, nullptr, &type,
                                       reinterpret_cast<BYTE*>(value), &bytes);
  RegCloseKey(handle);
  if (result != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
    return false;
  std::wstring path(value);
  if (path.rfind(L"\\??\\", 0) == 0) path = path.substr(4);
  if (path.empty()) return false;
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool RegisteredSourceDllReadable() {
  return RegisteredDllReadable(kSourceClsid);
}

bool RegisteredDirectShowFilterReadable() {
  return RegisteredDllReadable(vcam::kDirectShowFilterClsid);
}

std::wstring PipeNameForCurrentSession() {
  DWORD session = 0;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return {};
  std::wstring name(vcam::kPipeNamePrefix);
  name += std::to_wstring(session);
  return name;
}

class WindowsVirtualCameraBackend final : public VirtualCameraBackend {
 public:
  ~WindowsVirtualCameraBackend() override { Close(); }

  bool Open(std::string* error) override {
    if (open_) return true;
    error_.clear();
    if (!PlatformVirtualCameraAvailable()) {
      SetError(error, "The CrossDesk virtual camera source is not available or not registered.");
      return false;
    }
    // Windows 11 uses a Media Foundation virtual camera source. Windows 10
    // falls back to a registered DirectShow video input filter that reads the
    // same frame pipe when a 64-bit application opens the camera.
    const bool use_media_foundation = OsBuildNumber() >= kMinBuildNumber;
    auto create = use_media_foundation ? ResolveCreateVirtualCamera() : nullptr;
    if (use_media_foundation && !create) {
      SetError(error, "MFCreateVirtualCamera is not available on this Windows version.");
      return false;
    }
    if (!StartPipeServer()) {
      SetError(error, "Cannot create the CrossDesk virtual camera pipe: " + LastErrorMessage());
      return false;
    }
    IMFVirtualCamera* camera = nullptr;
    if (use_media_foundation) {
      const std::wstring clsid = ClsidString(kSourceClsid);
      HRESULT hr = create(MFVirtualCameraType_SoftwareCameraSource,
                          MFVirtualCameraLifetime_Session,
                          MFVirtualCameraAccess_CurrentUser, kFriendlyName,
                          clsid.c_str(), nullptr, 0, &camera);
      if (SUCCEEDED(hr) && camera) hr = camera->Start(nullptr);
      if (FAILED(hr) || !camera) {
        if (camera) {
          camera->Remove();
          camera->Release();
        }
        StopPipeServer();
        SetError(error, "Cannot start the CrossDesk virtual camera: " + HrMessage(hr));
        return false;
      }
    }
    camera_ = camera;
    open_ = true;
    return true;
  }

  void Push(const uint8_t* nv12, size_t size, uint32_t width, uint32_t height,
            uint64_t) override {
    std::lock_guard push_lock(push_mutex_);
    if (!open_ || !nv12 || !width || !height || (width & 1) || (height & 1))
      return;
    const size_t expected = static_cast<size_t>(width) * height * 3 / 2;
    if (size != expected) return;
    auto frame = std::make_shared<Frame>();
    frame->width = vcam::kWireWidth;
    frame->height = vcam::kWireHeight;
    frame->bytes.resize(vcam::kWireFrameBytes);
    if (width == vcam::kWireWidth && height == vcam::kWireHeight) {
      std::memcpy(frame->bytes.data(), nv12, frame->bytes.size());
    } else {
      const uint8_t* y = nv12;
      const uint8_t* uv = nv12 + static_cast<size_t>(width) * height;
      uint8_t* dst_y = frame->bytes.data();
      uint8_t* dst_uv = frame->bytes.data() + static_cast<size_t>(vcam::kWireWidth) * vcam::kWireHeight;
      if (ScaleNv12ViaI420(y, static_cast<int>(width), uv, static_cast<int>(width),
                           static_cast<int>(width), static_cast<int>(height),
                           dst_y, static_cast<int>(vcam::kWireWidth),
                           dst_uv, static_cast<int>(vcam::kWireWidth),
                           static_cast<int>(vcam::kWireWidth),
                           static_cast<int>(vcam::kWireHeight),
                           libyuv::kFilterBilinear, &scale_scratch_) != 0)
        return;
    }
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    frame->qpc = static_cast<uint64_t>(qpc.QuadPart);
    std::lock_guard lock(mutex_);
    frame->sequence = ++next_sequence_;
    latest_ = std::move(frame);
  }

  void Close() override {
    if (camera_) {
      camera_->Stop();
      camera_->Remove();
      camera_->Release();
      camera_ = nullptr;
    }
    StopPipeServer();
    open_ = false;
    std::lock_guard lock(mutex_);
    latest_.reset();
  }

  bool IsOpen() const override { return open_; }

 private:
  struct Frame {
    std::vector<uint8_t> bytes;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t sequence = 0;
    uint64_t qpc = 0;
  };

  static void SetError(std::string* error, const std::string& message) {
    if (error) *error = message;
  }

  static std::string HrMessage(HRESULT hr) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(hr));
    return buffer;
  }

  static std::string LastErrorMessage() {
    return HrMessage(HRESULT_FROM_WIN32(GetLastError()));
  }

  bool CreatePipeInstance(HANDLE* handle, bool first) {
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;OW)", SDDL_REVISION_1,
            &descriptor, nullptr))
      return false;
    security.lpSecurityDescriptor = descriptor;
    DWORD flags = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (first) flags |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    HANDLE created = CreateNamedPipeW(
        pipe_name_.c_str(), flags,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        vcam::kMaxPipeInstances, kPipeBufferBytes, 4096, 0, &security);
    LocalFree(descriptor);
    if (created == INVALID_HANDLE_VALUE) return false;
    *handle = created;
    return true;
  }

  bool StartPipeServer() {
    pipe_name_ = PipeNameForCurrentSession();
    if (pipe_name_.empty()) return false;
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_) return false;
    std::vector<HANDLE> handles;
    for (uint32_t i = 0; i < vcam::kMaxPipeInstances; ++i) {
      HANDLE handle = INVALID_HANDLE_VALUE;
      if (!CreatePipeInstance(&handle, i == 0)) {
        for (HANDLE opened : handles) CloseHandle(opened);
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
        return false;
      }
      handles.push_back(handle);
    }
    running_.store(true);
    threads_.reserve(handles.size());
    for (HANDLE handle : handles)
      threads_.emplace_back([this, handle] { ServePipe(handle); });
    return true;
  }

  void StopPipeServer() {
    running_.store(false);
    if (stop_event_) SetEvent(stop_event_);
    for (auto& thread : threads_) {
      if (thread.joinable()) thread.join();
    }
    threads_.clear();
    if (stop_event_) {
      CloseHandle(stop_event_);
      stop_event_ = nullptr;
    }
  }

  bool WaitIo(HANDLE pipe, OVERLAPPED* overlapped, DWORD* transferred) {
    const HANDLE events[2] = {overlapped->hEvent, stop_event_};
    const DWORD wait = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    if (wait == WAIT_OBJECT_0) {
      *transferred = 0;
      return GetOverlappedResult(pipe, overlapped, transferred, FALSE) != 0;
    }
    CancelIoEx(pipe, overlapped);
    DWORD ignored = 0;
    GetOverlappedResult(pipe, overlapped, &ignored, TRUE);
    return false;
  }

  bool ReadAll(HANDLE pipe, void* data, DWORD bytes, OVERLAPPED* overlapped) {
    auto* cursor = static_cast<uint8_t*>(data);
    DWORD done = 0;
    while (done < bytes && running_.load()) {
      ResetEvent(overlapped->hEvent);
      DWORD read = 0;
      BOOL ok = ReadFile(pipe, cursor + done, bytes - done, &read, overlapped);
      DWORD error = ok ? ERROR_SUCCESS : GetLastError();
      if (!ok && error == ERROR_IO_PENDING) {
        if (!WaitIo(pipe, overlapped, &read)) return false;
      } else if (!ok) {
        return false;
      }
      if (!read) return false;
      done += read;
    }
    return done == bytes;
  }

  bool WriteAll(HANDLE pipe, const void* data, DWORD bytes, OVERLAPPED* overlapped) {
    const auto* cursor = static_cast<const uint8_t*>(data);
    DWORD done = 0;
    while (done < bytes && running_.load()) {
      ResetEvent(overlapped->hEvent);
      DWORD written = 0;
      BOOL ok = WriteFile(pipe, cursor + done, bytes - done, &written, overlapped);
      DWORD error = ok ? ERROR_SUCCESS : GetLastError();
      if (!ok && error == ERROR_IO_PENDING) {
        if (!WaitIo(pipe, overlapped, &written)) return false;
      } else if (!ok) {
        return false;
      }
      if (!written) return false;
      done += written;
    }
    return done == bytes;
  }

  bool ConnectPipe(HANDLE pipe, OVERLAPPED* overlapped) {
    ResetEvent(overlapped->hEvent);
    BOOL ok = ConnectNamedPipe(pipe, overlapped);
    if (ok) return true;
    const DWORD error = GetLastError();
    if (error == ERROR_PIPE_CONNECTED) return true;
    if (error != ERROR_IO_PENDING) return false;
    DWORD ignored = 0;
    return WaitIo(pipe, overlapped, &ignored);
  }

  void ServePipe(HANDLE pipe) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) {
      CloseHandle(pipe);
      return;
    }
    uint32_t last_sequence = 0;
    while (running_.load()) {
      if (!ConnectPipe(pipe, &overlapped)) break;
      uint32_t request = 0;
      while (running_.load() && ReadAll(pipe, &request, sizeof(request), &overlapped)) {
        if (request != vcam::kMagicRequest) break;
        std::shared_ptr<Frame> frame;
        {
          std::lock_guard lock(mutex_);
          frame = latest_;
        }
        vcam::FrameHeader header{};
        header.magic = vcam::kMagicFrame;
        header.version = static_cast<uint16_t>(vcam::kProtocolVersion);
        header.fourcc = vcam::kFourccNV12;
        header.width = vcam::kWireWidth;
        header.height = vcam::kWireHeight;
        header.stride = vcam::kWireWidth;
        header.fps_num = vcam::kWireFpsNum;
        header.fps_den = vcam::kWireFpsDen;
        std::vector<uint8_t> packet(sizeof(header));
        const bool has_frame = frame && frame->bytes.size() == vcam::kWireFrameBytes &&
                               frame->width == vcam::kWireWidth &&
                               frame->height == vcam::kWireHeight;
        // Send payload only when a new frame is available; otherwise return
        // an empty valid header so the source keeps its previous frame
        // without copying 460 KB per request.
        if (has_frame && frame->sequence != last_sequence) {
          header.flags = static_cast<uint16_t>(
              vcam::kFlagFrameValid | vcam::kFlagNewFrame);
          header.byte_length = static_cast<uint32_t>(frame->bytes.size());
          header.sequence = frame->sequence;
          header.timestamp_qpc = frame->qpc;
          std::memcpy(packet.data(), &header, sizeof(header));
          packet.insert(packet.end(), frame->bytes.begin(), frame->bytes.end());
          last_sequence = frame->sequence;
        } else {
          header.flags = 0;
          header.byte_length = 0;
          header.sequence = last_sequence;
          std::memcpy(packet.data(), &header, sizeof(header));
        }
        if (!WriteAll(pipe, packet.data(), static_cast<DWORD>(packet.size()), &overlapped))
          break;
      }
      if (!running_.load()) break;
      DisconnectNamedPipe(pipe);
    }
    CloseHandle(overlapped.hEvent);
    CloseHandle(pipe);
  }

  bool open_ = false;
  IMFVirtualCamera* camera_ = nullptr;
  std::wstring pipe_name_;
  HANDLE stop_event_ = nullptr;
  std::atomic<bool> running_{false};
  std::vector<std::thread> threads_;
  std::mutex mutex_;
  std::mutex push_mutex_;
  std::shared_ptr<Frame> latest_;
  uint32_t next_sequence_ = 0;
  std::vector<uint8_t> scale_scratch_;
  std::string error_;
};

}  // namespace

bool PlatformVirtualCameraAvailable() {
#if !defined(_WIN64) || !(defined(CROSSDESK_HAS_VIRTUAL_CAMERA) && CROSSDESK_HAS_VIRTUAL_CAMERA)
  return false;
#else
  if (OsBuildNumber() >= kMinBuildNumber)
    return ResolveCreateVirtualCamera() && RegisteredSourceDllReadable();
  return RegisteredDirectShowFilterReadable();
#endif
}

std::unique_ptr<VirtualCameraBackend> CreateVirtualCameraBackend() {
#if !defined(_WIN64) || !(defined(CROSSDESK_HAS_VIRTUAL_CAMERA) && CROSSDESK_HAS_VIRTUAL_CAMERA)
  return nullptr;
#else
  if (!PlatformVirtualCameraAvailable()) return nullptr;
  return std::make_unique<WindowsVirtualCameraBackend>();
#endif
}

}  // namespace crossdesk