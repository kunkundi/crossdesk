#include "process_audio_loopback.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <winternl.h>
#include <wrl.h>

#include <future>
#include <system_audio_format.h>
#include <vector>

#include "rd_log.h"

#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#endif

namespace crossdesk {
#ifdef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
namespace {
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::Event;

// Windows owns a reference until completion, including when our wait times out.
class ActivationCompletion final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
 public:
  Event ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
    SetEvent(ready.Get());
    return S_OK;
  }
};

HRESULT OpenProcessMix(IAudioClient** client) {
  AUDIOCLIENT_ACTIVATION_PARAMS params{};
  params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
  params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
  params.ProcessLoopbackParams.ProcessLoopbackMode =
      PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
  PROPVARIANT args{};
  args.vt = VT_BLOB;
  args.blob = {sizeof(params), reinterpret_cast<BYTE*>(&params)};
  auto completion = Microsoft::WRL::Make<ActivationCompletion>();
  if (!completion || !completion->ready.IsValid()) return E_OUTOFMEMORY;
  ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
  HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                           __uuidof(IAudioClient), &args, completion.Get(), &operation);
  if (FAILED(hr)) return hr;
  if (WaitForSingleObject(completion->ready.Get(), 3000) != WAIT_OBJECT_0)
    return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
  HRESULT activated;
  ComPtr<IUnknown> object;
  hr = operation->GetActivateResult(&activated, &object);
  if (FAILED(hr)) return hr;
  if (FAILED(activated)) return activated;
  return object ? object.CopyTo(client) : E_UNEXPECTED;
}

HRESULT CaptureProcessMix(HANDLE stop, const SpeakerCapturer::speaker_data_cb& callback,
                          std::promise<bool>& started, std::atomic<bool>& running) {
  ComPtr<IAudioClient> client;
  HRESULT hr = OpenProcessMix(&client);
  if (FAILED(hr)) return hr;
  WAVEFORMATEX pcm{WAVE_FORMAT_PCM, system_audio::kChannels, system_audio::kSampleRate,
                   system_audio::kSampleRate * system_audio::kBytesPerFrame,
                   system_audio::kBytesPerFrame, 16, 0};
  constexpr REFERENCE_TIME kBufferDuration = 20 * 10000;  // 20 ms in 100 ns units.
  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                          AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                              AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                          kBufferDuration, 0, &pcm, nullptr);
  if (FAILED(hr)) return hr;
  Event available(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!available.IsValid()) return HRESULT_FROM_WIN32(GetLastError());
  hr = client->SetEventHandle(available.Get());
  if (FAILED(hr)) return hr;
  ComPtr<IAudioCaptureClient> capture;
  hr = client->GetService(IID_PPV_ARGS(&capture));
  if (FAILED(hr)) return hr;
  hr = client->Start();
  if (FAILED(hr)) return hr;
  running = true;
  started.set_value(true);
  const HANDLE events[]{stop, available.Get()};
  std::vector<BYTE> silence;
  DWORD wait;
  while ((wait = WaitForMultipleObjects(2, events, FALSE, INFINITE)) == WAIT_OBJECT_0 + 1) {
    for (;;) {
      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD flags = 0;
      hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
      if (hr == AUDCLNT_S_BUFFER_EMPTY || FAILED(hr)) break;
      const size_t bytes = size_t(frames) * pcm.nBlockAlign;
      if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
        silence.resize(bytes);
        data = silence.data();
      }
      if (callback && data && bytes) callback(data, bytes, "audio");
      hr = capture->ReleaseBuffer(frames);
      if (FAILED(hr)) break;
    }
    if (FAILED(hr)) break;
  }
  client->Stop();
  return wait == WAIT_FAILED ? E_FAIL : hr;
}
}  // namespace
#endif

bool ProcessAudioLoopback::IsSupported() {
#ifdef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
  // Process loopback is available from Windows build 20348.
  using GetVersion = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  const auto get_version = reinterpret_cast<GetVersion>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  RTL_OSVERSIONINFOW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  return get_version && get_version(&version) == 0 && version.dwBuildNumber >= 20348;
#else
  return false;
#endif
}

bool ProcessAudioLoopback::Start(const SpeakerCapturer::speaker_data_cb& callback) {
#ifdef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
  if (IsRunning()) return true;
  if (!IsSupported()) return false;
  Stop();
  stop_.Attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!stop_.IsValid()) return false;
  std::promise<bool> started;
  auto ready = started.get_future();
  thread_ = std::thread([this, callback, started = std::move(started)]() mutable {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
      hr = CaptureProcessMix(stop_.Get(), callback, started, running_);
      CoUninitialize();
    }
    if (FAILED(hr))
      LOG_INFO("WASAPI process loopback ended, hr=0x{:08X}", static_cast<uint32_t>(hr));
    if (!running_.exchange(false)) started.set_value(false);
  });
  if (ready.get()) return true;
  Stop();
#endif
  return false;
}

void ProcessAudioLoopback::Stop() {
  if (thread_.joinable()) {
    SetEvent(stop_.Get());
    thread_.join();
  }
  stop_.Close();
}
}  // namespace crossdesk
