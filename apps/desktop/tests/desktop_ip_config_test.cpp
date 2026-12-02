#include "config_center.h"
#include "rd_log.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

struct TestDirectory {
  const std::filesystem::path path = std::filesystem::temp_directory_path() /
      ("crossdesk-ip-policy-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  TestDirectory() { Check(std::filesystem::create_directory(path), "Cannot create test profile"); }
  ~TestDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
};

void TestPersistence(const std::filesystem::path& dir) {
  using crossdesk::ConfigCenter;
  using Mode = ConfigCenter::CONNECTION_MODE;
  const auto path = dir / "config.ini";
  const auto file = path.string();
  std::ofstream(path) << "[Settings]\nenable_ip_direct=true\nconnection_mode=id\n";
  std::string managed_snapshot;
  {
    ConfigCenter config(file);
    Check(!config.IsIpDirectOnly(), "Legacy profile must allow ID");
    Check(config.GetConnectionMode() == Mode::DEVICE_ID, "Legacy mode must remain ID");
    Check(config.SetTrustedDevicesOnly(true) == 0, "Cannot populate trust preference");
    Check(config.SetServerEndpoint("signal.example.invalid", 9443) == 0 && config.SetSelfHosted(true) == 0,
          "Cannot populate self-hosted preference");
    Check(config.SetIpDirectOnly(true) == 0, "Cannot save IP-only");
    Check(config.IsIpDirectOnly() && config.GetConnectionMode() == Mode::DIRECT_IP,
          "IP-only must force the UI to use IP even with saved ID presentation");
    Check(config.SetConnectionMode(Mode::DEVICE_ID) != 0, "IP-only must not allow the ID UI");
    Check(config.SetIpDirectEnabled(false) != 0, "Disable IP-only before disabling IP direct");
    managed_snapshot = config.ExportSharedHostConfig();
  }
  {
    ConfigCenter reopened(file);
    Check(reopened.IsIpDirectOnly() && reopened.IsIpDirectEnabled() && reopened.IsTrustedDevicesOnly(),
          "Restart must retain IP-only, LAN availability and trusted-device preference");
    Check(reopened.IsSelfHosted() && reopened.GetSignalServerHost() == "signal.example.invalid" &&
          reopened.GetSignalServerPort() == 9443, "Do not replace saved signaling endpoint");
    const auto previous = dir / "old-config.ini";
    std::filesystem::rename(path, previous);
    std::filesystem::create_directory(path);
    Check(reopened.SetIpDirectOnly(false) != 0 && reopened.IsIpDirectOnly(),
          "A failed write must leave the current policy unchanged");
    Check(std::filesystem::remove(path), "Cannot remove test's simulated obstruction");
    std::filesystem::rename(previous, path);
    Check(reopened.SetIpDirectOnly(false) == 0, "Cannot restore ID");
  }
  ConfigCenter restored(file);
  Check(!restored.IsIpDirectOnly() && restored.GetConnectionMode() == Mode::DEVICE_ID &&
        restored.IsIpDirectEnabled() && restored.IsTrustedDevicesOnly(),
        "Restore ID without resetting prior presentation, LAN, or trust preferences");

  const auto host_file = (dir / "host.ini").string();
  std::ofstream(host_file) << managed_snapshot;
  ConfigCenter system_host(host_file);
  Check(system_host.IsIpDirectOnly() && !system_host.IsIpDirectEnabled(),
        "SYSTEM snapshot boots with no ID and does not gain a pre-login LAN listener");
  Check(system_host.ApplySharedHostConfig(restored.ExportSharedHostConfig()) == 0 &&
        system_host.IsIpDirectOnly(), "A generic stale GUI config must not turn ID back on");
  Check(restored.ApplySharedHostConfig(managed_snapshot, nullptr, true) == 0 &&
        restored.IsIpDirectOnly() && restored.IsIpDirectEnabled(),
        "GUI imports the authoritative policy at bootstrap without disabling local LAN");
  Check(restored.ExportSharedHostConfig(false).find("ip_direct_only = false") != std::string::npos &&
        restored.IsIpDirectOnly(), "Staging host policy serialization must not affect live policy");
}

}  // namespace

int main() {
  try {
    const TestDirectory local;
    crossdesk::InitLogger((local.path / "logs").string());
    TestPersistence(local.path);
    std::cout << "Desktop IP-only configuration tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
