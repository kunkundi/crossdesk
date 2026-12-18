#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dshow.h>
#include <strmif.h>
#include <uuids.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "vcam_dshow.h"
#include "vcam_protocol.h"

namespace crossdesk::vcam {
namespace {

constexpr uint32_t kFrameIntervalMs = 15;
constexpr size_t kWidth = kWireWidth;
constexpr size_t kHeight = kWireHeight;
constexpr size_t kNv12Bytes = kWireFrameBytes;
constexpr size_t kYuy2Bytes = kWidth * kHeight * 2;
constexpr size_t kRgb24Bytes = kWidth * kHeight * 3;
constexpr REFERENCE_TIME kFrameDuration = 333333;
constexpr GUID kAmPropsetPin = {
    0x9b00f101, 0x1567, 0x11d1, {0xb3, 0xf1, 0x00, 0xaa, 0x00, 0x37, 0x61, 0xc5}};
constexpr GUID kPinCategoryCapture = {
    0xfb6c4281, 0x0353, 0x11d1, {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}};
constexpr DWORD kAmPropertyPinCategory = 0;

std::atomic<long> g_live_objects{0};

void TrackObject() { g_live_objects.fetch_add(1, std::memory_order_relaxed); }
void UntrackObject() { g_live_objects.fetch_sub(1, std::memory_order_relaxed); }

std::wstring ModulePath() {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&ModulePath), &module) ||
      !module)
    return {};
  wchar_t buffer[MAX_PATH * 4] = {};
  const DWORD size = GetModuleFileNameW(module, buffer,
                                       static_cast<DWORD>(std::size(buffer)));
  if (!size || size >= std::size(buffer)) return {};
  return buffer;
}

std::wstring ClsidString() {
  wchar_t buffer[64] = {};
  if (StringFromGUID2(kDirectShowFilterClsid, buffer,
                      static_cast<int>(std::size(buffer))) <= 0)
    return {};
  return buffer;
}

size_t FrameBytesForSubtype(REFGUID subtype) {
  if (IsEqualGUID(subtype, MEDIASUBTYPE_YUY2)) return kYuy2Bytes;
  if (IsEqualGUID(subtype, MEDIASUBTYPE_NV12)) return kNv12Bytes;
  if (IsEqualGUID(subtype, MEDIASUBTYPE_RGB24)) return kRgb24Bytes;
  return 0;
}

bool SubtypeAt(int index, GUID* subtype) {
  if (!subtype) return false;
  switch (index) {
    case 0: *subtype = MEDIASUBTYPE_YUY2; return true;
    case 1: *subtype = MEDIASUBTYPE_NV12; return true;
    case 2: *subtype = MEDIASUBTYPE_RGB24; return true;
    default: return false;
  }
}

constexpr DWORD FourCc(char a, char b, char c, char d) {
  return static_cast<DWORD>(static_cast<BYTE>(a)) |
         (static_cast<DWORD>(static_cast<BYTE>(b)) << 8) |
         (static_cast<DWORD>(static_cast<BYTE>(c)) << 16) |
         (static_cast<DWORD>(static_cast<BYTE>(d)) << 24);
}

void FillVideoInfoHeader(VIDEOINFOHEADER* header, REFGUID subtype) {
  std::memset(header, 0, sizeof(*header));
  header->AvgTimePerFrame = kFrameDuration;
  header->rcSource = {0, 0, kWireWidth, kWireHeight};
  header->rcTarget = {0, 0, kWireWidth, kWireHeight};
  BITMAPINFOHEADER& bmi = header->bmiHeader;
  bmi.biSize = sizeof(BITMAPINFOHEADER);
  bmi.biWidth = kWireWidth;
  bmi.biHeight = kWireHeight;
  bmi.biPlanes = 1;
  if (IsEqualGUID(subtype, MEDIASUBTYPE_YUY2)) {
    bmi.biBitCount = 16;
    bmi.biCompression = FourCc('Y', 'U', 'Y', '2');
    bmi.biSizeImage = static_cast<DWORD>(kYuy2Bytes);
  } else if (IsEqualGUID(subtype, MEDIASUBTYPE_NV12)) {
    bmi.biBitCount = 12;
    bmi.biCompression = FourCc('N', 'V', '1', '2');
    bmi.biSizeImage = static_cast<DWORD>(kNv12Bytes);
  } else {
    bmi.biBitCount = 24;
    bmi.biCompression = BI_RGB;
    bmi.biSizeImage = static_cast<DWORD>(kRgb24Bytes);
  }
}

void ClearMediaType(AM_MEDIA_TYPE* type) {
  if (!type) return;
  if (type->cbFormat && type->pbFormat) CoTaskMemFree(type->pbFormat);
  if (type->pUnk) type->pUnk->Release();
  std::memset(type, 0, sizeof(*type));
}

bool CloneMediaType(AM_MEDIA_TYPE* destination, const AM_MEDIA_TYPE* source) {
  if (!destination || !source) return false;
  ClearMediaType(destination);
  *destination = *source;
  destination->pbFormat = nullptr;
  destination->pUnk = nullptr;
  if (source->cbFormat && source->pbFormat) {
    destination->pbFormat =
        static_cast<BYTE*>(CoTaskMemAlloc(source->cbFormat));
    if (!destination->pbFormat) {
      std::memset(destination, 0, sizeof(*destination));
      return false;
    }
    std::memcpy(destination->pbFormat, source->pbFormat, source->cbFormat);
  }
  if (source->pUnk) source->pUnk->AddRef();
  return true;
}

bool SupportedMediaType(const AM_MEDIA_TYPE* type) {
  if (!type || !IsEqualGUID(type->majortype, MEDIATYPE_Video) ||
      !IsEqualGUID(type->formattype, FORMAT_VideoInfo) ||
      type->cbFormat < sizeof(VIDEOINFOHEADER) || !type->pbFormat ||
      !FrameBytesForSubtype(type->subtype))
    return false;
  const auto* header =
      reinterpret_cast<const VIDEOINFOHEADER*>(type->pbFormat);
  return header->bmiHeader.biWidth == kWireWidth &&
         header->bmiHeader.biHeight == kWireHeight;
}

HRESULT BuildMediaType(REFGUID subtype, REFGUID current_subtype,
                       const VIDEOINFOHEADER* current_header,
                       AM_MEDIA_TYPE** out) {
  if (!out) return E_POINTER;
  *out = nullptr;
  const size_t frame_bytes = FrameBytesForSubtype(subtype);
  if (!frame_bytes) return E_INVALIDARG;
  auto* media_type = static_cast<AM_MEDIA_TYPE*>(
      CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
  if (!media_type) return E_OUTOFMEMORY;
  std::memset(media_type, 0, sizeof(*media_type));
  media_type->majortype = MEDIATYPE_Video;
  media_type->subtype = subtype;
  media_type->bFixedSizeSamples = TRUE;
  media_type->bTemporalCompression = FALSE;
  media_type->lSampleSize = static_cast<ULONG>(frame_bytes);
  media_type->formattype = FORMAT_VideoInfo;
  media_type->cbFormat = sizeof(VIDEOINFOHEADER);
  media_type->pbFormat =
      static_cast<BYTE*>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
  if (!media_type->pbFormat) {
    CoTaskMemFree(media_type);
    return E_OUTOFMEMORY;
  }
  if (IsEqualGUID(subtype, current_subtype) && current_header)
    std::memcpy(media_type->pbFormat, current_header, sizeof(VIDEOINFOHEADER));
  else
    FillVideoInfoHeader(reinterpret_cast<VIDEOINFOHEADER*>(media_type->pbFormat),
                        subtype);
  *out = media_type;
  return S_OK;
}

class VcamPipeClient {
 public:
  VcamPipeClient() {
    black_.assign(kNv12Bytes, 0);
    for (size_t i = 0; i < kWidth * kHeight; ++i) black_[i] = 16;
    for (size_t i = kWidth * kHeight; i < black_.size(); ++i) black_[i] = 128;
    DWORD session = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
      pipe_name_ = std::wstring(kPipeNamePrefix) + std::to_wstring(session);
    }
  }
  ~VcamPipeClient() { Stop(); }

  void Start() {
    if (pipe_name_.empty()) return;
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
  void Read(std::vector<uint8_t>* out) {
    std::lock_guard lock(mutex_);
    *out = has_frame_ ? latest_ : black_;
  }

 private:
  bool Connect() {
    for (int attempt = 0; attempt < 3 && running_.load(); ++attempt) {
      handle_ = CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                            nullptr, OPEN_EXISTING, 0, nullptr);
      if (handle_ != INVALID_HANDLE_VALUE) return true;
      if (GetLastError() == ERROR_PIPE_BUSY)
        WaitNamedPipeW(pipe_name_.c_str(), 100);
      else
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
  }
  bool ReadExact(void* data, DWORD bytes) {
    auto* cursor = static_cast<uint8_t*>(data);
    DWORD done = 0;
    while (done < bytes) {
      DWORD got = 0;
      if (!ReadFile(handle_, cursor + done, bytes - done, &got, nullptr) ||
          !got)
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
      if (!WriteFile(handle_, cursor + done, bytes - done, &sent, nullptr) ||
          !sent)
        return false;
      done += sent;
    }
    return true;
  }
  void Run() {
    std::vector<uint8_t> payload;
    while (running_.load()) {
      if (!Connect()) {
        if (running_.load())
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        continue;
      }
      while (running_.load()) {
        const uint32_t request = kMagicRequest;
        if (!WriteExact(&request, sizeof(request))) break;
        FrameHeader header{};
        if (!ReadExact(&header, sizeof(header))) break;
        if (header.magic != kMagicFrame ||
            header.version != kProtocolVersion ||
            header.byte_length > kMaxPayloadBytes)
          break;
        if ((header.flags & kFlagFrameValid) && header.byte_length) {
          payload.resize(header.byte_length);
          if (!ReadExact(payload.data(), header.byte_length)) break;
          if (IsValidFrameHeader(header)) {
            std::lock_guard lock(mutex_);
            latest_ = payload;
            has_frame_ = true;
          }
        }
        if (running_.load())
          std::this_thread::sleep_for(std::chrono::milliseconds(kFrameIntervalMs));
      }
      if (handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
      }
      if (running_.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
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

void Nv12ToYuy2(const uint8_t* nv12, uint8_t* out) {
  const uint8_t* y = nv12;
  const uint8_t* uv = nv12 + kWidth * kHeight;
  for (size_t row = 0; row < kHeight; ++row) {
    const uint8_t* y_row = y + row * kWidth;
    const uint8_t* uv_row = uv + (row / 2) * kWidth;
    uint8_t* dst = out + row * kWidth * 2;
    for (size_t col = 0; col < kWidth; col += 2) {
      dst[0] = y_row[col];
      dst[1] = uv_row[col];
      dst[2] = y_row[col + 1];
      dst[3] = uv_row[col + 1];
      dst += 4;
    }
  }
}

void Nv12ToRgb24BottomUp(const uint8_t* nv12, uint8_t* out) {
  const uint8_t* y = nv12;
  const uint8_t* uv = nv12 + kWidth * kHeight;
  for (size_t row = 0; row < kHeight; ++row) {
    const uint8_t* y_row = y + row * kWidth;
    const uint8_t* uv_row = uv + (row / 2) * kWidth;
    uint8_t* dst = out + (kHeight - 1 - row) * kWidth * 3;
    for (size_t col = 0; col < kWidth; ++col) {
      const int c = static_cast<int>(y_row[col]) - 16;
      const int d = static_cast<int>(uv_row[col & ~size_t(1)]) - 128;
      const int e = static_cast<int>(uv_row[(col & ~size_t(1)) + 1]) - 128;
      const int r = std::clamp((298 * c + 409 * e + 128) >> 8, 0, 255);
      const int g = std::clamp((298 * c - 100 * d - 208 * e + 128) >> 8, 0, 255);
      const int b = std::clamp((298 * c + 516 * d + 128) >> 8, 0, 255);
      dst[col * 3] = static_cast<uint8_t>(b);
      dst[col * 3 + 1] = static_cast<uint8_t>(g);
      dst[col * 3 + 2] = static_cast<uint8_t>(r);
    }
  }
}

class CrossDeskCameraPin;

class CrossDeskCameraFilter final : public IBaseFilter {
 public:
  CrossDeskCameraFilter();
  ~CrossDeskCameraFilter();

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP GetClassID(CLSID* pClassID) override;
  STDMETHODIMP Stop() override;
  STDMETHODIMP Pause() override;
  STDMETHODIMP Run(REFERENCE_TIME tStart) override;
  STDMETHODIMP GetState(DWORD dwMilliSecsTimeout, FILTER_STATE* State) override;
  STDMETHODIMP SetSyncSource(IReferenceClock* pClock) override;
  STDMETHODIMP GetSyncSource(IReferenceClock** pClock) override;
  STDMETHODIMP EnumPins(IEnumPins** ppEnum) override;
  STDMETHODIMP FindPin(LPCWSTR Id, IPin** ppPin) override;
  STDMETHODIMP QueryFilterInfo(FILTER_INFO* pInfo) override;
  STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName) override;
  STDMETHODIMP QueryVendorInfo(LPWSTR* pVendorInfo) override;

  IFilterGraph* Graph() const { return graph_; }

 private:
  std::atomic<long> refs_{1};
  CrossDeskCameraPin* pin_ = nullptr;
  IFilterGraph* graph_ = nullptr;
  std::wstring name_;
  FILTER_STATE state_ = State_Stopped;
};

class CrossDeskCameraPin final : public IPin,
                                public IAMStreamConfig,
                                public IKsPropertySet {
 public:
  explicit CrossDeskCameraPin(CrossDeskCameraFilter* filter);
  ~CrossDeskCameraPin();

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }

  STDMETHODIMP Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt) override;
  STDMETHODIMP ReceiveConnection(IPin* pConnector,
                                 const AM_MEDIA_TYPE* pmt) override;
  STDMETHODIMP Disconnect() override;
  STDMETHODIMP ConnectedTo(IPin** pPin) override;
  STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* pmt) override;
  STDMETHODIMP QueryPinInfo(PIN_INFO* pInfo) override;
  STDMETHODIMP QueryDirection(PIN_DIRECTION* pPinDir) override;
  STDMETHODIMP QueryId(LPWSTR* Id) override;
  STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* pmt) override;
  STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** ppEnum) override;
  STDMETHODIMP QueryInternalConnections(IPin** apPin, ULONG* nPin) override;
  STDMETHODIMP EndOfStream() override;
  STDMETHODIMP BeginFlush() override;
  STDMETHODIMP EndFlush() override;
  STDMETHODIMP NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop,
                          double dRate) override;

  STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt) override;
  STDMETHODIMP GetFormat(AM_MEDIA_TYPE** pmt) override;
  STDMETHODIMP GetNumberOfCapabilities(int* piCount, int* piSize) override;
  STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE** pmt,
                             BYTE* pSCC) override;

  STDMETHODIMP Set(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData,
                   DWORD cbInstanceData, LPVOID pPropData,
                   DWORD cbPropData) override;
  STDMETHODIMP Get(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData,
                   DWORD cbInstanceData, LPVOID pPropData, DWORD cbPropData,
                   DWORD* pcbReturned) override;
  STDMETHODIMP QuerySupported(REFGUID guidPropSet, DWORD dwPropID,
                              DWORD* pTypeSupport) override;

  void StartStreaming();
  void StopStreaming();
  void DetachFilter() { filter_ = nullptr; }

 private:
  void StreamLoop();
  bool ConvertFrame(const std::vector<uint8_t>& nv12, BYTE* destination,
                    size_t destination_size, size_t* written) const;

  std::atomic<long> refs_{1};
  CrossDeskCameraFilter* filter_ = nullptr;
  GUID subtype_ = MEDIASUBTYPE_YUY2;
  VIDEOINFOHEADER current_header_{};
  IPin* connected_ = nullptr;
  AM_MEDIA_TYPE connected_type_{};
  std::mutex state_mutex_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> streaming_{false};
  std::thread stream_thread_;
  VcamPipeClient pipe_;
};

CrossDeskCameraFilter::CrossDeskCameraFilter() : name_(kDirectShowFriendlyName) {
  TrackObject();
  pin_ = new (std::nothrow) CrossDeskCameraPin(this);
}

CrossDeskCameraFilter::~CrossDeskCameraFilter() {
  Stop();
  if (pin_) {
    pin_->DetachFilter();
    pin_->Release();
    pin_ = nullptr;
  }
  UntrackObject();
}

STDMETHODIMP CrossDeskCameraFilter::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IBaseFilter) ||
      IsEqualIID(riid, IID_IMediaFilter) || IsEqualIID(riid, IID_IPersist)) {
    *ppv = static_cast<IBaseFilter*>(this);
    AddRef();
    return S_OK;
  }
  return E_NOINTERFACE;
}

STDMETHODIMP CrossDeskCameraFilter::GetClassID(CLSID* pClassID) {
  if (!pClassID) return E_POINTER;
  *pClassID = kDirectShowFilterClsid;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::Stop() {
  state_ = State_Stopped;
  if (pin_) pin_->StopStreaming();
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::Pause() {
  state_ = State_Paused;
  if (pin_) pin_->StartStreaming();
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::Run(REFERENCE_TIME) {
  state_ = State_Running;
  if (pin_) pin_->StartStreaming();
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::GetState(DWORD, FILTER_STATE* State) {
  if (!State) return E_POINTER;
  *State = state_;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::SetSyncSource(IReferenceClock*) {
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::GetSyncSource(IReferenceClock** pClock) {
  if (!pClock) return E_POINTER;
  *pClock = nullptr;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::FindPin(LPCWSTR Id, IPin** ppPin) {
  if (!Id || !ppPin) return E_POINTER;
  *ppPin = nullptr;
  if (!pin_) return VFW_E_NOT_FOUND;
  if (_wcsicmp(Id, L"Output") != 0) return VFW_E_NOT_FOUND;
  *ppPin = pin_;
  pin_->AddRef();
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::QueryFilterInfo(FILTER_INFO* pInfo) {
  if (!pInfo) return E_POINTER;
  pInfo->pGraph = graph_;
  if (pInfo->pGraph) pInfo->pGraph->AddRef();
  std::wcsncpy(pInfo->achName, name_.c_str(), 127);
  pInfo->achName[127] = 0;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::JoinFilterGraph(IFilterGraph* pGraph,
                                                     LPCWSTR pName) {
  graph_ = pGraph;
  if (pName && *pName)
    name_ = pName;
  else
    name_ = kDirectShowFriendlyName;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraFilter::QueryVendorInfo(LPWSTR*) {
  return E_NOTIMPL;
}

class PinEnumerator final : public IEnumPins {
 public:
  explicit PinEnumerator(IPin* pin) : pin_(pin) {
    if (pin_) pin_->AddRef();
    TrackObject();
  }
  ~PinEnumerator() {
    if (pin_) pin_->Release();
    UntrackObject();
  }
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumPins)) {
      *ppv = static_cast<IEnumPins*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP Next(ULONG cPins, IPin** ppPins, ULONG* pcFetched) override {
    if (!ppPins || (cPins > 1 && !pcFetched)) return E_POINTER;
    ULONG fetched = 0;
    if (index_ == 0 && cPins > 0 && pin_) {
      ppPins[0] = pin_;
      pin_->AddRef();
      index_ = 1;
      fetched = 1;
    }
    if (pcFetched) *pcFetched = fetched;
    return fetched == cPins ? S_OK : S_FALSE;
  }
  STDMETHODIMP Skip(ULONG cPins) override {
    const ULONG next = index_ + cPins;
    if (next > 1) return S_FALSE;
    index_ = next;
    return S_OK;
  }
  STDMETHODIMP Reset() override {
    index_ = 0;
    return S_OK;
  }
  STDMETHODIMP Clone(IEnumPins** ppEnum) override {
    if (!ppEnum) return E_POINTER;
    auto* copy = new (std::nothrow) PinEnumerator(pin_);
    if (!copy) return E_OUTOFMEMORY;
    copy->index_ = index_;
    *ppEnum = copy;
    return S_OK;
  }

 private:
  std::atomic<long> refs_{1};
  IPin* pin_ = nullptr;
  ULONG index_ = 0;
};

STDMETHODIMP CrossDeskCameraFilter::EnumPins(IEnumPins** ppEnum) {
  if (!ppEnum) return E_POINTER;
  *ppEnum = nullptr;
  if (!pin_) return E_UNEXPECTED;
  auto* enumerator = new (std::nothrow) PinEnumerator(pin_);
  if (!enumerator) return E_OUTOFMEMORY;
  *ppEnum = enumerator;
  return S_OK;
}

class MediaTypeEnumerator final : public IEnumMediaTypes {
 public:
  explicit MediaTypeEnumerator(ULONG index = 0) : index_(index) { TrackObject(); }
  ~MediaTypeEnumerator() { UntrackObject(); }
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_IEnumMediaTypes)) {
      *ppv = static_cast<IEnumMediaTypes*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  STDMETHODIMP Next(ULONG cMediaTypes, AM_MEDIA_TYPE** ppMediaTypes,
                    ULONG* pcFetched) override {
    if (!ppMediaTypes || (cMediaTypes > 1 && !pcFetched)) return E_POINTER;
    ULONG fetched = 0;
    while (fetched < cMediaTypes) {
      GUID subtype{};
      if (!SubtypeAt(static_cast<int>(index_), &subtype)) break;
      AM_MEDIA_TYPE* media_type = nullptr;
      const HRESULT hr = BuildMediaType(subtype, GUID_NULL, nullptr, &media_type);
      if (FAILED(hr)) {
        for (ULONG i = 0; i < fetched; ++i) {
          ClearMediaType(ppMediaTypes[i]);
          CoTaskMemFree(ppMediaTypes[i]);
          ppMediaTypes[i] = nullptr;
        }
        if (pcFetched) *pcFetched = 0;
        return hr;
      }
      ppMediaTypes[fetched++] = media_type;
      ++index_;
    }
    if (pcFetched) *pcFetched = fetched;
    return fetched == cMediaTypes ? S_OK : S_FALSE;
  }
  STDMETHODIMP Skip(ULONG cMediaTypes) override {
    const ULONG next = index_ + cMediaTypes;
    if (next > 3) return S_FALSE;
    index_ = next;
    return S_OK;
  }
  STDMETHODIMP Reset() override {
    index_ = 0;
    return S_OK;
  }
  STDMETHODIMP Clone(IEnumMediaTypes** ppEnum) override {
    if (!ppEnum) return E_POINTER;
    auto* copy = new (std::nothrow) MediaTypeEnumerator(index_);
    if (!copy) return E_OUTOFMEMORY;
    *ppEnum = copy;
    return S_OK;
  }

 private:
  std::atomic<long> refs_{1};
  ULONG index_ = 0;
};

CrossDeskCameraPin::CrossDeskCameraPin(CrossDeskCameraFilter* filter)
    : filter_(filter) {
  TrackObject();
  FillVideoInfoHeader(&current_header_, subtype_);
}

CrossDeskCameraPin::~CrossDeskCameraPin() {
  StopStreaming();
  Disconnect();
  ClearMediaType(&connected_type_);
  UntrackObject();
}

STDMETHODIMP CrossDeskCameraPin::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IPin)) {
    *ppv = static_cast<IPin*>(this);
    AddRef();
    return S_OK;
  }
  if (IsEqualIID(riid, IID_IAMStreamConfig)) {
    *ppv = static_cast<IAMStreamConfig*>(this);
    AddRef();
    return S_OK;
  }
  if (IsEqualIID(riid, IID_IKsPropertySet)) {
    *ppv = static_cast<IKsPropertySet*>(this);
    AddRef();
    return S_OK;
  }
  return E_NOINTERFACE;
}

STDMETHODIMP CrossDeskCameraPin::Connect(IPin* pReceivePin,
                                         const AM_MEDIA_TYPE* pmt) {
  if (!pReceivePin) return E_POINTER;
  std::lock_guard lock(state_mutex_);
  if (connected_) return VFW_E_ALREADY_CONNECTED;
  AM_MEDIA_TYPE* chosen = nullptr;
  bool owns_chosen = false;
  if (pmt) {
    if (!SupportedMediaType(pmt)) return VFW_E_TYPE_NOT_ACCEPTED;
    chosen = const_cast<AM_MEDIA_TYPE*>(pmt);
  } else {
    const HRESULT hr =
        BuildMediaType(subtype_, subtype_, &current_header_, &chosen);
    if (FAILED(hr)) return hr;
    owns_chosen = true;
  }
  const HRESULT hr = pReceivePin->ReceiveConnection(this, chosen);
  if (SUCCEEDED(hr)) {
    connected_ = pReceivePin;
    connected_->AddRef();
    ClearMediaType(&connected_type_);
    CloneMediaType(&connected_type_, chosen);
  }
  if (owns_chosen) {
    ClearMediaType(chosen);
    CoTaskMemFree(chosen);
  }
  return hr;
}

STDMETHODIMP CrossDeskCameraPin::ReceiveConnection(IPin*,
                                                   const AM_MEDIA_TYPE*) {
  return E_UNEXPECTED;
}

STDMETHODIMP CrossDeskCameraPin::Disconnect() {
  StopStreaming();
  IPin* peer = nullptr;
  {
    std::lock_guard lock(state_mutex_);
    peer = connected_;
    connected_ = nullptr;
  }
  ClearMediaType(&connected_type_);
  if (peer) {
    peer->Disconnect();
    peer->Release();
  }
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::ConnectedTo(IPin** pPin) {
  if (!pPin) return E_POINTER;
  std::lock_guard lock(state_mutex_);
  *pPin = connected_;
  if (*pPin) (*pPin)->AddRef();
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::ConnectionMediaType(AM_MEDIA_TYPE* pmt) {
  if (!pmt) return E_POINTER;
  std::lock_guard lock(state_mutex_);
  if (!connected_) return VFW_E_NOT_CONNECTED;
  if (!CloneMediaType(pmt, &connected_type_)) return E_OUTOFMEMORY;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::QueryPinInfo(PIN_INFO* pInfo) {
  if (!pInfo) return E_POINTER;
  pInfo->pFilter = filter_ ? static_cast<IBaseFilter*>(filter_) : nullptr;
  if (pInfo->pFilter) pInfo->pFilter->AddRef();
  pInfo->dir = PINDIR_OUTPUT;
  std::wcsncpy(pInfo->achName, L"Output", 127);
  pInfo->achName[127] = 0;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::QueryDirection(PIN_DIRECTION* pPinDir) {
  if (!pPinDir) return E_POINTER;
  *pPinDir = PINDIR_OUTPUT;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::QueryId(LPWSTR* Id) {
  if (!Id) return E_POINTER;
  const size_t bytes = (std::wcslen(L"Output") + 1) * sizeof(wchar_t);
  auto* copy = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
  if (!copy) return E_OUTOFMEMORY;
  std::memcpy(copy, L"Output", bytes);
  *Id = copy;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::QueryAccept(const AM_MEDIA_TYPE* pmt) {
  return SupportedMediaType(pmt) ? S_OK : S_FALSE;
}

STDMETHODIMP CrossDeskCameraPin::EnumMediaTypes(IEnumMediaTypes** ppEnum) {
  if (!ppEnum) return E_POINTER;
  auto* enumerator = new (std::nothrow) MediaTypeEnumerator(0);
  if (!enumerator) return E_OUTOFMEMORY;
  *ppEnum = enumerator;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::QueryInternalConnections(IPin**, ULONG*) {
  return E_NOTIMPL;
}

STDMETHODIMP CrossDeskCameraPin::EndOfStream() { return S_OK; }
STDMETHODIMP CrossDeskCameraPin::BeginFlush() { return S_OK; }
STDMETHODIMP CrossDeskCameraPin::EndFlush() { return S_OK; }
STDMETHODIMP CrossDeskCameraPin::NewSegment(REFERENCE_TIME, REFERENCE_TIME,
                                           double) {
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::SetFormat(AM_MEDIA_TYPE* pmt) {
  if (!pmt) return E_POINTER;
  if (!SupportedMediaType(pmt)) return VFW_E_INVALIDMEDIATYPE;
  std::lock_guard lock(state_mutex_);
  if (connected_) return VFW_E_ALREADY_CONNECTED;
  subtype_ = pmt->subtype;
  std::memcpy(&current_header_, pmt->pbFormat, sizeof(VIDEOINFOHEADER));
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::GetFormat(AM_MEDIA_TYPE** pmt) {
  if (!pmt) return E_POINTER;
  *pmt = nullptr;
  std::lock_guard lock(state_mutex_);
  return BuildMediaType(subtype_, subtype_, &current_header_, pmt);
}

STDMETHODIMP CrossDeskCameraPin::GetNumberOfCapabilities(int* piCount,
                                                         int* piSize) {
  if (!piCount || !piSize) return E_POINTER;
  *piCount = 3;
  *piSize = sizeof(VIDEO_STREAM_CONFIG_CAPS);
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::GetStreamCaps(int iIndex,
                                              AM_MEDIA_TYPE** pmt,
                                              BYTE* pSCC) {
  if (!pmt) return E_POINTER;
  *pmt = nullptr;
  GUID subtype{};
  if (!SubtypeAt(iIndex, &subtype)) return E_INVALIDARG;
  const HRESULT hr = BuildMediaType(subtype, subtype_, &current_header_, pmt);
  if (FAILED(hr)) return hr;
  if (pSCC) {
    auto* caps = reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS*>(pSCC);
    std::memset(caps, 0, sizeof(*caps));
    caps->guid = FORMAT_VideoInfo;
    caps->VideoStandard = 0;
    caps->InputSize = {static_cast<LONG>(kWidth), static_cast<LONG>(kHeight)};
    caps->MinCroppingSize = caps->InputSize;
    caps->MaxCroppingSize = caps->InputSize;
    caps->MinOutputSize = caps->InputSize;
    caps->MaxOutputSize = caps->InputSize;
    caps->MinFrameInterval = kFrameDuration;
    caps->MaxFrameInterval = kFrameDuration;
    const LONG bytes_per_second =
        static_cast<LONG>(FrameBytesForSubtype(subtype) * 30);
    caps->MinBitsPerSecond = bytes_per_second * 8;
    caps->MaxBitsPerSecond = bytes_per_second * 8;
  }
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID,
                                     DWORD) {
  return E_NOTIMPL;
}

STDMETHODIMP CrossDeskCameraPin::Get(REFGUID guidPropSet, DWORD dwPropID,
                                     LPVOID, DWORD, LPVOID pPropData,
                                     DWORD cbPropData, DWORD* pcbReturned) {
  if (!pcbReturned) return E_POINTER;
  if (!IsEqualGUID(guidPropSet, kAmPropsetPin) ||
      dwPropID != kAmPropertyPinCategory)
    return E_NOTIMPL;
  *pcbReturned = sizeof(GUID);
  if (!pPropData) return S_OK;
  if (cbPropData < sizeof(GUID)) return E_INVALIDARG;
  *static_cast<GUID*>(pPropData) = kPinCategoryCapture;
  return S_OK;
}

STDMETHODIMP CrossDeskCameraPin::QuerySupported(REFGUID guidPropSet,
                                                DWORD dwPropID,
                                                DWORD* pTypeSupport) {
  if (!pTypeSupport) return E_POINTER;
  if (!IsEqualGUID(guidPropSet, kAmPropsetPin) ||
      dwPropID != kAmPropertyPinCategory)
    return E_NOTIMPL;
  *pTypeSupport = 1;  // KSPROPERTY_SUPPORT_GET
  return S_OK;
}

void CrossDeskCameraPin::StartStreaming() {
  if (streaming_.exchange(true)) return;
  {
    std::lock_guard lock(state_mutex_);
    if (!connected_) {
      streaming_.store(false);
      return;
    }
  }
  stop_.store(false);
  pipe_.Start();
  stream_thread_ = std::thread([this] { StreamLoop(); });
}

void CrossDeskCameraPin::StopStreaming() {
  stop_.store(true);
  if (stream_thread_.joinable()) stream_thread_.join();
  if (streaming_.exchange(false)) pipe_.Stop();
}

bool CrossDeskCameraPin::ConvertFrame(const std::vector<uint8_t>& nv12,
                                      BYTE* destination,
                                      size_t destination_size,
                                      size_t* written) const {
  if (!destination || nv12.size() < kNv12Bytes) return false;
  if (IsEqualGUID(connected_type_.subtype, MEDIASUBTYPE_YUY2)) {
    if (destination_size < kYuy2Bytes) return false;
    Nv12ToYuy2(nv12.data(), destination);
    *written = kYuy2Bytes;
    return true;
  }
  if (IsEqualGUID(connected_type_.subtype, MEDIASUBTYPE_NV12)) {
    if (destination_size < kNv12Bytes) return false;
    std::memcpy(destination, nv12.data(), kNv12Bytes);
    *written = kNv12Bytes;
    return true;
  }
  if (IsEqualGUID(connected_type_.subtype, MEDIASUBTYPE_RGB24)) {
    if (destination_size < kRgb24Bytes) return false;
    Nv12ToRgb24BottomUp(nv12.data(), destination);
    *written = kRgb24Bytes;
    return true;
  }
  return false;
}

void CrossDeskCameraPin::StreamLoop() {
  const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  IMemInputPin* input = nullptr;
  IMemAllocator* allocator = nullptr;
  std::vector<uint8_t> nv12;
  REFERENCE_TIME timestamp = 0;
  bool first = true;
  {
    std::lock_guard lock(state_mutex_);
    if (connected_) connected_->QueryInterface(IID_IMemInputPin,
                                                reinterpret_cast<void**>(&input));
  }
  if (input) {
    HRESULT hr = input->GetAllocator(&allocator);
    if (FAILED(hr) || !allocator) {
      if (allocator) {
        allocator->Release();
        allocator = nullptr;
      }
      hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr,
                            CLSCTX_INPROC_SERVER, IID_IMemAllocator,
                            reinterpret_cast<void**>(&allocator));
    }
    if (FAILED(hr)) allocator = nullptr;
  }
  if (input && allocator) {
    input->NotifyAllocator(allocator, FALSE);
    ALLOCATOR_PROPERTIES requested{};
    requested.cBuffers = 4;
    requested.cbBuffer = static_cast<long>(kRgb24Bytes);
    requested.cbAlign = 1;
    requested.cbPrefix = 0;
    ALLOCATOR_PROPERTIES actual{};
    HRESULT hr = allocator->SetProperties(&requested, &actual);
    if (SUCCEEDED(hr)) hr = allocator->Commit();
    if (SUCCEEDED(hr)) {
      auto next = std::chrono::steady_clock::now();
      while (!stop_.load()) {
        pipe_.Read(&nv12);
        IMediaSample* sample = nullptr;
        hr = allocator->GetBuffer(&sample, nullptr, nullptr, 0);
        if (FAILED(hr) || !sample) break;
        BYTE* pointer = nullptr;
        size_t written = 0;
        hr = sample->GetPointer(&pointer);
        const size_t sample_size = sample->GetSize();
        if (SUCCEEDED(hr) && pointer && sample_size > 0 &&
            ConvertFrame(nv12, pointer, sample_size, &written)) {
          sample->SetActualDataLength(static_cast<long>(written));
          REFERENCE_TIME start = timestamp;
          REFERENCE_TIME end = timestamp + kFrameDuration;
          timestamp += kFrameDuration;
          sample->SetTime(&start, &end);
          sample->SetSyncPoint(TRUE);
          sample->SetDiscontinuity(first ? TRUE : FALSE);
          first = false;
          sample->SetMediaType(&connected_type_);
          hr = input->Receive(sample);
        } else {
          hr = E_FAIL;
        }
        sample->Release();
        if (FAILED(hr)) break;
        next += std::chrono::milliseconds(33);
        const auto now = std::chrono::steady_clock::now();
        if (next > now) {
          const auto wait = std::min(
              std::chrono::duration_cast<std::chrono::milliseconds>(next - now),
              std::chrono::milliseconds(10));
          std::this_thread::sleep_for(wait);
        } else {
          next = now;
        }
      }
      allocator->Decommit();
    }
  }
  if (allocator) allocator->Release();
  if (input) input->Release();
  if (SUCCEEDED(init)) CoUninitialize();
}

class CrossDeskClassFactory final : public IClassFactory {
 public:
  CrossDeskClassFactory() { TrackObject(); }
  ~CrossDeskClassFactory() { UntrackObject(); }
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
      *ppv = static_cast<IClassFactory*>(this);
      AddRef();
      return S_OK;
    }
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
    auto* filter = new (std::nothrow) CrossDeskCameraFilter();
    if (!filter) return E_OUTOFMEMORY;
    const HRESULT hr = filter->QueryInterface(riid, ppv);
    filter->Release();
    return hr;
  }
  STDMETHODIMP LockServer(WINBOOL lock) override {
    if (lock)
      g_live_objects.fetch_add(1, std::memory_order_relaxed);
    else
      g_live_objects.fetch_sub(1, std::memory_order_relaxed);
    return S_OK;
  }

 private:
  std::atomic<long> refs_{1};
};

HRESULT WriteComRegistration() {
  const std::wstring module = ModulePath();
  const std::wstring clsid = ClsidString();
  if (module.empty() || clsid.empty()) return E_FAIL;
  const std::wstring key =
      L"SOFTWARE\\Classes\\CLSID\\" + clsid + L"\\InprocServer32";
  HKEY handle = nullptr;
  LSTATUS status = RegCreateKeyExW(
      HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
      KEY_WRITE | KEY_WOW64_64KEY, nullptr, &handle, nullptr);
  if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
  status = RegSetValueExW(handle, nullptr, 0, REG_SZ,
                          reinterpret_cast<const BYTE*>(module.c_str()),
                          static_cast<DWORD>((module.size() + 1) * sizeof(wchar_t)));
  if (status == ERROR_SUCCESS) {
    const wchar_t threading[] = L"Both";
    status = RegSetValueExW(
        handle, L"ThreadingModel", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(threading), sizeof(threading));
  }
  RegCloseKey(handle);
  if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
  IFilterMapper2* mapper = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr,
                                CLSCTX_INPROC_SERVER, IID_IFilterMapper2,
                                reinterpret_cast<void**>(&mapper));
  if (FAILED(hr) || !mapper) return FAILED(hr) ? hr : E_FAIL;
  REGFILTER2 filter{};
  filter.dwVersion = 1;
  filter.dwMerit = MERIT_DO_NOT_USE;
  hr = mapper->RegisterFilter(kDirectShowFilterClsid, kDirectShowFriendlyName,
                              nullptr, &CLSID_VideoInputDeviceCategory,
                              nullptr, &filter);
  mapper->Release();
  return hr;
}

HRESULT RemoveComRegistration() {
  IFilterMapper2* mapper = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr,
                                 CLSCTX_INPROC_SERVER, IID_IFilterMapper2,
                                 reinterpret_cast<void**>(&mapper))) &&
      mapper) {
    mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, nullptr,
                             kDirectShowFilterClsid);
    mapper->Release();
  }
  const std::wstring clsid = ClsidString();
  if (!clsid.empty()) {
    const std::wstring key = L"SOFTWARE\\Classes\\CLSID\\" + clsid;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, key.c_str());
  }
  return S_OK;
}

}  // namespace
}  // namespace crossdesk::vcam

using namespace crossdesk::vcam;

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (!IsEqualCLSID(rclsid, kDirectShowFilterClsid)) return CLASS_E_CLASSNOTAVAILABLE;
  auto* factory = new (std::nothrow) CrossDeskClassFactory();
  if (!factory) return E_OUTOFMEMORY;
  const HRESULT hr = factory->QueryInterface(riid, ppv);
  factory->Release();
  return hr;
}

STDAPI DllCanUnloadNow() {
  return g_live_objects.load(std::memory_order_relaxed) == 0 ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer() {
  HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool uninit = SUCCEEDED(init);
  if (init == RPC_E_CHANGED_MODE) init = S_OK;
  if (FAILED(init)) return init;
  const HRESULT hr = WriteComRegistration();
  if (uninit) CoUninitialize();
  return hr;
}

STDAPI DllUnregisterServer() {
  HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool uninit = SUCCEEDED(init);
  if (init == RPC_E_CHANGED_MODE) init = S_OK;
  if (FAILED(init)) return init;
  const HRESULT hr = RemoveComRegistration();
  if (uninit) CoUninitialize();
  return hr;
}