#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A00000B
#endif
#include <windows.h>
#include <wtsapi32.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <objbase.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "vcam_guids.h"

namespace crossdesk::vcam {

LONG g_module_refs = 0;

namespace {

constexpr DWORD kFrameIntervalMs = 15;

template <typename T>
void SafeRelease(T** value) {
  if (*value) {
    (*value)->Release();
    *value = nullptr;
  }
}

HRESULT MakeNv12MediaType(IMFMediaType** out) {
  IMFMediaType* type = nullptr;
  HRESULT hr = MFCreateMediaType(&type);
  if (FAILED(hr)) return hr;
  hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, kWireWidth, kWireHeight);
  if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_DEFAULT_STRIDE, kWireWidth);
  if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
  if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_FRAME_RATE, kWireFpsNum, kWireFpsDen);
  if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
  if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_SAMPLE_SIZE, kWireFrameBytes);
  if (SUCCEEDED(hr))
    hr = type->SetUINT32(MF_MT_AVG_BITRATE,
                         kWireFrameBytes * 8 * kWireFpsNum);
  if (FAILED(hr)) {
    type->Release();
    return hr;
  }
  *out = type;
  return S_OK;
}

class AttributeStore {
 public:
  AttributeStore() { MFCreateAttributes(&attrs_, 0); }
  ~AttributeStore() { if (attrs_) attrs_->Release(); }
  HRESULT GetItem(REFGUID k, PROPVARIANT* v) { HRESULT hr = attrs_ ? attrs_->GetItem(k, v) : E_FAIL; return hr; }
  HRESULT GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) { return attrs_ ? attrs_->GetItemType(k, t) : E_FAIL; }
  HRESULT CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) { return attrs_ ? attrs_->CompareItem(k, v, r) : E_FAIL; }
  HRESULT Compare(IMFAttributes* a, MF_ATTRIBUTES_MATCH_TYPE m, BOOL* r) { HRESULT hr = attrs_ ? attrs_->Compare(a, m, r) : E_FAIL; return hr; }
  HRESULT GetUINT32(REFGUID k, UINT32* v) { HRESULT hr = attrs_ ? attrs_->GetUINT32(k, v) : E_FAIL; return hr; }
  HRESULT GetUINT64(REFGUID k, UINT64* v) { HRESULT hr = attrs_ ? attrs_->GetUINT64(k, v) : E_FAIL; return hr; }
  HRESULT GetDouble(REFGUID k, double* v) { return attrs_ ? attrs_->GetDouble(k, v) : E_FAIL; }
  HRESULT GetGUID(REFGUID k, GUID* v) { HRESULT hr = attrs_ ? attrs_->GetGUID(k, v) : E_FAIL; return hr; }
  HRESULT GetStringLength(REFGUID k, UINT32* n) { return attrs_ ? attrs_->GetStringLength(k, n) : E_FAIL; }
  HRESULT GetString(REFGUID k, LPWSTR v, UINT32 n, UINT32* l) { return attrs_ ? attrs_->GetString(k, v, n, l) : E_FAIL; }
  HRESULT GetAllocatedString(REFGUID k, LPWSTR* v, UINT32* l) { return attrs_ ? attrs_->GetAllocatedString(k, v, l) : E_FAIL; }
  HRESULT GetBlobSize(REFGUID k, UINT32* n) { return attrs_ ? attrs_->GetBlobSize(k, n) : E_FAIL; }
  HRESULT GetBlob(REFGUID k, UINT8* b, UINT32 n, UINT32* l) { return attrs_ ? attrs_->GetBlob(k, b, n, l) : E_FAIL; }
  HRESULT GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* n) { return attrs_ ? attrs_->GetAllocatedBlob(k, b, n) : E_FAIL; }
  HRESULT GetUnknown(REFGUID k, REFIID i, LPVOID* v) { HRESULT hr = attrs_ ? attrs_->GetUnknown(k, i, v) : E_FAIL; return hr; }
  HRESULT SetItem(REFGUID k, REFPROPVARIANT v) { return attrs_ ? attrs_->SetItem(k, v) : E_FAIL; }
  HRESULT DeleteItem(REFGUID k) { return attrs_ ? attrs_->DeleteItem(k) : E_FAIL; }
  HRESULT DeleteAllItems() { return attrs_ ? attrs_->DeleteAllItems() : E_FAIL; }
  HRESULT SetUINT32(REFGUID k, UINT32 v) { return attrs_ ? attrs_->SetUINT32(k, v) : E_FAIL; }
  HRESULT SetUINT64(REFGUID k, UINT64 v) { return attrs_ ? attrs_->SetUINT64(k, v) : E_FAIL; }
  HRESULT SetDouble(REFGUID k, double v) { return attrs_ ? attrs_->SetDouble(k, v) : E_FAIL; }
  HRESULT SetGUID(REFGUID k, REFGUID v) { return attrs_ ? attrs_->SetGUID(k, v) : E_FAIL; }
  HRESULT SetString(REFGUID k, LPCWSTR v) { return attrs_ ? attrs_->SetString(k, v) : E_FAIL; }
  HRESULT SetBlob(REFGUID k, const UINT8* b, UINT32 n) { return attrs_ ? attrs_->SetBlob(k, b, n) : E_FAIL; }
  HRESULT SetUnknown(REFGUID k, IUnknown* v) { return attrs_ ? attrs_->SetUnknown(k, v) : E_FAIL; }
  HRESULT LockStore() { return attrs_ ? attrs_->LockStore() : E_FAIL; }
  HRESULT UnlockStore() { return attrs_ ? attrs_->UnlockStore() : E_FAIL; }
  HRESULT GetCount(UINT32* n) { HRESULT hr = attrs_ ? attrs_->GetCount(n) : E_FAIL; return hr; }
  HRESULT GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) { HRESULT hr = attrs_ ? attrs_->GetItemByIndex(i, k, v) : E_FAIL; return hr; }
  HRESULT CopyAllItems(IMFAttributes* dest) { return attrs_ ? attrs_->CopyAllItems(dest) : E_FAIL; }
  IMFAttributes* Get() const { return attrs_; }
  HRESULT CopyTo(IMFAttributes** out) const {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!attrs_) return E_FAIL;
    attrs_->AddRef();
    *out = attrs_;
    return S_OK;
  }
 private:
  IMFAttributes* attrs_ = nullptr;
};

#define VCAM_ATTRIBUTE_METHODS \
  STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return attrs_.GetItem(k, v); } \
  STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { return attrs_.GetItemType(k, t); } \
  STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { return attrs_.CompareItem(k, v, r); } \
  STDMETHODIMP Compare(IMFAttributes* a, MF_ATTRIBUTES_MATCH_TYPE m, BOOL* r) override { return attrs_.Compare(a, m, r); } \
  STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return attrs_.GetUINT32(k, v); } \
  STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return attrs_.GetUINT64(k, v); } \
  STDMETHODIMP GetDouble(REFGUID k, double* v) override { return attrs_.GetDouble(k, v); } \
  STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { return attrs_.GetGUID(k, v); } \
  STDMETHODIMP GetStringLength(REFGUID k, UINT32* n) override { return attrs_.GetStringLength(k, n); } \
  STDMETHODIMP GetString(REFGUID k, LPWSTR v, UINT32 n, UINT32* l) override { return attrs_.GetString(k, v, n, l); } \
  STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* v, UINT32* l) override { return attrs_.GetAllocatedString(k, v, l); } \
  STDMETHODIMP GetBlobSize(REFGUID k, UINT32* n) override { return attrs_.GetBlobSize(k, n); } \
  STDMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 n, UINT32* l) override { return attrs_.GetBlob(k, b, n, l); } \
  STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* n) override { return attrs_.GetAllocatedBlob(k, b, n); } \
  STDMETHODIMP GetUnknown(REFGUID k, REFIID i, LPVOID* v) override { return attrs_.GetUnknown(k, i, v); } \
  STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return attrs_.SetItem(k, v); } \
  STDMETHODIMP DeleteItem(REFGUID k) override { return attrs_.DeleteItem(k); } \
  STDMETHODIMP DeleteAllItems() override { return attrs_.DeleteAllItems(); } \
  STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return attrs_.SetUINT32(k, v); } \
  STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return attrs_.SetUINT64(k, v); } \
  STDMETHODIMP SetDouble(REFGUID k, double v) override { return attrs_.SetDouble(k, v); } \
  STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return attrs_.SetGUID(k, v); } \
  STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return attrs_.SetString(k, v); } \
  STDMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 n) override { return attrs_.SetBlob(k, b, n); } \
  STDMETHODIMP SetUnknown(REFGUID k, IUnknown* v) override { return attrs_.SetUnknown(k, v); } \
  STDMETHODIMP LockStore() override { return attrs_.LockStore(); } \
  STDMETHODIMP UnlockStore() override { return attrs_.UnlockStore(); } \
  STDMETHODIMP GetCount(UINT32* n) override { return attrs_.GetCount(n); } \
  STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { return attrs_.GetItemByIndex(i, k, v); } \
  STDMETHODIMP CopyAllItems(IMFAttributes* d) override { return attrs_.CopyAllItems(d); }

// Pulls the newest NV12 frame from the host pipe in a worker thread.
class FramePipeClient {
 public:
  explicit FramePipeClient(std::wstring pipe_name) : pipe_name_(std::move(pipe_name)) {
    black_.assign(kWireFrameBytes, 0);
    for (size_t i = 0; i < kWireWidth * kWireHeight; ++i) black_[i] = 16;
    for (size_t i = kWireWidth * kWireHeight; i < black_.size(); ++i) black_[i] = 128;
  }
  ~FramePipeClient() { Stop(); }

  void Start() {
    if (running_.exchange(true)) return;
    thread_ = std::thread([this] { Run(); });
  }
  void Stop() {
    if (!running_.exchange(false)) {
      if (thread_.joinable()) thread_.join();
      return;
    }
    if (thread_.joinable()) {
      CancelSynchronousIo(thread_.native_handle());
      thread_.join();
    }
  }
  bool Read(std::vector<uint8_t>* out) {
    std::lock_guard lock(mutex_);
    if (has_frame_) {
      *out = latest_;
      return true;
    }
    *out = black_;
    return false;
  }

 private:
  bool Connect() {
    for (int attempt = 0; attempt < 3 && running_.load(); ++attempt) {
      handle_ = CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                            nullptr, OPEN_EXISTING, 0, nullptr);
      if (handle_ != INVALID_HANDLE_VALUE) return true;
      const DWORD error = GetLastError();
      if (error == ERROR_PIPE_BUSY) WaitNamedPipeW(pipe_name_.c_str(), 100);
      else std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
  }
  bool ReadExact(void* data, DWORD bytes) {
    auto* cursor = static_cast<uint8_t*>(data);
    DWORD done = 0;
    while (done < bytes) {
      DWORD got = 0;
      if (!ReadFile(handle_, cursor + done, bytes - done, &got, nullptr) || !got)
        return false;
      done += got;
    }
    return true;
  }
  bool WriteExact(const void* data, DWORD bytes) {
    const auto* cursor = static_cast<const uint8_t*>(data);
    DWORD done = 0;
    while (done < bytes) {
      DWORD sent = 0;
      if (!WriteFile(handle_, cursor + done, bytes - done, &sent, nullptr) || !sent)
        return false;
      done += sent;
    }
    return true;
  }
  void Run() {
    std::vector<uint8_t> payload;
    while (running_.load()) {
      if (!Connect()) {
        if (running_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        continue;
      }
      while (running_.load()) {
        const uint32_t request = kMagicRequest;
        if (!WriteExact(&request, sizeof(request))) break;
        FrameHeader header{};
        if (!ReadExact(&header, sizeof(header))) break;
        if (header.magic != kMagicFrame || header.version != kProtocolVersion ||
            header.byte_length > kMaxPayloadBytes) break;
        if ((header.flags & kFlagFrameValid) && header.byte_length) {
          payload.resize(header.byte_length);
          if (!ReadExact(payload.data(), header.byte_length)) break;
          if (IsValidFrameHeader(header)) {
            std::lock_guard lock(mutex_);
            latest_ = payload;
            has_frame_ = true;
          }
        }
        // The host returns the payload only for a new frame. Poll at roughly
        // twice the stream rate so RequestSample always has a recent frame
        // without busy-looping the pipe.
        if (running_.load()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(kFrameIntervalMs));
        }
      }
      if (handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
      }
      if (running_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  std::wstring pipe_name_;
  std::atomic<bool> running_{false};
  std::thread thread_;
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  std::mutex mutex_;
  std::vector<uint8_t> black_;
  std::vector<uint8_t> latest_;
  bool has_frame_ = false;
};

class MediaSource;

class MediaStream final : public IMFMediaStream2, public IKsControl {
 public:
  MediaStream(IMFMediaSource* source, std::wstring pipe_name)
      : source_(source), pipe_(std::move(pipe_name)) {
    if (source_) source_->AddRef();
    ModuleAddRef();
  }
  ~MediaStream() {
    Shutdown();
    if (source_) source_->Release();
    ModuleRelease();
  }
  HRESULT Initialize();
  HRESULT Start();
  HRESULT StopStream();
  void Shutdown();
  HRESULT GetAttributes(IMFAttributes** attributes) {
    if (!attributes) return E_POINTER;
    *attributes = nullptr;
    return attrs_.CopyTo(attributes);
  }
  HRESULT SetAllocator(IUnknown* allocator);
  MFSampleAllocatorUsage AllocatorUsage() const {
    return MFSampleAllocatorUsage_UsesProvidedAllocator;
  }
  MF_STREAM_STATE State() const { return state_; }

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override {
    return queue_ ? queue_->BeginGetEvent(callback, state) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override {
    return queue_ ? queue_->EndGetEvent(result, event) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override {
    return queue_ ? queue_->GetEvent(flags, event) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status,
                          const PROPVARIANT* value) override {
    return queue_ ? queue_->QueueEventParamVar(type, extended, status, value) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP GetMediaSource(IMFMediaSource** source) override {
    if (!source) return E_POINTER;
    *source = source_;
    if (*source) (*source)->AddRef();
    return source_ ? S_OK : MF_E_SHUTDOWN;
  }
  STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** descriptor) override {
    if (!descriptor) return E_POINTER;
    *descriptor = nullptr;
    if (!descriptor_) return MF_E_SHUTDOWN;
    descriptor_->AddRef();
    *descriptor = descriptor_;
    return S_OK;
  }
  STDMETHODIMP RequestSample(IUnknown* token) override;
  STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override;
  STDMETHODIMP GetStreamState(MF_STREAM_STATE* state) override {
    if (!state) return E_POINTER;
    *state = state_;
    return S_OK;
  }
  STDMETHODIMP_(NTSTATUS) KsProperty(PKSPROPERTY prop, ULONG, LPVOID, ULONG, ULONG* bytes) override {
    if (bytes) *bytes = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP_(NTSTATUS) KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG* bytes) override {
    if (bytes) *bytes = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP_(NTSTATUS) KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG* bytes) override {
    if (bytes) *bytes = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }

 private:
  std::atomic<ULONG> refs_{1};
  IMFMediaSource* source_ = nullptr;
  IMFStreamDescriptor* descriptor_ = nullptr;
  IMFMediaEventQueue* queue_ = nullptr;
  AttributeStore attrs_;
  FramePipeClient pipe_;
  IMFMediaType* media_type_ = nullptr;
  IMFVideoSampleAllocator* allocator_ = nullptr;
  MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
  LONGLONG last_timestamp_ = 0;
  std::mutex sample_mutex_;
};

#define VCAM_RELEASE_MEMBER(member) do { if (member) { (member)->Release(); (member) = nullptr; } } while (0)

HRESULT MediaStream::Initialize() {
  HRESULT hr = attrs_.SetGUID(kGUIDMFDeviceStreamStreamCategory, kGUIDPINNAMEVideoCapture);
  if (SUCCEEDED(hr)) hr = attrs_.SetUINT32(kGUIDMFDeviceStreamStreamId, 0);
  if (SUCCEEDED(hr)) hr = attrs_.SetUINT32(kGUIDMFDeviceStreamFrameServerShared, 1);
  if (SUCCEEDED(hr)) hr = attrs_.SetUINT32(kGUIDMFDeviceStreamAttributeFrameSourceTypes, kMFFrameSourceTypesColor);
  if (FAILED(hr)) return hr;
  IMFMediaType* type = nullptr;
  hr = MakeNv12MediaType(&type);
  if (FAILED(hr)) return hr;
  media_type_ = type;
  media_type_->AddRef();
  hr = MFCreateStreamDescriptor(0, 1, &type, &descriptor_);
  if (SUCCEEDED(hr) && descriptor_) {
    hr = descriptor_->SetGUID(kGUIDMFDeviceStreamStreamCategory, kGUIDPINNAMEVideoCapture);
    if (SUCCEEDED(hr)) hr = descriptor_->SetUINT32(kGUIDMFDeviceStreamStreamId, 0);
    if (SUCCEEDED(hr)) hr = descriptor_->SetUINT32(kGUIDMFDeviceStreamFrameServerShared, 1);
    if (SUCCEEDED(hr)) hr = descriptor_->SetUINT32(kGUIDMFDeviceStreamAttributeFrameSourceTypes, kMFFrameSourceTypesColor);
  }
  if (SUCCEEDED(hr) && descriptor_) {
    IMFMediaTypeHandler* handler = nullptr;
    hr = descriptor_->GetMediaTypeHandler(&handler);
    if (SUCCEEDED(hr) && handler) hr = handler->SetCurrentMediaType(type);
    if (handler) handler->Release();
  }
  type->Release();
  if (FAILED(hr)) return hr;
  hr = MFCreateEventQueue(&queue_);
  return hr;
}

HRESULT MediaStream::SetAllocator(IUnknown* allocator) {
  if (!allocator) return E_POINTER;
  if (state_ == MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
  IMFVideoSampleAllocator* typed = nullptr;
  HRESULT hr = allocator->QueryInterface(kIIDIMFVideoSampleAllocator, reinterpret_cast<void**>(&typed));
  if (FAILED(hr) || !typed) return FAILED(hr) ? hr : E_NOINTERFACE;
  VCAM_RELEASE_MEMBER(allocator_);
  allocator_ = typed;
  return S_OK;
}

HRESULT MediaStream::Start() {
  if (!queue_ || !media_type_) return MF_E_SHUTDOWN;
  if (state_ == MF_STREAM_STATE_RUNNING) return S_OK;
  if (!allocator_) {
    IMFVideoSampleAllocatorEx* own = nullptr;
    HRESULT hr = MFCreateVideoSampleAllocatorEx(kIIDIMFVideoSampleAllocatorEx, reinterpret_cast<void**>(&own));
    if (FAILED(hr) || !own) return FAILED(hr) ? hr : E_FAIL;
    hr = own->QueryInterface(kIIDIMFVideoSampleAllocator, reinterpret_cast<void**>(&allocator_));
    own->Release();
    if (FAILED(hr) || !allocator_) return FAILED(hr) ? hr : E_NOINTERFACE;
  }
  HRESULT hr = allocator_->InitializeSampleAllocator(10, media_type_);
  if (FAILED(hr)) return hr;
  pipe_.Start();
  state_ = MF_STREAM_STATE_RUNNING;
  hr = queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
  return hr;
}

HRESULT MediaStream::StopStream() {
  if (!queue_) return MF_E_SHUTDOWN;
  pipe_.Stop();
  if (state_ == MF_STREAM_STATE_STOPPED) return S_OK;
  state_ = MF_STREAM_STATE_STOPPED;
  return queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

void MediaStream::Shutdown() {
  pipe_.Stop();
  if (queue_) {
    queue_->Shutdown();
    VCAM_RELEASE_MEMBER(queue_);
  }
  VCAM_RELEASE_MEMBER(descriptor_);
  VCAM_RELEASE_MEMBER(source_);
  VCAM_RELEASE_MEMBER(media_type_);
  VCAM_RELEASE_MEMBER(allocator_);
  state_ = MF_STREAM_STATE_STOPPED;
}

HRESULT MediaStream::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  if (IsEqualGUID(riid, kIIDIUnknown)) {
    *ppv = static_cast<IMFMediaStream2*>(this);
  } else if (IsEqualGUID(riid, kIIDIMFMediaEventGenerator)) {
    *ppv = static_cast<IMFMediaEventGenerator*>(static_cast<IMFMediaStream2*>(this));
  } else if (IsEqualGUID(riid, kIIDIMFMediaStream)) {
    *ppv = static_cast<IMFMediaStream*>(static_cast<IMFMediaStream2*>(this));
  } else if (IsEqualGUID(riid, kIIDIMFMediaStream2)) {
    *ppv = static_cast<IMFMediaStream2*>(this);
  } else if (IsEqualGUID(riid, kIIDIKsControl)) {
    *ppv = static_cast<IKsControl*>(this);
  } else {
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}

HRESULT MediaStream::SetStreamState(MF_STREAM_STATE state) {
  switch (state) {
    case MF_STREAM_STATE_RUNNING: return Start();
    case MF_STREAM_STATE_STOPPED: return StopStream();
    case MF_STREAM_STATE_PAUSED: state_ = state; return S_OK;
    default: return MF_E_INVALID_STATE_TRANSITION;
  }
}

HRESULT MediaStream::RequestSample(IUnknown* token) {
  std::lock_guard lock(sample_mutex_);
  if (!queue_) return MF_E_SHUTDOWN;
  if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
  if (!allocator_) return E_FAIL;
  std::vector<uint8_t> frame;
  pipe_.Read(&frame);
  if (frame.size() != kWireFrameBytes) return E_FAIL;
  IMFSample* sample = nullptr;
  HRESULT hr = allocator_->AllocateSample(&sample);
  if (FAILED(hr) || !sample) return FAILED(hr) ? hr : E_FAIL;
  IMFMediaBuffer* buffer = nullptr;
  hr = sample->GetBufferByIndex(0, &buffer);
  if (SUCCEEDED(hr) && buffer) {
    BYTE* target = nullptr;
    DWORD capacity = 0;
    hr = buffer->Lock(&target, &capacity, nullptr);
    if (SUCCEEDED(hr) && target) {
      if (capacity < kWireFrameBytes) {
        hr = MF_E_BUFFERTOOSMALL;
      } else {
        std::memcpy(target, frame.data(), kWireFrameBytes);
      }
      buffer->Unlock();
      if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(kWireFrameBytes);
    }
    buffer->Release();
  }
  if (FAILED(hr)) {
    sample->Release();
    return hr;
  }
  LONGLONG now = static_cast<LONGLONG>(MFGetSystemTime());
  if (now <= last_timestamp_) now = last_timestamp_ + 1;
  last_timestamp_ = now;
  sample->SetSampleTime(now);
  sample->SetSampleDuration(10000000 / kWireFpsNum);
  if (token) sample->SetUnknown(MFSampleExtension_Token, token);
  hr = queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample);
  sample->Release();
  return hr;
}

class MediaSource final : public IMFMediaSourceEx,
                          public IMFGetService,
                          public IKsControl,
                          public IMFSampleAllocatorControl {
 public:
  explicit MediaSource(std::wstring pipe_name) : pipe_name_(std::move(pipe_name)) {
    ModuleAddRef();
  }
  ~MediaSource() {
    if (!shutdown_) Shutdown();
    if (queue_) VCAM_RELEASE_MEMBER(queue_);
    if (stream_) {
      stream_->Shutdown();
      stream_->Release();
      stream_ = nullptr;
    }
    VCAM_RELEASE_MEMBER(presentation_);
    ModuleRelease();
  }
  HRESULT Initialize(IMFAttributes* attributes);

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override {
    return queue_ ? queue_->BeginGetEvent(callback, state) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override {
    return queue_ ? queue_->EndGetEvent(result, event) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override {
    return queue_ ? queue_->GetEvent(flags, event) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status,
                          const PROPVARIANT* value) override {
    return queue_ ? queue_->QueueEventParamVar(type, extended, status, value) : MF_E_SHUTDOWN;
  }
  STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** descriptor) override {
    if (!descriptor) return E_POINTER;
    *descriptor = nullptr;
    if (!presentation_) return MF_E_SHUTDOWN;
    return presentation_->Clone(descriptor);
  }
  STDMETHODIMP GetCharacteristics(DWORD* characteristics) override {
    if (!characteristics) return E_POINTER;
    *characteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
  }
  STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
  STDMETHODIMP Shutdown() override;
  STDMETHODIMP Start(IMFPresentationDescriptor* descriptor, const GUID* time_format,
                     const PROPVARIANT* start_position) override;
  STDMETHODIMP Stop() override;
  STDMETHODIMP GetSourceAttributes(IMFAttributes** attributes) override {
    if (!attributes) return E_POINTER;
    *attributes = nullptr;
    if (shutdown_) return MF_E_SHUTDOWN;
    return attrs_.CopyTo(attributes);
  }
  STDMETHODIMP GetStreamAttributes(DWORD stream_id, IMFAttributes** attributes) override {
    if (!attributes) return E_POINTER;
    *attributes = nullptr;
    if (shutdown_) return MF_E_SHUTDOWN;
    if (stream_id != 0 || !stream_) return MF_E_NOT_FOUND;
    return stream_->GetAttributes(attributes);
  }
  STDMETHODIMP SetD3DManager(IUnknown*) override { return S_OK; }
  STDMETHODIMP GetService(REFGUID, REFIID, LPVOID* ppv) override {
    if (ppv) *ppv = nullptr;
    return MF_E_UNSUPPORTED_SERVICE;
  }
  STDMETHODIMP_(NTSTATUS) KsProperty(PKSPROPERTY prop, ULONG, LPVOID, ULONG, ULONG* bytes) override {
    if (bytes) *bytes = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP_(NTSTATUS) KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG* bytes) override {
    if (bytes) *bytes = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP_(NTSTATUS) KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG* bytes) override {
    if (bytes) *bytes = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
  }
  STDMETHODIMP SetDefaultAllocator(DWORD id, IUnknown* allocator) override {
    if (!allocator) return E_POINTER;
    if (shutdown_ || !stream_) return MF_E_SHUTDOWN;
    if (id != 0) return MF_E_NOT_FOUND;
    return stream_->SetAllocator(allocator);
  }
  STDMETHODIMP GetAllocatorUsage(DWORD stream_id, DWORD* input_stream_id,
                                  MFSampleAllocatorUsage* usage) override {
    if (!input_stream_id || !usage) return E_POINTER;
    if (shutdown_) return MF_E_SHUTDOWN;
    if (stream_id != 0) return MF_E_NOT_FOUND;
    *input_stream_id = stream_id;
    *usage = stream_->AllocatorUsage();
    return S_OK;
  }

 private:
  std::atomic<ULONG> refs_{1};
  std::wstring pipe_name_;
  AttributeStore attrs_;
  MediaStream* stream_ = nullptr;
  IMFPresentationDescriptor* presentation_ = nullptr;
  IMFMediaEventQueue* queue_ = nullptr;
  bool stream_started_ = false;
  bool shutdown_ = false;
};

HRESULT MediaSource::Initialize(IMFAttributes* attributes) {
  if (attributes) {
    HRESULT hr = attributes->CopyAllItems(attrs_.Get());
    if (FAILED(hr)) return hr;
  }
  IMFSensorProfileCollection* collection = nullptr;
  IMFSensorProfile* profile = nullptr;
  HRESULT phr = MFCreateSensorProfileCollection(&collection);
  if (SUCCEEDED(phr)) {
    phr = MFCreateSensorProfile(kGUIDKSCameraProfileLegacy, 0, nullptr, &profile);
    if (SUCCEEDED(phr) && profile) {
      phr = profile->AddProfileFilter(0, L"((RES==;FRT<=30,1;SUT==))");
      if (SUCCEEDED(phr)) phr = collection->AddProfile(profile);
      profile->Release(); profile = nullptr;
    }
    if (SUCCEEDED(phr)) phr = attrs_.SetUnknown(kGUIDMFDeviceMftSensorProfileCollection, collection);
    collection->Release(); collection = nullptr;
  }
  if (FAILED(phr)) return phr;
  stream_ = new MediaStream(this, pipe_name_);
  HRESULT hr = stream_->Initialize();
  if (FAILED(hr)) return hr;
  IMFStreamDescriptor* descriptor = nullptr;
  hr = stream_->GetStreamDescriptor(&descriptor);
  if (FAILED(hr) || !descriptor) return FAILED(hr) ? hr : E_FAIL;
  hr = MFCreatePresentationDescriptor(1, &descriptor, &presentation_);
  descriptor->Release();
  if (FAILED(hr)) return hr;
  return MFCreateEventQueue(&queue_);
}

HRESULT MediaSource::Shutdown() {
  if (shutdown_) return S_OK;
  shutdown_ = true;
  if (queue_) {
    queue_->Shutdown();
    VCAM_RELEASE_MEMBER(queue_);
  }
  if (stream_) {
    stream_->Shutdown();
    stream_->Release();
    stream_ = nullptr;
  }
  VCAM_RELEASE_MEMBER(presentation_);
  return S_OK;
}

HRESULT MediaSource::Start(IMFPresentationDescriptor* descriptor, const GUID* time_format,
                           const PROPVARIANT* start_position) {
  if (!descriptor || !start_position) return E_POINTER;
  if (time_format && !IsEqualGUID(*time_format, GUID_NULL)) return E_INVALIDARG;
  if (shutdown_ || !queue_ || !stream_) return MF_E_SHUTDOWN;
  DWORD count = 0;
  HRESULT hr = descriptor->GetStreamDescriptorCount(&count);
  if (FAILED(hr) || count != 1) return E_INVALIDARG;
  BOOL selected = FALSE;
  IMFStreamDescriptor* stream_descriptor = nullptr;
  hr = descriptor->GetStreamDescriptorByIndex(0, &selected, &stream_descriptor);
  if (FAILED(hr) || !stream_descriptor) return FAILED(hr) ? hr : E_FAIL;
  DWORD stream_id = 0;
  stream_descriptor->GetStreamIdentifier(&stream_id);
  stream_descriptor->Release();
  if (stream_id != 0) return E_INVALIDARG;
  if (selected) {
    hr = presentation_->SelectStream(0);
    if (FAILED(hr)) return hr;
    IUnknown* stream_unknown = nullptr;
    if (SUCCEEDED(stream_->QueryInterface(kIIDIUnknown, reinterpret_cast<void**>(&stream_unknown)))) {
      hr = queue_->QueueEventParamUnk(stream_started_ ? MEUpdatedStream : MENewStream,
                                      GUID_NULL, S_OK, stream_unknown);
      stream_unknown->Release();
      if (FAILED(hr)) return hr;
    }
    hr = stream_->Start();
    if (FAILED(hr)) return hr;
    stream_started_ = true;
  } else if (stream_started_) {
    presentation_->DeselectStream(0);
    hr = stream_->StopStream();
    if (FAILED(hr)) return hr;
    stream_started_ = false;
  }
  PROPVARIANT time;
  PropVariantInit(&time);
  time.vt = VT_I8;
  time.hVal.QuadPart = static_cast<LONGLONG>(MFGetSystemTime());
  hr = queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &time);
  return hr;
}

HRESULT MediaSource::Stop() {
  if (shutdown_ || !queue_ || !stream_) return MF_E_SHUTDOWN;
  if (stream_started_) {
    if (presentation_) presentation_->DeselectStream(0);
    stream_->StopStream();
    stream_started_ = false;
  }
  PROPVARIANT time;
  PropVariantInit(&time);
  time.vt = VT_I8;
  time.hVal.QuadPart = static_cast<LONGLONG>(MFGetSystemTime());
  return queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, &time);
}

HRESULT MediaSource::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  if (IsEqualGUID(riid, kIIDIUnknown) || IsEqualGUID(riid, kIIDIMFMediaSource) ||
      IsEqualGUID(riid, kIIDIMFMediaSourceEx) || IsEqualGUID(riid, kIIDIMFMediaEventGenerator)) {
    *ppv = static_cast<IMFMediaSourceEx*>(this);
  } else if (IsEqualGUID(riid, kIIDIMFGetService)) {
    *ppv = static_cast<IMFGetService*>(this);
  } else if (IsEqualGUID(riid, kIIDIKsControl)) {
    *ppv = static_cast<IKsControl*>(this);
  } else if (IsEqualGUID(riid, kIIDIMFSampleAllocatorControl)) {
    *ppv = static_cast<IMFSampleAllocatorControl*>(this);
  } else {
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}

void ModuleLock(bool lock) { if (lock) ModuleAddRef(); else ModuleRelease(); }

class Activator final : public IMFActivate {
 public:
  Activator() { ModuleAddRef(); }
  ~Activator() {
    // Frame Server may release the activator while it still holds the
    // activated media source. Only drop our reference here; Shutdown is the
    // media source's own lifecycle.
    if (source_) {
      source_->Release();
      source_ = nullptr;
    }
    ModuleRelease();
  }
  HRESULT Initialize();
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIIDIUnknown) || IsEqualGUID(riid, kIIDIMFAttributes)) {
      *ppv = static_cast<IMFAttributes*>(this);
    } else if (IsEqualGUID(riid, kIIDIMFActivate)) {
      *ppv = static_cast<IMFActivate*>(this);
    } else {
      *ppv = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP ActivateObject(REFIID riid, void** ppv) override;
  STDMETHODIMP ShutdownObject() override {
    std::lock_guard lock(source_mutex_);
    shutdown_.store(true);
    if (source_) {
      source_->Shutdown();
      source_->Release();
      source_ = nullptr;
    }
    return S_OK;
  }
  STDMETHODIMP DetachObject() override {
    std::lock_guard lock(source_mutex_);
    shutdown_.store(true);
    if (source_) {
      source_->Release();
      source_ = nullptr;
    }
    return S_OK;
  }
  VCAM_ATTRIBUTE_METHODS

 private:
  std::atomic<ULONG> refs_{1};
  std::mutex source_mutex_;
  AttributeStore attrs_;
  MediaSource* source_ = nullptr;
  std::atomic<bool> shutdown_{false};
};

HRESULT Activator::Initialize() {
  // The media source is created lazily in ActivateObject, after Frame Server
  // has populated this activation attribute store.
  return attrs_.SetUINT32(kGUIDMFVirtualCameraProvideAssociatedCameraSources, 1);
}

HRESULT Activator::ActivateObject(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  std::lock_guard lock(source_mutex_);
  if (shutdown_.load()) return MF_E_SHUTDOWN;
  if (!source_) {
    DWORD session = WTSGetActiveConsoleSessionId();
    UINT32 pid = 0;
    HRESULT attr_hr = attrs_.GetUINT32(kGUIDMFFrameServerClientContextClientPid, &pid);
    if (SUCCEEDED(attr_hr) && pid) {
      DWORD client_session = 0;
      if (ProcessIdToSessionId(pid, &client_session)) session = client_session;
    }
    std::wstring pipe_name(kPipeNamePrefix);
    pipe_name += std::to_wstring(session);
    MediaSource* source = new MediaSource(std::move(pipe_name));
    HRESULT hr = source->Initialize(attrs_.Get());
    if (FAILED(hr)) {
      source->Release();
      return hr;
    }
    source_ = source;
  }
  HRESULT hr = source_->QueryInterface(riid, ppv);
  return hr;
}

class ClassFactory final : public IClassFactory {
 public:
  ClassFactory() { ModuleAddRef(); }
  ~ClassFactory() { ModuleRelease(); }
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIIDIUnknown) || IsEqualGUID(riid, kIIDIClassFactory)) {
      *ppv = static_cast<IClassFactory*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    Activator* activator = new Activator();
    HRESULT hr = activator->Initialize();
    if (SUCCEEDED(hr)) hr = activator->QueryInterface(riid, ppv);
    activator->Release();
    return hr;
  }
  STDMETHODIMP LockServer(BOOL lock) override {
    ModuleLock(lock != FALSE);
    return S_OK;
  }

 private:
  std::atomic<ULONG> refs_{1};
};

}  // namespace

}  // namespace crossdesk::vcam

using namespace crossdesk::vcam;

namespace {

std::wstring ModulePath() {
  wchar_t path[MAX_PATH * 2] = {};
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&ModulePath), &module);
  const DWORD length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
  return length ? std::wstring(path, length) : std::wstring();
}

std::wstring ClsidKeyPath() {
  wchar_t text[64] = {};
  StringFromGUID2(kCLSIDCrossDeskVCam, text, static_cast<int>(std::size(text)));
  return std::wstring(L"Software\\Classes\\CLSID\\") + text;
}

}  // namespace

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (!IsEqualGUID(clsid, kCLSIDCrossDeskVCam)) return CLASS_E_CLASSNOTAVAILABLE;
  auto* factory = new ClassFactory();
  const HRESULT hr = factory->QueryInterface(riid, ppv);
  factory->Release();
  return hr;
}

STDAPI DllCanUnloadNow() { return crossdesk::vcam::ModuleRefCount() == 0 ? S_OK : S_FALSE; }

STDAPI DllRegisterServer() {
  const std::wstring path = ModulePath();
  if (path.empty()) return HRESULT_FROM_WIN32(GetLastError());
  const std::wstring key = ClsidKeyPath() + L"\\InprocServer32";
  HKEY handle = nullptr;
  LONG result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0,
                                KEY_WRITE | KEY_WOW64_64KEY, nullptr, &handle, nullptr);
  if (result != ERROR_SUCCESS) return HRESULT_FROM_WIN32(result);
  const DWORD bytes = static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t));
  result = RegSetValueExW(handle, nullptr, 0, REG_SZ,
                          reinterpret_cast<const BYTE*>(path.c_str()), bytes);
  const wchar_t* threading = L"Both";
  if (result == ERROR_SUCCESS) {
    result = RegSetValueExW(handle, L"ThreadingModel", 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(threading),
                            static_cast<DWORD>((wcslen(threading) + 1) * sizeof(wchar_t)));
  }
  RegCloseKey(handle);
  return HRESULT_FROM_WIN32(result);
}

STDAPI DllUnregisterServer() {
  const std::wstring key = ClsidKeyPath();
  const LONG result = RegDeleteTreeW(HKEY_LOCAL_MACHINE, key.c_str());
  return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND
             ? S_OK : HRESULT_FROM_WIN32(result);
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(module);
  }
  return TRUE;
}