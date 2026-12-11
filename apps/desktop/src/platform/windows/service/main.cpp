#include <Windows.h>

#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

#include "path_manager.h"
#include "platform/windows/executable_path.h"
#include "rd_log.h"
#include "service_host.h"
#include "unattended_config.h"

namespace {

void PrintUsage() {
  std::cout
      << "CrossDesk Windows service skeleton\n"
      << "  --service    Run under the Windows Service Control Manager\n"
      << "  --console    Run the service loop in console mode\n"
      << "  --install    Install the service for the current executable\n"
      << "  --uninstall  Remove the installed service\n"
      << "  --start      Start the installed service\n"
      << "  --stop       Stop the installed service\n"
      << "  --sas        Ask the service to send Secure Attention Sequence\n"
      << "  --ping       Ping the running service over named pipe IPC\n"
      << "  --status     Query runtime status over named pipe IPC\n"
      << "  --build-id   Print the build used by this executable\n"
      << "  --verify-upgrade [build-id]  Check the registered service and live unattended host\n";
}

std::string UpgradeVerificationError(const std::string& expected) {
  const auto executable = crossdesk::platform::CurrentExecutablePath();
  DWORD start_type = SERVICE_DEMAND_START;
  if (expected != crossdesk::WindowsHostBuildId())
    return "The installed service binary differs from the package.";
  if (crossdesk::QueryCrossDeskServiceRegistration(executable, nullptr, &start_type) !=
      crossdesk::ServiceRegistrationState::current)
    return "The service registration does not match this installation.";
  if (start_type != SERVICE_AUTO_START || !crossdesk::IsUnattendedEnabled())
    return "Unattended boot startup is not enabled for this installation.";
  // Allow the same initial device/capture startup window as the host watchdog.
  // A local heartbeat is enough, including on an offline or LAN-only machine.
  const auto deadline = GetTickCount64() + 120000;
  bool service_replied = false;
  do {
    const auto reply = nlohmann::json::parse(
        crossdesk::QueryCrossDeskService("runtime-builds", 1000), nullptr, false);
    if (reply.is_object()) {
      if (reply.value("error", nlohmann::json{}) == "unknown_command")
        return "The running service predates upgrade verification.";
      const auto service = reply.find("service");
      if (service != reply.end()) {
        if (*service != expected) return "Unexpected running service build: " + service->dump();
        if (reply.value("registered_binary", nlohmann::json{}) != true)
          return "The running service belongs to a different or unavailable installation path.";
        service_replied = true;
        const auto host = reply.find("host");
        if (host != reply.end() && host->is_string() && *host != "") {
          if (*host == expected) return {};
          return "Unexpected running unattended host build: " + host->dump();
        }
      }
    }
    Sleep(500);
  } while (GetTickCount64() < deadline);
  return service_replied ? "Timed out waiting for the current host's build heartbeat."
                         : "Timed out waiting for the running service's build response.";
}

}  // namespace

int main(int argc, char* argv[]) {
  if (argc <= 1) {
    PrintUsage();
    return 0;
  }

  std::string command = argv[1];
  if (command == "--build-id" && argc == 2) {
    std::cout << crossdesk::WindowsHostBuildId() << '\n';
    return 0;
  }
  if (command == "--verify-upgrade" && (argc == 2 || argc == 3)) {
    const auto expected = argc == 3 ? std::string(argv[2]) : crossdesk::WindowsHostBuildId();
    const auto error = UpgradeVerificationError(expected);
    if (!error.empty()) {
      crossdesk::PathManager paths("CrossDesk");
      crossdesk::InitLogger(paths.GetLogPath(), "crossdesk-service-cli");
      crossdesk::get_logger()->error("Service upgrade incomplete: {} Expected build: {}", error, expected);
      std::cerr << error << '\n';
      return 1;
    }
    std::cout << "Service and unattended host verified: " << expected << '\n';
    return 0;
  }
  crossdesk::CrossDeskServiceHost host;
  if (command == "--service") {
    return host.RunAsService();
  }
  if (command == "--console") {
    return host.RunInConsole();
  }
  if (command == "--install") {
    const auto executable_path = crossdesk::platform::CurrentExecutablePath();
    bool success = !executable_path.empty() &&
                   crossdesk::InstallCrossDeskService(executable_path);
    std::cout << (success ? "install ok" : "install failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--uninstall") {
    bool success = crossdesk::UninstallCrossDeskService();
    std::cout << (success ? "uninstall ok" : "uninstall failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--start") {
    bool success = crossdesk::StartCrossDeskService();
    std::cout << (success ? "start ok" : "start failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--stop") {
    bool success = crossdesk::StopCrossDeskService();
    std::cout << (success ? "stop ok" : "stop failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--sas") {
    std::cout << crossdesk::QueryCrossDeskService("sas") << std::endl;
    return 0;
  }
  if (command == "--ping") {
    std::cout << crossdesk::QueryCrossDeskService("ping") << std::endl;
    return 0;
  }
  if (command == "--status") {
    std::cout << crossdesk::QueryCrossDeskService("status") << std::endl;
    return 0;
  }

  PrintUsage();
  return 1;
}
