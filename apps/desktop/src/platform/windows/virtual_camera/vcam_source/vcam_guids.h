#ifndef CROSSDESK_VCAM_SOURCE_VCAM_GUIDS_H_
#define CROSSDESK_VCAM_SOURCE_VCAM_GUIDS_H_

// Common Windows/Media Foundation includes plus the few declarations that the
// LLVM-MinGW headers do not ship (IMFMediaStream2, IMFSampleAllocatorControl
// and a handful of device-stream attributes). On MSVC the Windows SDK
// declarations are used directly; the GUID constants below are our own
// inline constexpr copies so both toolchains avoid DEFINE_GUID link symbols.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A00000B
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mferror.h>
#include <mftransform.h>
#include <propvarutil.h>
#include <ks.h>
#if defined(_MSC_VER)
#include <ksproxy.h>
#endif
#include <iterator>

#include <cstdint>
#include <cstring>

#include "vcam_protocol.h"

#if defined(__MINGW32__) || defined(__MINGW64__)
// ---------------------------------------------------------------------------
// MinGW compatibility declarations (official Windows SDK values).
// ---------------------------------------------------------------------------
#ifndef __IMFMediaStream2_INTERFACE_DEFINED__
#define __IMFMediaStream2_INTERFACE_DEFINED__
MIDL_INTERFACE("c5bc37d6-75c7-46a1-a132-81b5f723c20f")
IMFMediaStream2 : public IMFMediaStream
{
public:
    virtual HRESULT STDMETHODCALLTYPE SetStreamState(MF_STREAM_STATE value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStreamState(MF_STREAM_STATE* value) = 0;
};
#endif

#ifndef __IMFSampleAllocatorControl_INTERFACE_DEFINED__
#define __IMFSampleAllocatorControl_INTERFACE_DEFINED__
typedef enum MFSampleAllocatorUsage
{
    MFSampleAllocatorUsage_UsesProvidedAllocator = 0,
    MFSampleAllocatorUsage_UsesCustomAllocator = 1,
    MFSampleAllocatorUsage_DoesNotAllocate = 2
} MFSampleAllocatorUsage;

MIDL_INTERFACE("da62b958-3a38-4a97-bd27-149c640c0771")
IMFSampleAllocatorControl : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE SetDefaultAllocator(DWORD dwOutputStreamID, IUnknown* pAllocator) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAllocatorUsage(
        DWORD dwOutputStreamID, DWORD* pdwInputStreamID, MFSampleAllocatorUsage* peUsage) = 0;
};
#endif
#endif  // __MINGW32__ / __MINGW64__

namespace crossdesk::vcam {

// Frozen CLSID of the virtual camera media source (agreed with the host).
inline constexpr GUID kCLSIDCrossDeskVCam = {
    0xd2f6a3c4, 0x7e1b, 0x4b8a, {0x9c, 0x5d, 0x3f, 0x0e, 0x6a, 0x7b, 0x8c, 0x91}};

// Interface identifiers used by QueryInterface (no link-time GUID symbols).
inline constexpr GUID kIIDIUnknown = {
    0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
inline constexpr GUID kIIDIClassFactory = {
    0x00000001, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
inline constexpr GUID kIIDIMFAttributes = {
    0x2cd2d921, 0xc447, 0x44a7, {0xa1, 0x3c, 0x4a, 0xda, 0xbf, 0xc2, 0x47, 0xe3}};
inline constexpr GUID kIIDIMFActivate = {
    0x7fee9e9a, 0x4a89, 0x47a6, {0x89, 0x9c, 0xb6, 0xa5, 0x3a, 0x70, 0xfb, 0x67}};
inline constexpr GUID kIIDIMFMediaEventGenerator = {
    0x2cd0bd52, 0xbcd5, 0x4b89, {0xb6, 0x2c, 0xea, 0xdc, 0x0c, 0x03, 0x1e, 0x7d}};
inline constexpr GUID kIIDIMFMediaSource = {
    0x279a808d, 0xaec7, 0x40c8, {0x9c, 0x6b, 0xa6, 0xb4, 0x92, 0xc7, 0x8a, 0x66}};
inline constexpr GUID kIIDIMFMediaSourceEx = {
    0x3c9b2eb9, 0x86d5, 0x4514, {0xa3, 0x94, 0xf5, 0x66, 0x64, 0xf9, 0xf0, 0xd8}};
inline constexpr GUID kIIDIMFMediaStream = {
    0xd182108f, 0x4ec6, 0x443f, {0xaa, 0x42, 0xa7, 0x11, 0x06, 0xec, 0x82, 0x5f}};
inline constexpr GUID kIIDIMFMediaStream2 = {
    0xc5bc37d6, 0x75c7, 0x46a1, {0xa1, 0x32, 0x81, 0xb5, 0xf7, 0x23, 0xc2, 0x0f}};
inline constexpr GUID kIIDIMFGetService = {
    0xfa993888, 0x4383, 0x415a, {0xa9, 0x30, 0xdd, 0x47, 0x2a, 0x8c, 0xf6, 0xf7}};
inline constexpr GUID kIIDIMFSampleAllocatorControl = {
    0xda62b958, 0x3a38, 0x4a97, {0xbd, 0x27, 0x14, 0x9c, 0x64, 0x0c, 0x07, 0x71}};
inline constexpr GUID kIIDIMFVideoSampleAllocator = {
    0x86cbc910, 0xe533, 0x4751, {0x8e, 0x3b, 0xf1, 0x9b, 0x5b, 0x80, 0x6a, 0x03}};
inline constexpr GUID kIIDIMFVideoSampleAllocatorEx = {
    0x545b3a48, 0x3283, 0x4f62, {0x86, 0x6f, 0xa6, 0x2d, 0x8f, 0x59, 0x8f, 0x9f}};
inline constexpr GUID kIIDIKsControl = {
    0x28f54685, 0x06fd, 0x11d2, {0xb2, 0x7a, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96}};

// Media Foundation attribute keys not present in MinGW headers. Own copies
// with the official values are used on every toolchain.
inline constexpr GUID kGUIDMFFrameServerClientContextClientPid = {
    0x5f8d322e, 0x0fe4, 0x43e4, {0x9e, 0x50, 0xd8, 0x3e, 0xcd, 0x9f, 0xc2, 0xb8}};
inline constexpr GUID kGUIDMFVirtualCameraProvideAssociatedCameraSources = {
    0xf0273718, 0x4a4d, 0x4ac5, {0xa1, 0x5d, 0x30, 0x5e, 0xb5, 0xe9, 0x06, 0x67}};
inline constexpr GUID kGUIDMFVirtualCameraConfigurationAppPackageFamilyName = {
    0x658abe51, 0x8044, 0x462e, {0x97, 0xea, 0xe6, 0x76, 0xfd, 0x72, 0x05, 0x5f}};
inline constexpr GUID kGUIDMFDeviceStreamStreamCategory = {
    0x2939e7b8, 0xa62e, 0x4579, {0xb6, 0x74, 0xd4, 0x07, 0x3d, 0xfa, 0xbb, 0xba}};
inline constexpr GUID kGUIDMFDeviceStreamStreamId = {
    0x11bd5120, 0xd124, 0x446b, {0x88, 0xe6, 0x17, 0x06, 0x02, 0x57, 0xff, 0xf9}};
inline constexpr GUID kGUIDMFDeviceStreamFrameServerShared = {
    0x1cb378e9, 0xb279, 0x41d4, {0xaf, 0x97, 0x34, 0xa2, 0x43, 0xe6, 0x83, 0x20}};
inline constexpr GUID kGUIDMFDeviceStreamAttributeFrameSourceTypes = {
    0x17145fd1, 0x1b2b, 0x423c, {0x80, 0x01, 0x2b, 0x68, 0x33, 0xed, 0x35, 0x88}};
inline constexpr GUID kGUIDMFDeviceMftSensorProfileCollection = {
    0x36ebdc44, 0xb12c, 0x441b, {0x89, 0xf4, 0x08, 0xb2, 0xf4, 0x1a, 0x9c, 0xfc}};
inline constexpr GUID kGUIDPINNAMEVideoCapture = {
    0xfb6c4281, 0x0353, 0x11d1, {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}};
inline constexpr GUID kGUIDKSCameraProfileLegacy = {
    0xb4894d81, 0x62b7, 0x4eec, {0x87, 0x40, 0x80, 0x65, 0x8c, 0x4a, 0x9d, 0x3e}};
inline constexpr GUID kGUIDMFTTransformClsidAttribute = {
    0x6821c42b, 0x65a4, 0x4e82, {0x99, 0xbc, 0x9a, 0x88, 0x20, 0x5e, 0xcd, 0x0c}};
inline constexpr GUID kGUIDKSCameraProfileHighFrameRate = {
    0x566e6113, 0x8c35, 0x48e7, {0xb8, 0x9f, 0xd2, 0x3f, 0xdc, 0x12, 0x19, 0xdc}};
inline constexpr uint32_t kMFFrameSourceTypesColor = 1u;


#if (defined(__MINGW32__) || defined(__MINGW64__)) && !defined(_IKsControl_)
#define _IKsControl_
#ifndef __IKsControl_FWD_DEFINED__
#define __IKsControl_FWD_DEFINED__
#endif
MIDL_INTERFACE("28f54685-06fd-11d2-b27a-00a0c9223196")
IKsControl : public IUnknown
{
public:
    virtual NTSTATUS STDMETHODCALLTYPE KsProperty(PKSPROPERTY Property, ULONG PropertyLength, LPVOID PropertyData, ULONG DataLength, ULONG* BytesReturned) = 0;
    virtual NTSTATUS STDMETHODCALLTYPE KsMethod(PKSMETHOD Method, ULONG MethodLength, LPVOID MethodData, ULONG DataLength, ULONG* BytesReturned) = 0;
    virtual NTSTATUS STDMETHODCALLTYPE KsEvent(PKSEVENT Event, ULONG EventLength, LPVOID EventData, ULONG DataLength, ULONG* BytesReturned) = 0;
};
#endif

// ---------------------------------------------------------------------------
// Module lifetime: every COM object ctor/dtor and LockServer adjust this
// counter so DllCanUnloadNow never unloads while objects are alive.
// ---------------------------------------------------------------------------
extern LONG g_module_refs;
inline void ModuleAddRef() noexcept { ::InterlockedIncrement(&g_module_refs); }
inline void ModuleRelease() noexcept { ::InterlockedDecrement(&g_module_refs); }
inline LONG ModuleRefCount() noexcept { return ::InterlockedCompareExchange(&g_module_refs, 0, 0); }

// ---------------------------------------------------------------------------
// Minimal intrusive COM smart pointer (no WRL / WIL / C++/WinRT dependency).
// ---------------------------------------------------------------------------
template <typename T>
class ComPtr {
 public:
  ComPtr() noexcept = default;
  ComPtr(const ComPtr& other) noexcept : ptr_(other.ptr_) {
    if (ptr_) ptr_->AddRef();
  }
  ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
  ~ComPtr() { Reset(); }

  ComPtr& operator=(const ComPtr& other) noexcept {
    if (this != &other) {
      Reset();
      ptr_ = other.ptr_;
      if (ptr_) ptr_->AddRef();
    }
    return *this;
  }
  ComPtr& operator=(ComPtr&& other) noexcept {
    if (this != &other) {
      Reset();
      ptr_ = other.ptr_;
      other.ptr_ = nullptr;
    }
    return *this;
  }

  void Reset() noexcept {
    if (ptr_) {
      T* old = ptr_;
      ptr_ = nullptr;
      old->Release();
    }
  }
  T* Get() const noexcept { return ptr_; }
  T** Put() noexcept {
    Reset();
    return &ptr_;
  }
  T* operator->() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

  // Attach a freshly AddRef'd raw pointer (no additional AddRef).
  void Attach(T* ptr) noexcept {
    Reset();
    ptr_ = ptr;
  }
  // AddRef a raw pointer and store it.
  void CopyFrom(T* ptr) noexcept {
    if (ptr) ptr->AddRef();
    Reset();
    ptr_ = ptr;
  }
  // Hand ownership of the held reference to the caller.
  T* Detach() noexcept {
    T* ptr = ptr_;
    ptr_ = nullptr;
    return ptr;
  }
  // Copy the held pointer (AddRef'd) to an out parameter.
  HRESULT CopyTo(T** out) const noexcept {
    if (!out) return E_POINTER;
    *out = ptr_;
    if (ptr_) ptr_->AddRef();
    return ptr_ ? S_OK : E_FAIL;
  }

 private:
  T* ptr_ = nullptr;
};

template <typename T>
inline HRESULT QueryInterfaceSelf(T* self, REFIID riid, void** ppv) noexcept {
  if (!ppv) return E_POINTER;
  *ppv = self;
  self->AddRef();
  (void)riid;
  return S_OK;
}

}  // namespace crossdesk::vcam

#if defined(__MINGW32__) || defined(__MINGW64__)
struct SENSORPROFILEID {
  GUID Type;
  UINT32 Index;
  UINT32 Unused;
};
struct IMFSensorProfile : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetProfileId(SENSORPROFILEID* id) = 0;
  virtual HRESULT STDMETHODCALLTYPE AddProfileFilter(UINT32 stream_id, LPCWSTR filter) = 0;
  virtual HRESULT STDMETHODCALLTYPE IsMediaTypeSupported(UINT32 stream_id,
                                                         IMFMediaType* type,
                                                         BOOL* supported) = 0;
  virtual HRESULT STDMETHODCALLTYPE AddBlockedControl(LPCWSTR name) = 0;
};
struct IMFSensorProfileCollection : public IUnknown {
  virtual DWORD STDMETHODCALLTYPE GetProfileCount() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProfile(DWORD index, IMFSensorProfile** profile) = 0;
  virtual HRESULT STDMETHODCALLTYPE AddProfile(IMFSensorProfile* profile) = 0;
  virtual HRESULT STDMETHODCALLTYPE FindProfile(SENSORPROFILEID* id, IMFSensorProfile** profile) = 0;
  virtual void STDMETHODCALLTYPE RemoveProfileByIndex(DWORD index) = 0;
  virtual void STDMETHODCALLTYPE RemoveProfile(SENSORPROFILEID* id) = 0;
};
extern "C" HRESULT WINAPI MFCreateSensorProfile(REFGUID type, UINT32 index,
                                                LPCWSTR constraints,
                                                IMFSensorProfile** profile);
extern "C" HRESULT WINAPI MFCreateSensorProfileCollection(
    IMFSensorProfileCollection** collection);
#endif

#endif  // CROSSDESK_VCAM_SOURCE_VCAM_GUIDS_H_