#include "platform/instance_activation.h"
#include "common/recent_shortcut.h"
#include "platform/single_instance.h"
#include "platform/windows/service/named_pipe_deadline.h"

#include <sddl.h>

#include <utility>
#include <vector>

namespace crossdesk::platform {
namespace {

constexpr wchar_t kWindowClass[] = L"CrossDesk.InstanceActivationWindow";
constexpr wchar_t kActivationMessage[] = L"CrossDesk.ActivateMainWindow.v1";
constexpr ULONGLONG kStartupWaitMs = 5000;
constexpr DWORD kShortcutSize = 32;
using pipe_deadline_detail::Handle;

std::wstring ShortcutPipe(DWORD pid) {
  return L"\\\\.\\pipe\\CrossDesk.Shortcut.v1." + std::to_wstring(pid);
}

// A window name alone does not authenticate its owner. Keep portable and
// installed copies separate, even if their single-instance lease is shared.
bool SameClient(DWORD pid) {
  Handle peer(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!peer.value) return false;
  struct Identity {
    TOKEN_STATISTICS stats{};
    TOKEN_ELEVATION elevation{};
    DWORD session = 0;
    std::wstring image;
  } ours, theirs;
  const auto identity = [](HANDLE process, Identity& id) {
    Handle token;
    DWORD bytes = 0, size = 32768;
    id.image.resize(size);
    if (!OpenProcessToken(process, TOKEN_QUERY, &token.value) ||
        !GetTokenInformation(token.value, TokenStatistics, &id.stats, sizeof(id.stats), &bytes) ||
        !GetTokenInformation(token.value, TokenSessionId, &id.session, sizeof(id.session), &bytes) ||
        !GetTokenInformation(token.value, TokenElevation, &id.elevation, sizeof(id.elevation), &bytes) ||
        !QueryFullProcessImageNameW(process, 0, id.image.data(), &size)) return false;
    id.image.resize(size);
    return true;
  };
  return identity(GetCurrentProcess(), ours) && identity(peer.value, theirs) &&
         ours.session == theirs.session &&
         ours.elevation.TokenIsElevated == theirs.elevation.TokenIsElevated &&
         ours.stats.AuthenticationId.HighPart == theirs.stats.AuthenticationId.HighPart &&
         ours.stats.AuthenticationId.LowPart == theirs.stats.AuthenticationId.LowPart &&
         !_wcsicmp(ours.image.c_str(), theirs.image.c_str());
}

std::wstring ActivationWindowName(const std::string& application,
                                  std::string& error, std::wstring* user_sid = nullptr) {
  if (!ValidInstanceApplication(application)) {
    error = "Invalid activation application name";
    return {};
  }
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    error =
        "Cannot read activation user token: " + std::to_string(GetLastError());
    return {};
  }
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<unsigned char> buffer(size);
  if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
    const DWORD code = GetLastError();
    CloseHandle(token);
    error = "Cannot read activation user SID: " + std::to_string(code);
    return {};
  }
  CloseHandle(token);
  wchar_t* sid = nullptr;
  if (!ConvertSidToStringSidW(
          reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid)) {
    error =
        "Cannot format activation user SID: " + std::to_string(GetLastError());
    return {};
  }
  const std::wstring name =
      std::wstring(application.begin(), application.end()) + L".Activation." + sid;
  if (user_sid) *user_sid = sid;
  LocalFree(sid);
  return name;
}

}  // namespace

InstanceActivationReceiver::InstanceActivationReceiver(std::string application)
    : application_(std::move(application)) {}

InstanceActivationReceiver::~InstanceActivationReceiver() {
  if (shortcut_pipe_ != INVALID_HANDLE_VALUE) CloseHandle(shortcut_pipe_);
  if (window_) DestroyWindow(window_);
}

bool InstanceActivationReceiver::Start(std::string& error) {
  error.clear();
  if (window_) return true;
  std::wstring sid;
  const auto name = ActivationWindowName(application_, error, &sid);
  if (name.empty()) return false;
  activation_message_ = RegisterWindowMessageW(kActivationMessage);
  if (!activation_message_) {
    error =
        "Cannot register activation message: " + std::to_string(GetLastError());
    return false;
  }
  WNDCLASSW window_class{};
  window_class.lpfnWndProc = WindowProc;
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.lpszClassName = kWindowClass;
  if (!RegisterClassW(&window_class) &&
      GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    error =
        "Cannot register activation window: " + std::to_string(GetLastError());
    return false;
  }
  window_ =
      CreateWindowExW(0, kWindowClass, name.c_str(), 0, 0, 0, 0, 0,
                      HWND_MESSAGE, nullptr, window_class.hInstance, this);
  if (!window_) {
    error =
        "Cannot create activation window: " + std::to_string(GetLastError());
    return false;
  }
  // An unelevated portable launch may need to activate an elevated installed
  // client. Allow only this payload-free notification through UIPI.
  if (!ChangeWindowMessageFilterEx(window_, activation_message_, MSGFLT_ALLOW,
                                   nullptr)) {
    error =
        "Cannot allow activation message: " + std::to_string(GetLastError());
    DestroyWindow(window_);
    window_ = nullptr;
    return false;
  }
  // Failure to create the private channel must not disable normal activation.
  const std::wstring acl = L"D:P(A;;GA;;;" + sid + L")";
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
          acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    shortcut_pipe_ = CreateNamedPipeW(
        ShortcutPipe(GetCurrentProcessId()).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 1, kShortcutSize, 0, &security);
    LocalFree(descriptor);
  }
  return true;
}

std::string InstanceActivationReceiver::TakeShortcutRequest() {
  if (shortcut_pipe_ == INVALID_HANDLE_VALUE || ConnectNamedPipe(shortcut_pipe_, nullptr))
    return {};
  const DWORD status = GetLastError();
  if (status == ERROR_PIPE_LISTENING) return {};
  const auto now = GetTickCount64();
  if (status != ERROR_PIPE_CONNECTED || (shortcut_deadline_ && now >= shortcut_deadline_)) {
    DisconnectNamedPipe(shortcut_pipe_);
    shortcut_deadline_ = 0;
    shortcut_replied_ = false;
    return {};
  }
  // Keep the acknowledgement buffered until the caller closes its handle.
  if (shortcut_replied_) return {};
  if (!shortcut_deadline_) shortcut_deadline_ = now + kStartupWaitMs;
  char token[kShortcutSize];
  DWORD count = 0;
  const bool read = ReadFile(shortcut_pipe_, token, sizeof(token), &count, nullptr);
  if (!read && GetLastError() == ERROR_NO_DATA) return {};
  ULONG pid = 0;
  if (read && count == sizeof(token) && shortcut::ValidToken({token, count}) &&
      GetNamedPipeClientProcessId(shortcut_pipe_, &pid) && SameClient(pid) &&
      WriteFile(shortcut_pipe_, "1", 1, &count, nullptr) && count == 1) {
    shortcut_replied_ = true;
    return {token, sizeof(token)};
  }
  DisconnectNamedPipe(shortcut_pipe_);
  shortcut_deadline_ = 0;
  return {};
}

bool InstanceActivationReceiver::TakeRequest(std::string* activation_token) {
  if (activation_token) activation_token->clear();
  return std::exchange(requested_, false);
}

LRESULT CALLBACK InstanceActivationReceiver::WindowProc(HWND window,
                                                        UINT message,
                                                        WPARAM wparam,
                                                        LPARAM lparam) {
  if (message == WM_NCCREATE) {
    const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
    SetWindowLongPtrW(window, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  auto* receiver = reinterpret_cast<InstanceActivationReceiver*>(
      GetWindowLongPtrW(window, GWLP_USERDATA));
  if (receiver && message == receiver->activation_message_) {
    // Let the regular UI tick restore the window, rather than entering Slint
    // from a native message callback (which may run inside a nested event
    // loop).
    receiver->requested_ = true;
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

bool RequestInstanceActivation(std::string& error, const std::string& application) {
  error.clear();
  const auto name = ActivationWindowName(application, error);
  if (name.empty()) return false;
  const UINT message = RegisterWindowMessageW(kActivationMessage);
  if (!message) {
    error =
        "Cannot register activation message: " + std::to_string(GetLastError());
    return false;
  }
  const ULONGLONG deadline = GetTickCount64() + kStartupWaitMs;
  DWORD last_error = ERROR_NOT_FOUND;
  do {
    if (const HWND window =
            FindWindowExW(HWND_MESSAGE, nullptr, kWindowClass, name.c_str())) {
      DWORD process_id = 0;
      if (GetWindowThreadProcessId(window, &process_id) && process_id != 0) {
        // Transfer the new launch's foreground permission to the GUI process,
        // not its supervisor, before posting the request. Windows may still
        // deny foreground focus; the receiver will restore visibility anyway.
        AllowSetForegroundWindow(process_id);
        if (PostMessageW(window, message, 0, 0)) return true;
        last_error = GetLastError();
      }
    }
    if (GetTickCount64() >= deadline) break;
    Sleep(50);
  } while (true);
  error = "Cannot notify the existing CrossDesk window on this desktop: " +
          std::to_string(last_error);
  return false;
}

bool RequestShortcutActivation(const std::string& token, std::string& error,
                               const std::string& application) {
  error.clear();
  if (!shortcut::ValidToken(token)) {
    error = "Invalid shortcut token";
    return false;
  }
  const auto name = ActivationWindowName(application, error);
  if (name.empty()) return false;
  const auto deadline = GetTickCount64() + kStartupWaitMs;
  while (GetTickCount64() < deadline) {
    const HWND window = FindWindowExW(HWND_MESSAGE, nullptr, kWindowClass, name.c_str());
    DWORD pid = 0;
    if (window && GetWindowThreadProcessId(window, &pid) && pid) {
      Handle pipe(CreateFileW(ShortcutPipe(pid).c_str(), GENERIC_READ | GENERIC_WRITE,
                              0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                              nullptr));
      if (pipe.value != INVALID_HANDLE_VALUE) {
        ULONG owner = 0;
        if (!GetNamedPipeServerProcessId(pipe.value, &owner) || owner != pid ||
            !SameClient(owner)) break;
        AllowSetForegroundWindow(pid);
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        DWORD count = 0, code = 0;
        char ack = 0;
        using pipe_deadline_detail::Transfer;
        if (event.value &&
            Transfer(pipe.value, event.value, true, const_cast<char*>(token.data()),
                     kShortcutSize, deadline, &count, &code) && count == kShortcutSize &&
            Transfer(pipe.value, event.value, false, &ack, 1, deadline, &count, &code) &&
            count == 1 && ack == '1') return true;
        // Never resend after a write, even if the acknowledgement timed out.
        break;
      }
      const DWORD code = GetLastError();
      if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PIPE_BUSY) break;
    }
    Sleep(50);
  }
  error = "Cannot deliver shortcut to the running CrossDesk client";
  return false;
}

}  // namespace crossdesk::platform
