#include "config_center.h"
#include "rd_log.h"
#include "SimpleIni.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using Mode = crossdesk::ConfigCenter::TURN_MODE;
constexpr auto kServerDirectedRelay = Mode::FORCE_UDP_TCP;

void Require(bool condition, const char *message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void CheckToggle(crossdesk::ConfigCenter &config)
{
    for (Mode previous : {Mode::DISABLED, Mode::AUTO_UDP_TCP, Mode::FORCE_UDP, Mode::FORCE_TCP}) {
        Require(config.SetTurnMode(previous) == 0, "Initial mode was not saved");
        Require(config.SetForceRelay(true) == 0, "Force-relay could not be saved");
        Require(config.GetTurnMode() == kServerDirectedRelay,
                "Force-relay pinned a transport instead of using server ICE");
        Require(config.IsForceRelay(), "Force-relay switch is not checked");
        Require(config.SetForceRelay(false) == 0, "Auto mode could not be saved");
        Require(config.GetTurnMode() == Mode::AUTO_UDP_TCP, "Disabling force-relay did not restore automatic ICE");
        Require(!config.IsForceRelay(), "Automatic mode still reports force-relay");
    }
}

void CheckReload(const std::filesystem::path &file)
{
    crossdesk::ConfigCenter first(file.string());
    Require(first.SetServerEndpoint("relay.example.test", 9099) == 0, "Self-hosted endpoint was not saved");
    Require(first.SetSelfHosted(true) == 0, "Self-hosted preference was not saved");
    Require(first.SetForceRelay(true) == 0, "Force-relay was not saved");
    crossdesk::ConfigCenter restored(file.string());
    Require(restored.GetTurnMode() == kServerDirectedRelay, "Reload discarded relay-only automatic policy");
    Require(restored.IsSelfHosted(), "Relay change overwrote self-hosting");
}

void CheckLegacyProfiles(const std::filesystem::path &directory)
{
    for (const auto legacy : {Mode::FORCE_UDP, Mode::FORCE_TCP}) {
        const auto file = directory / ("legacy-" + std::to_string(static_cast<int>(legacy)) + ".ini");
        {
            std::ofstream saved(file);
            saved << "[Settings]\nturn_mode = " << static_cast<int>(legacy) << "\n";
            Require(saved.good(), "Legacy fixture could not be written");
        }
        crossdesk::ConfigCenter config(file.string());
        Require(config.GetTurnMode() == kServerDirectedRelay, "Previously checked switch still pins a transport");
        CSimpleIniA stored;
        Require(stored.LoadFile(file.string().c_str()) >= 0, "Migrated profile could not be loaded");
        Require(stored.GetLongValue("Settings", "turn_mode", -1) == static_cast<long>(kServerDirectedRelay),
                "Migration was not persisted");
    }
}

void CheckSharedHostConfig(const std::filesystem::path &directory)
{
    crossdesk::ConfigCenter host((directory / "host.ini").string());
    crossdesk::ConfigCenter frontend((directory / "frontend.ini").string());
    Require(frontend.SetForceRelay(true) == 0, "Frontend relay preference was not saved");
    Require(host.ApplySharedHostConfig(frontend.ExportSharedHostConfig()) == 0, "Host rejected the relay policy");
    Require(host.GetTurnMode() == kServerDirectedRelay, "Host imported a different relay policy");
    Require(frontend.SetForceRelay(false) == 0, "Frontend automatic preference was not saved");
    Require(host.ApplySharedHostConfig(frontend.ExportSharedHostConfig()) == 0, "Host rejected automatic mode");
    Require(host.GetTurnMode() == Mode::AUTO_UDP_TCP, "Host did not return to automatic mode");
    const std::string legacy = "[Settings]\nshared_identity_config_version=1\nturn_mode=2\n";
    Require(host.ApplySharedHostConfig(legacy) == 0, "Legacy shared policy was rejected");
    Require(host.GetTurnMode() == kServerDirectedRelay, "Shared identity restored a protocol-specific checkbox");
    const std::string invalid = "[Settings]\nshared_identity_config_version=1\nturn_mode=256\n";
    Require(host.ApplySharedHostConfig(invalid) != 0, "Overflowed shared policy was accepted");
    Require(host.GetTurnMode() == kServerDirectedRelay, "Invalid shared policy changed active settings");
}

void CheckSaveFailure(const std::filesystem::path &file)
{
    crossdesk::ConfigCenter config(file.string());
    Require(config.SetForceRelay(false) == 0, "Failed to prepare automatic mode");
    const auto backup = file.string() + ".original";
    std::filesystem::rename(file, backup);
    std::filesystem::create_directory(file);
    Require(config.SetForceRelay(true) != 0, "Failed write was reported as success");
    Require(config.GetTurnMode() == Mode::AUTO_UDP_TCP, "Failed write changed the active policy");
    std::filesystem::remove(file);
    std::filesystem::rename(backup, file);
    Require(config.SetForceRelay(true) == 0, "Settings did not recover after the failed write");
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::cerr << "Pass an isolated temporary directory\n";
        return 2;
    }
    try {
        const std::filesystem::path directory(argv[1]);
        crossdesk::InitLogger(directory.string());
        crossdesk::ConfigCenter config((directory / "toggle.ini").string());
        CheckToggle(config);
        CheckReload(directory / "reload.ini");
        CheckSaveFailure(directory / "failed-write.ini");
        CheckSharedHostConfig(directory);
        CheckLegacyProfiles(directory);
        std::cout << "PASS: force-relay toggle, reload and write-failure recovery\n";
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
