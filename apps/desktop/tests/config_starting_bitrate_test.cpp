#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

#include "SimpleIni.h"
#include "config_center.h"
#include "rd_log.h"
#ifdef _WIN32
#include "platform/windows/service/autostart_control.h"

// Loading a local setting should never query or change the Windows service.
namespace crossdesk {
bool SupportsServiceAutostart() { std::abort(); }
bool IsServiceAutostartEnabled() { std::abort(); }
bool ServiceAutostartMatches(bool) { std::abort(); }
bool SetServiceAutostart(bool, std::string&) { std::abort(); }
}  // namespace crossdesk
#endif

namespace {
const char* kDirect = "direct_start_bitrate_bps";
const char* kRelay = "relay_start_bitrate_bps";
constexpr int kDefaultDirect = 2500000;
constexpr int kDefaultRelay = 1500000;

struct Sample {
  const char* direct;
  const char* relay;
  int expected_direct;
  int expected_relay;
  std::map<std::string, int> warnings;
};

bool Check(const std::filesystem::path& path, const Sample& sample) {
  std::ofstream file(path);
  file << "[Settings]\ntrusted_devices_only = true\n";
  if (sample.direct) file << kDirect << " = " << sample.direct << "\n";
  if (sample.relay) file << kRelay << " = " << sample.relay << "\n";
  file.close();
  if (!file) return false;

  for (bool first_load : {true, false}) {
    crossdesk::ConfigCenter config(path.string());
    const auto warnings = config.TakeInvalidStartingBitrates();
    if (config.GetDirectStartBitrateBps() != sample.expected_direct ||
        config.GetRelayStartBitrateBps() != sample.expected_relay ||
        !config.IsTrustedDevicesOnly() ||
        (first_load ? warnings != sample.warnings : !warnings.empty()) ||
        !config.TakeInvalidStartingBitrates().empty()) return false;
  }
  CSimpleIniA saved;
  return saved.LoadFile(path.string().c_str()) >= 0 &&
         saved.GetLongValue("Settings", kDirect, -1) == sample.expected_direct &&
         saved.GetLongValue("Settings", kRelay, -1) == sample.expected_relay;
}
}  // namespace

int main() {
  const auto temp = std::filesystem::temp_directory_path();
  const auto directory = temp / ("crossdesk-bitrate-" + std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!std::filesystem::create_directory(directory)) return 1;
  crossdesk::InitLogger(temp.string(), "crossdesk-config-starting-bitrate-test");
  const Sample samples[] = {
      {nullptr, nullptr, kDefaultDirect, kDefaultRelay, {}},
      {"300000", "20000000", 300000, 20000000, {}},
      {"020000000", "300000", 20000000, 300000, {}},
      {"299999", "20000001", kDefaultDirect, kDefaultRelay,
       {{kDirect, kDefaultDirect}, {kRelay, kDefaultRelay}}},
      {"4000000bps", "800000", kDefaultDirect, 800000, {{kDirect, kDefaultDirect}}},
      {nullptr, "", kDefaultDirect, kDefaultRelay, {{kRelay, kDefaultRelay}}},
      {"9000000000000000000000", "3e6", kDefaultDirect, kDefaultRelay,
       {{kDirect, kDefaultDirect}, {kRelay, kDefaultRelay}}},
  };
  const auto path = directory / "config.ini";
  bool ok = true;
  for (const auto& sample : samples) {
    if (!Check(path, sample)) {
      std::cerr << "Unexpected bitrate or warning for direct=" << (sample.direct ? sample.direct : "(absent)")
                << ", relay=" << (sample.relay ? sample.relay : "(absent)") << '\n';
      ok = false;
    }
  }
  crossdesk::ConfigCenter config(path.string());
  if (config.ApplySharedHostConfig("[Settings]\nshared_identity_config_version=1\n"
                                   "relay_start_bitrate_bps=bad\n") != 0 ||
      config.GetRelayStartBitrateBps() != kDefaultRelay ||
      !config.TakeInvalidStartingBitrates().empty()) {
    std::cerr << "A shared host update queued a local warning or failed to apply its default\n";
    ok = false;
  }
  std::filesystem::remove_all(directory);
  return ok ? 0 : 1;
}
