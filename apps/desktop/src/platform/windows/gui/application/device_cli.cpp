#include "cli/device_cli.h"

#include <io.h>
#include <sddl.h>

#include <cstdio>
#include <vector>

#include "named_pipe_deadline.h"
#include "unattended_config.h"

namespace crossdesk::device_cli {
namespace {
using pipe_deadline_detail::Handle;

std::wstring UserSid(HANDLE process) {
  Handle token;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token.value)) return {};
  DWORD size = 0;
  GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
  std::vector<BYTE> buffer(size);
  if (!size || !GetTokenInformation(token.value, TokenUser, buffer.data(), size, &size)) return {};
  LPWSTR text = nullptr;
  if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text))
    return {};
  std::wstring sid(text);
  LocalFree(text);
  return sid;
}

std::wstring PipeName(bool machine, const std::wstring& sid) {
  return L"\\\\.\\pipe\\CrossDesk.Device.v1." + (machine ? L"machine" : sid);
}

std::wstring Image(HANDLE process) {
  std::wstring path(32768, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  if (!QueryFullProcessImageNameW(process, 0, path.data(), &size)) return {};
  path.resize(size);
  return path;
}

// Check the destination before writing anything, including a new password.
// A different local application may have reserved the pipe name first.
bool TrustedOwner(HANDLE pipe, bool machine, const std::wstring& sid) {
  ULONG pid = 0;
  if (!GetNamedPipeServerProcessId(pipe, &pid)) return false;
  Handle owner{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
  if (!owner.value) return false;
  const auto path = Image(GetCurrentProcess());
  const auto user = UserSid(owner.value);
  return !path.empty() && !_wcsicmp(path.c_str(), Image(owner.value).c_str()) &&
         (user == sid || (machine && user == L"S-1-5-18"));
}

}  // namespace

Result Forward(const Command& command, bool machine) {
  const auto sid = UserSid(GetCurrentProcess());
  if (sid.empty()) return {Code::Access};
  const auto name = PipeName(machine, sid);
  const auto deadline = GetTickCount64() + kConnectTimeout.count();
  Handle pipe;
  for (;;) {
    pipe.value = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                             nullptr);
    if (pipe.value != INVALID_HANDLE_VALUE) break;
    const DWORD error = GetLastError();
    if (error == ERROR_ACCESS_DENIED) return {Code::Access};
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) return {Code::Unavailable};
    if (GetTickCount64() >= deadline)
      return {error == ERROR_PIPE_BUSY ? Code::Busy : Code::Unavailable};
    Sleep(40);
  }
  if (!TrustedOwner(pipe.value, machine, sid)) return {Code::Access};
  DWORD mode = PIPE_READMODE_MESSAGE;
  Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  if (!event.value || !SetNamedPipeHandleState(pipe.value, &mode, nullptr, nullptr))
    return {Code::Unavailable};

  auto message = command.Encode();
  DWORD count = 0, error = 0;
  const auto until = GetTickCount64() + kReplyTimeout.count();
  const bool sent =
      pipe_deadline_detail::Transfer(pipe.value, event.value, true, message.data(),
                                     static_cast<DWORD>(message.size()), until, &count, &error);
  if (!sent || count != message.size()) return {Code::Unavailable};
  char reply[kMaxMessage];
  if (!pipe_deadline_detail::Transfer(pipe.value, event.value, false, reply, sizeof(reply), until,
                                      &count, &error))
    return {error == ERROR_SEM_TIMEOUT ? Code::Timeout : Code::Unavailable};
  return Result::Decode({reply, count});
}

int Run(int argc, char* argv[]) {
  // CrossDesk and MiniRTC both log to stdout. Reserve the caller's original
  // destination for a single JSON line before initializing either runtime.
  const int fd = _fileno(stdout);
  Handle output;
  if (fd < 0 ||
      !DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(_get_osfhandle(fd)),
                       GetCurrentProcess(), &output.value, 0, FALSE, DUPLICATE_SAME_ACCESS))
    return static_cast<int>(Code::Internal);
  Result result{Code::Internal};
  try {
    FILE* sink = nullptr;
    if (freopen_s(&sink, "NUL", "w", stdout) == 0 &&
        SetStdHandle(STD_OUTPUT_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(sink)))))
      result = Dispatch(argc, argv);
  } catch (...) {
    // Exception messages may contain caller input, paths or credentials.
    result = {Code::Internal};
  }
  const auto line = result.Encode() + "\r\n";
  DWORD written = 0;
  if (!WriteFile(output.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) ||
      written != line.size())
    return static_cast<int>(Code::Internal);
  return static_cast<int>(result.code);
}

Listener::Listener(bool machine) {
  const auto sid = UserSid(GetCurrentProcess());
  if (sid.empty()) return;
  std::wstring acl = machine ? L"D:P(A;;GA;;;SY)(A;;GA;;;BA)" : L"D:P(A;;GA;;;" + sid + L")";
  // Do not let a filtered token for the same SID control an elevated host.
  if (machine || IsAdministratorProcess()) acl += L"S:(ML;;NW;;;HI)";
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1,
                                                            &descriptor, nullptr))
    return;
  SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
  pipe_ = CreateNamedPipeW(
      PipeName(machine, sid).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
      kMaxMessage, kMaxMessage, 0, &security);
  LocalFree(descriptor);
}

Listener::~Listener() {
  if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
}

std::optional<Command> Listener::Poll() {
  if (pipe_ == INVALID_HANDLE_VALUE || ConnectNamedPipe(pipe_, nullptr)) return {};
  const DWORD error = GetLastError();
  if (error == ERROR_PIPE_LISTENING) return {};
  const auto now = GetTickCount64();
  if (error != ERROR_PIPE_CONNECTED || (deadline_ && now >= deadline_)) {
    DisconnectNamedPipe(pipe_);
    deadline_ = 0;
    replied_ = false;
    return {};
  }
  // Leave a completed reply buffered until the caller closes the pipe.
  if (replied_) return {};
  if (!deadline_) deadline_ = now + kConnectTimeout.count();
  char buffer[kMaxMessage];
  DWORD count = 0;
  if (!ReadFile(pipe_, buffer, sizeof(buffer), &count, nullptr)) {
    if (GetLastError() != ERROR_NO_DATA) Reply({Code::Invalid});
    return {};
  }
  if (auto command = Command::Decode({buffer, count})) return command;
  Reply({Code::Invalid});
  return {};
}

void Listener::Reply(const Result& result) {
  const auto message = result.Encode();
  DWORD count = 0;
  WriteFile(pipe_, message.data(), static_cast<DWORD>(message.size()), &count, nullptr);
  replied_ = true;
  deadline_ = GetTickCount64() + kConnectTimeout.count();
}

}  // namespace crossdesk::device_cli
