#include "platform/instance_activation.h"
#include "platform/windows/executable_path.h"
#include "platform/windows/service/named_pipe_deadline.h"

#include <iostream>
#include <set>
#include <string>

namespace {
using crossdesk::pipe_deadline_detail::Handle;
using namespace crossdesk::platform;

bool Launch(const std::string& app, const std::string& token, Handle& child) {
  const auto exe = CurrentExecutablePath();
  const auto args = app + " " + token;
  std::wstring command = L"test " + std::wstring(args.begin(), args.end());
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                      nullptr, nullptr, &startup, &process)) return false;
  CloseHandle(process.hThread);
  child.value = process.hProcess;
  return true;
}

bool Passed(const Handle& child) {
  DWORD code = 0;
  return WaitForSingleObject(child.value, 0) == WAIT_OBJECT_0 &&
         GetExitCodeProcess(child.value, &code) && code == 0;
}

// Exercise the receiving boundary independently of the CLI validator.
bool RejectMalformed(const std::string& app, const std::string& bytes) {
  InstanceActivationReceiver receiver(app);
  std::string error;
  if (!receiver.Start(error)) return false;
  const auto name = L"\\\\.\\pipe\\CrossDesk.Shortcut.v1." +
                    std::to_wstring(GetCurrentProcessId());
  Handle pipe(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                          OPEN_EXISTING, 0, nullptr));
  DWORD n = 0;
  return pipe.value != INVALID_HANDLE_VALUE && receiver.TakeShortcutRequest().empty() &&
         WriteFile(pipe.value, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr) &&
         n == bytes.size() && receiver.TakeShortcutRequest().empty();
}

bool Run() {
  const auto app = "CrossDeskShortcutTest" + std::to_string(GetCurrentProcessId());
  const std::string first(32, 'a'), second(32, 'b');
  std::string error;
  if (RequestShortcutActivation(first + "0", error, app) || error.empty()) return false;
  if (!RejectMalformed(app, first.substr(1)) ||
      !RejectMalformed(app, std::string(31, '0') + '\0')) return false;
  Handle a, b;
  // Start the first caller before the GUI creates its activation window.
  if (!Launch(app, first, a)) return false;
  Sleep(100);
  InstanceActivationReceiver receiver(app);
  if (!receiver.Start(error) || !Launch(app, second, b) ||
      !RequestInstanceActivation(error, app)) return false;
  std::set<std::string> expected{first, second};
  bool shown = false;
  const auto deadline = GetTickCount64() + 7000;
  while (GetTickCount64() < deadline) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    if (receiver.TakeRequest()) shown = true;
    const auto token = receiver.TakeShortcutRequest();
    if (!token.empty() && !expected.erase(token)) return false;
    if (expected.empty() && shown && Passed(a) && Passed(b))
      return receiver.TakeShortcutRequest().empty();
    Sleep(5);
  }
  return false;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 3) {
    std::string error;
    return crossdesk::platform::RequestShortcutActivation(argv[2], error, argv[1]) ? 0 : 1;
  }
  if (Run()) return 0;
  std::cerr << "Windows shortcut activation failed\n";
  return 1;
}
