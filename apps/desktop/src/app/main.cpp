#ifdef _WIN32
#ifdef CROSSDESK_DEBUG
#pragma comment(linker, "/subsystem:\"console\"")
#else
#pragma comment(linker, "/subsystem:\"windows\" /entry:\"mainCRTStartup\"")
#endif
#endif

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <cstdio>

#include "common/recent_shortcut.h"
#include "platform/windows/autostart_task.h"
#include "platform/windows/executable_path.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/gui/slint_backend.h"
#include "platform/windows/gui/runtime/vb_cable_setup.h"
#include "platform/windows/runtime_daemon.h"
#include "platform/windows/service/autostart_control.h"
#include "platform/windows/virtual_display/vdd_display.h"
#include "service_host.h"
#include "service_lifetime.h"
#include "shutdown_order.h"
#include "unattended_config.h"
#include "unattended_power.h"
#include "shared_identity.h"
#endif

#if CROSSDESK_HAS_DEVICE_CLI
#include "gui/cli/device_cli.h"
#endif
#include "config_center.h"
#include "path_manager.h"
#include "platform/autostart_backend.h"
#include "platform/instance_activation.h"
#include "platform/single_instance.h"
#include "rd_log.h"
#include "render.h"
#if CROSSDESK_HAS_UPDATER
#include "updater/update_platform.h"
#endif

#ifdef __linux__
#include <unistd.h>

#include <chrono>
#include <thread>

#include "SimpleIni.h"
#include "platform/linux/headless/headless_console.h"
#include "platform/linux/headless/headless_session.h"
#include "platform/linux/privacy/privacy_guard.h"
#include "platform/linux/virtual_display/evdi_display.h"
#include "platform/linux/runtime_daemon.h"
#include "platform/linux/x11_greeter.h"
#endif

#ifdef __APPLE__
#include "platform/macos/runtime_daemon.h"
#include "platform/macos/privacy/privacy_display_off.h"
#endif

#ifdef _WIN32
namespace {

bool IsCliStreamRedirected(DWORD id) {
  const HANDLE handle = GetStdHandle(id);
  if (!handle || handle == INVALID_HANDLE_VALUE) return false;

  const DWORD type = GetFileType(handle);
  DWORD mode;
  return type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK ||
         (type == FILE_TYPE_CHAR && !GetConsoleMode(handle, &mode));  // e.g. NUL
}

void EnsureConsoleForCli() {
  // Check inherited streams before attaching. Scripts can redirect just one
  // output and still expect the other to appear in the parent console.
  const bool out_redirected = IsCliStreamRedirected(STD_OUTPUT_HANDLE);
  const bool err_redirected = IsCliStreamRedirected(STD_ERROR_HANDLE);
  if (out_redirected && err_redirected) return;

  const bool in_redirected = IsCliStreamRedirected(STD_INPUT_HANDLE);
  if (!AttachConsole(ATTACH_PARENT_PROCESS) &&
      GetLastError() != ERROR_ACCESS_DENIED) {
    // A headless caller may provide only one stream. Don't open a new window.
    if (out_redirected || err_redirected || in_redirected) return;
    if (!AllocConsole()) return;
  }

  FILE* stream = nullptr;
  if (!out_redirected) freopen_s(&stream, "CONOUT$", "w", stdout);
  if (!err_redirected) freopen_s(&stream, "CONOUT$", "w", stderr);
  if (!in_redirected) freopen_s(&stream, "CONIN$", "r", stdin);
  SetConsoleOutputCP(CP_UTF8);
}

void PrintServiceCliUsage() {
  std::cout
      << "CrossDesk service management commands\n"
      << "  --service-install    Install the sibling crossdesk_service.exe\n"
      << "  --service-repair     Update the service path and restart it\n"
      << "  --service-uninstall  Remove the installed Windows service\n"
      << "  --service-start      Start the Windows service\n"
      << "  --service-stop       Stop the Windows service\n"
      << "  --service-sas        Ask the service to send Secure Attention "
         "Sequence\n"
      << "  --service-ping       Ping the service over named pipe IPC\n"
      << "  --service-status     Query service runtime status\n"
      << "  --service-help       Show this help\n";
  std::cout
      << "  --unattended-enable  Enable the shared device identity before login\n"
      << "  --unattended-disable Stop the machine host and disable boot "
         "startup\n"
      << "  --unattended-status  Show machine host status and connection "
         "credentials\n"
      << "  --device-help        Show JSON device management commands\n";
}

std::filesystem::path GetSiblingServiceExecutablePath() {
  return crossdesk::platform::SiblingExecutablePath(L"crossdesk_service.exe");
}

bool IsServiceCliCommand(const char* arg) {
  if (arg == nullptr) {
    return false;
  }

  return std::strcmp(arg, "--service-install") == 0 ||
         std::strcmp(arg, "--service-repair") == 0 ||
         std::strcmp(arg, "--unattended-enable") == 0 ||
         std::strcmp(arg, "--unattended-disable") == 0 ||
         std::strcmp(arg, "--unattended-status") == 0 ||
         std::strcmp(arg, "--purge-unattended-profile") == 0 ||
         std::strcmp(arg, "--purge-local-data") == 0 ||
         std::strcmp(arg, "--service-uninstall") == 0 ||
         std::strcmp(arg, "--service-start") == 0 ||
         std::strcmp(arg, "--service-stop") == 0 ||
         std::strcmp(arg, "--service-sas") == 0 ||
         std::strcmp(arg, "--service-ping") == 0 ||
         std::strcmp(arg, "--service-status") == 0 ||
         std::strcmp(arg, "--service-help") == 0;
}

void TryStartManagedWindowsService() {
  const auto service_path = GetSiblingServiceExecutablePath();
  const auto registration =
      crossdesk::QueryCrossDeskServiceRegistration(service_path.wstring());
  if (registration != crossdesk::ServiceRegistrationState::current) {
    // The optional portable service can be repaired from its existing prompt.
    // Never start a host belonging to a different copy on ordinary launch.
    return;
  }

  if (crossdesk::SupportsServiceAutostart() && crossdesk::IsUnattendedEnabled() &&
      !crossdesk::IsSharedIdentityServiceConfigured()) {
    if (!crossdesk::RepairCrossDeskService(service_path.wstring()))
      crossdesk::get_logger()->warn("Could not prepare the service for shared-identity migration");
    return;
  }
  crossdesk::StartCrossDeskService();
}

int HandleServiceCliCommand(const std::string& command) {
  if (command == "--service-help") {
    PrintServiceCliUsage();
    return 0;
  }

  if (command.rfind("--unattended-", 0) == 0) {
    if (!crossdesk::IsAdministratorProcess()) {
      std::cerr << "Run this command from an administrator terminal.\n";
      return 1;
    }
    if (command == "--unattended-status") {
      std::cout << crossdesk::ReadUnattendedStatus() << '\n';
      return 0;
    }
    const bool enabled = command == "--unattended-enable";
    std::string error;
    if (!crossdesk::SetServiceAutostart(enabled, error)) {
      std::cerr << error << '\n';
      return 1;
    }
    std::cout << (enabled
        ? "Unattended host enabled for boot startup with the GUI's device ID and password.\n"
        : "Unattended host disabled.\n");
    return 0;
  }

  if (command == "--service-repair") {
    std::filesystem::path service_path = GetSiblingServiceExecutablePath();
    if (service_path.empty()) {
      std::cerr << "Failed to locate crossdesk_service.exe" << std::endl;
      return 1;
    }
    if (!std::filesystem::exists(service_path)) {
      std::cerr << "Service binary not found: " << service_path.string()
                << std::endl;
      return 1;
    }

    const bool success = crossdesk::RepairCrossDeskService(service_path.wstring());
    std::cout << (success ? "install ok" : "install failed") << std::endl;
    return success ? 0 : 1;
  }

  if (command == "--service-uninstall") {
    bool success = crossdesk::UninstallCrossDeskService();
    std::cout << (success ? "uninstall ok" : "uninstall failed") << std::endl;
    return success ? 0 : 1;
  }

  if (command == "--service-start") {
    bool success = crossdesk::StartCrossDeskService();
    std::cout << (success ? "start ok" : "start failed") << std::endl;
    return success ? 0 : 1;
  }

  if (command == "--service-stop") {
    bool success = crossdesk::StopCrossDeskService();
    std::cout << (success ? "stop ok" : "stop failed") << std::endl;
    return success ? 0 : 1;
  }

  if (command == "--service-sas") {
    std::cout << crossdesk::QueryCrossDeskService("sas") << std::endl;
    return 0;
  }

  if (command == "--service-ping") {
    std::cout << crossdesk::QueryCrossDeskService("ping") << std::endl;
    return 0;
  }

  if (command == "--service-status") {
    std::cout << crossdesk::QueryCrossDeskService("status") << std::endl;
    return 0;
  }

  PrintServiceCliUsage();
  return 1;
}

}  // namespace
#endif

static bool HasArgument(int argc, char* argv[], const char* argument) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], argument) == 0) return true;
  }
  return false;
}

static crossdesk::platform::InstanceResult AcquireInstance(
    crossdesk::platform::SingleInstanceGuard& guard,
    crossdesk::platform::InstanceRole role, bool login_launch = false) {
  std::string error;
  auto result = guard.TryAcquire(role, error);
#ifdef __linux__
  // We already own the launcher lock. The X11 login service can still
  // briefly own the client lock while it snapshots this user's settings.
  if (login_launch && role == crossdesk::platform::InstanceRole::kClient) {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (result == crossdesk::platform::InstanceResult::kAlreadyRunning &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(50ms);
      result = guard.TryAcquire(role, error);
    }
  }
#else
  (void)login_launch;
#endif
  if (result == crossdesk::platform::InstanceResult::kAlreadyRunning) {
    std::cerr << "CrossDesk is already running for this user.\n";
  } else if (result == crossdesk::platform::InstanceResult::kError) {
    std::cerr << "CrossDesk cannot start: " << error << '\n';
  }
  return result;
}

static int ExitForExistingInstance(
    crossdesk::platform::InstanceResult result, bool interactive_launch,
    const std::string& shortcut_token) {
  if (interactive_launch &&
      result == crossdesk::platform::InstanceResult::kAlreadyRunning) {
    std::string error;
#ifdef _WIN32
    if (!shortcut_token.empty()) {
      if (crossdesk::platform::RequestShortcutActivation(shortcut_token, error)) return 0;
      MessageBoxW(nullptr, L"Could not open the shortcut in the running CrossDesk client. "
                           L"Check that the same application is open and try again.",
                  L"CrossDesk", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
      return 1;
    }
#else
    (void)shortcut_token;
#endif
    if (!crossdesk::platform::RequestInstanceActivation(error)) {
      std::cerr << error << '\n';
#ifdef _WIN32
      MessageBoxW(nullptr,
                  L"CrossDesk is already running, but its window could not be "
                  L"activated.\n\nIt may still be starting or be running in "
                  L"another Windows session. Please check the system tray.",
                  L"CrossDesk", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
#endif
    }
  }
  return result == crossdesk::platform::InstanceResult::kAlreadyRunning ? 0 : 1;
}

static int RunApplication(int argc, char* argv[], bool login_launch,
                          const std::string& shortcut_token = {}) {
  // The instance guards are held before any configuration or logger is opened.
  auto path_manager = std::make_unique<crossdesk::PathManager>("CrossDesk");
  crossdesk::InitLogger(path_manager->GetLogPath());

  // The first configuration save runs before the GUI creates its cache.
  const auto cache_path = path_manager->GetCachePath();
  path_manager->CreateDirectories(cache_path);

#ifdef _WIN32
  crossdesk::get_logger()->info(
      "CrossDesk executable: {}",
      std::filesystem::path(crossdesk::platform::CurrentExecutablePath()).u8string());
#endif

  if (HasArgument(argc, argv, "--child")) {
    // Compatibility with a supervisor from an older, still-running build.
    crossdesk::Render render;
    return render.Run(login_launch);
  }

#ifdef _WIN32
  TryStartManagedWindowsService();
#endif

  // Keep the startup configuration: loading it also repairs invalid settings.
  auto config =
      std::make_unique<crossdesk::ConfigCenter>(cache_path / "config.ini");
  bool enable_daemon = config->IsEnableDaemon();
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (!config->MigrateAutostart()) {
    crossdesk::get_logger()->warn(
        "Could not migrate the legacy autostart entry");
  }
#endif

#ifdef __linux__
  // The headless supervisor owns the display and application lifetime. A
  // detached daemon would outlive its display; systemd can restart the whole
  // session instead.
  if (std::getenv("CROSSDESK_HEADLESS_ACTIVE") ||
      crossdesk::HeadlessConsole::Instance().active()) enable_daemon = false;

  auto& runtime_daemon = crossdesk::platform::LinuxRuntimeDaemon::Instance();
  runtime_daemon.Initialize(
      argc, argv, !std::getenv("CROSSDESK_HEADLESS_ACTIVE") &&
                      !crossdesk::HeadlessConsole::Instance().active());
#elif defined(_WIN32)
  auto& runtime_daemon = crossdesk::platform::WindowsRuntimeDaemon::Instance();
  runtime_daemon.Initialize();
#elif defined(__APPLE__)
  auto& runtime_daemon = crossdesk::platform::MacRuntimeDaemon::Instance();
  runtime_daemon.Initialize(argc, argv);
#endif
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
  std::string daemon_error;
  if (!runtime_daemon.SetEnabled(enable_daemon, daemon_error)) {
    crossdesk::get_logger()->warn("Could not start daemon: {}", daemon_error);
  }
#endif
  crossdesk::Render render(std::move(config));
  const int result = render.Run(login_launch, shortcut_token);
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
  runtime_daemon.Shutdown(result != 0);
#endif
  return result;
}

int main(int argc, char* argv[]) {
  std::string shortcut_token;
#ifdef _WIN32
  std::string_view argument;
  if (!crossdesk::shortcut::ParseArguments(argc, argv, argument)) {
    MessageBoxW(nullptr, L"Invalid CrossDesk shortcut. Recreate it from recent connections.",
                L"CrossDesk", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
    return 2;
  }
  shortcut_token = argument;
#endif
#ifdef __linux__
  const bool login_host = HasArgument(argc, argv, "--x11-login");
  if (login_host && argc != 2) return 2;
  if (argc == 2 && std::strcmp(argv[1], "--x11-login-eligible") == 0) {
    crossdesk::PathManager paths("CrossDesk");
    std::error_code error;
    return getuid() && crossdesk::platform::InstalledLoginAutostart() &&
        std::filesystem::is_regular_file(paths.GetCachePath() / "config.ini", error) ? 0 : 1;
  }
  if (argc == 2 && std::strcmp(argv[1], "--x11-login-profile") == 0) {
    if (!crossdesk::X11Greeter::AuthorizedPeer(STDIN_FILENO)) return 1;
    crossdesk::Render render;
    return render.ServeX11LoginProfile();
  }
#endif
#if CROSSDESK_HAS_DEVICE_CLI
  if (argc > 1 && std::strncmp(argv[1], "--device-", 9) == 0) {
#ifdef _WIN32
    EnsureConsoleForCli();
#endif
    return crossdesk::device_cli::Run(argc, argv);
  }
#endif
#ifdef _WIN32
  if (argc > 1 && std::strcmp(argv[1], "--windows-privacy-display-guard") == 0) {
    crossdesk::PathManager paths("CrossDesk");
    crossdesk::InitLogger(paths.GetLogPath(), "crossdesk-display-guard");
    return crossdesk::RunWindowsPrivacyDisplayGuard(argc, argv);
  }
#endif
#ifdef __APPLE__
  if (argc == 2 && std::strcmp(argv[1], "--mac-privacy-display-guard") == 0) {
    crossdesk::PathManager paths("CrossDesk");
    crossdesk::InitLogger(paths.GetLogPath(), "crossdesk-display-guard");
    return crossdesk::RunMacPrivacyDisplayGuard();
  }
#endif
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (argc == 2 && std::strcmp(argv[1], "--autostart-migrate") == 0) {
    crossdesk::PathManager paths("CrossDesk");
    const auto config = paths.GetCachePath() / "config.ini";
    std::error_code error;
    if (!std::filesystem::exists(config, error))
      return !error && crossdesk::platform::MigrateLegacyAutostart("CrossDesk") ? 0 : 1;
    crossdesk::platform::SingleInstanceGuard client;
    std::string reason;
    const auto acquired = client.TryAcquire(crossdesk::platform::InstanceRole::kClient, reason);
    if (acquired == crossdesk::platform::InstanceResult::kError) return 1;
    crossdesk::InitLogger(paths.GetLogPath(), "crossdesk-autostart-cli");
    return crossdesk::ConfigCenter::MigrateAutostartFromFile(
        config.string(), acquired == crossdesk::platform::InstanceResult::kAlreadyRunning) ? 0 : 1;
  }
#endif
#ifdef __APPLE__
  if (argc >= 2 &&
      std::strcmp(argv[1], crossdesk::platform::kMacDaemonArgument) == 0) {
    return crossdesk::platform::RunMacRuntimeDaemon(argc, argv);
  }
#endif
#ifdef _WIN32
  if (argc >= 2 &&
      std::strcmp(argv[1], crossdesk::platform::kWindowsDaemonArgument) == 0) {
    return crossdesk::platform::RunWindowsRuntimeDaemon();
  }
  // Apply in every GUI process, including legacy --child launches. The watcher
  // keeps the default shutdown priority so it ends before this remote host.
  const DWORD shutdown_error = crossdesk::ConfigureWindowsShutdownOrder(
      crossdesk::WindowsShutdownRole::host);
  if (shutdown_error != ERROR_SUCCESS) {
    std::cerr << "Could not configure Windows host shutdown order, error="
              << shutdown_error << '\n';
  }
#endif
#ifdef __linux__
  // Run before GUI, configuration, logging or display initialization.
  if (argc >= 2 &&
      std::strcmp(argv[1], crossdesk::platform::kLinuxDaemonArgument) == 0) {
    return crossdesk::platform::RunLinuxRuntimeDaemon(argc, argv);
  }
  if (argc == 2 && std::strcmp(argv[1], crossdesk::kEvdiGuardArgument) == 0)
    return crossdesk::RunEvdiGuard();
  if (argc == 2 &&
      std::strcmp(argv[1], crossdesk::kLinuxPrivacyGuardArgument) == 0) {
    return crossdesk::RunLinuxPrivacyGuard();
  }
  auto& console = crossdesk::HeadlessConsole::Instance();
  if (argc == 2 && std::strcmp(argv[1], "--headless-help") == 0) {
    crossdesk::PathManager paths("CrossDesk");
    CSimpleIniA config;
    config.SetUnicode(true);
    config.LoadFile((paths.GetCachePath() / "config.ini").string().c_str());
    const auto language = config.GetLongValue(
        "Settings", "language", crossdesk::ConfigCenter::kSystemLanguageSetting);
    console.SetLanguage(static_cast<int>(crossdesk::ConfigCenter::LanguageFromSetting(language)));
    std::cout << console.Text("console_cli_help");
    return 0;
  }
#endif
#ifdef _WIN32
  if (argc > 1 && std::strcmp(argv[1], "--unattended-host") == 0) {
    // Internal service entry point: never elevate an ordinary invocation into
    // a SYSTEM host, and never open the GUI or the per-user daemon here.
    if (argc != 4 || !crossdesk::IsLocalSystemProcess() ||
        !crossdesk::RepairUnattendedDirectory(false) ||
        (!crossdesk::IsUnattendedEnabled() &&
         !crossdesk::SharedHostIdentity::GuiPresent()))
      return 1;
    const std::string name(argv[2]);
    if (name.rfind("Global\\CrossDeskUnattendedStop-", 0) != 0) return 1;
    const std::wstring wide_name(name.begin(), name.end());
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, wide_name.c_str());
    if (!stop) return 1;
    const std::string lifetime_name(argv[3]);
    crossdesk::ServiceLifetimeWatcher lifetime;
    if (!lifetime.Start(
            std::wstring(lifetime_name.begin(), lifetime_name.end()))) {
      CloseHandle(stop);
      return 1;
    }
    // Runtime members can log during construction. Select the protected host
    // log before constructing Render, not after its logger has already opened.
    const auto log_directory = crossdesk::UnattendedLogPath();
    if (log_directory.empty()) {
      CloseHandle(stop);
      return 1;
    }
    crossdesk::InitLogger(log_directory);
    crossdesk::UnattendedPower power(wide_name);
    crossdesk::Render render;
    const int result = render.RunUnattended(stop, power);
    CloseHandle(stop);
    return result;
  }
  // Installer maintenance must not start the GUI or the process supervisor.
  const bool install_display = argc >= 2 && std::strcmp(argv[1], "--install-display-driver") == 0;
  const bool uninstall_display = argc == 2 && std::strcmp(argv[1], "--uninstall-display-driver") == 0;
  const bool install_audio = argc == 2 && std::strcmp(argv[1], "--install-audio-driver") == 0;
  if (install_display || uninstall_display || install_audio) {
    const bool silent = argc == 3 && std::strcmp(argv[2], "--silent") == 0;
    if (argc != 2 && !silent) return ERROR_INVALID_PARAMETER;
    if (!crossdesk::IsAdministratorProcess()) return ERROR_ELEVATION_REQUIRED;
    crossdesk::PathManager paths("CrossDesk");
    crossdesk::InitLogger(paths.GetLogPath(), "crossdesk-driver-setup");
    if (install_audio) return static_cast<int>(crossdesk::InstallVbCableDriver());
    std::string error;
    const auto result = install_display ? crossdesk::InstallVddDriver(&error, silent)
                                        : crossdesk::UninstallVddDriver(&error);
    if (!error.empty()) crossdesk::get_logger()->warn("Virtual display driver setup: {}", error);
    return static_cast<int>(result);
  }
  if (argc == 2 && (std::strcmp(argv[1], "--autostart-migrate") == 0 ||
                    std::strcmp(argv[1], "--autostart-uninstall") == 0)) {
    crossdesk::PathManager paths("CrossDesk");
    crossdesk::InitLogger(paths.GetLogPath(),
                          "crossdesk-autostart-cli");
    std::string migration_error;
    const bool success =
        std::strcmp(argv[1], "--autostart-migrate") == 0
            ? crossdesk::MigrateServiceAutostart(false, migration_error)
            : crossdesk::platform::RemoveInstalledAutostart("CrossDesk");
    return success ? 0 : 1;
  }
  if (argc == 2 &&
      std::strcmp(argv[1], crossdesk::kSlintRendererProbeArgument) == 0) {
    return crossdesk::RunSlintRendererProbe();
  }
  if (argc > 1 && IsServiceCliCommand(argv[1])) {
    EnsureConsoleForCli();
    if (std::strcmp(argv[1], "--service-install") == 0) {
      return crossdesk::RunServiceInstallCommand(GetSiblingServiceExecutablePath().wstring());
    }
    const bool purge_local_data = std::strcmp(argv[1], "--purge-local-data") == 0;
    if (purge_local_data || std::strcmp(argv[1], "--purge-unattended-profile") == 0) {
      return crossdesk::RunServicePurgeCommand(purge_local_data);
    }
    crossdesk::platform::SingleInstanceGuard cli_instance;
    // Unattended changes acquire this lease in the shared GUI/CLI entry point.
    const bool unattended_change = std::strcmp(argv[1], "--unattended-enable") == 0 ||
        std::strcmp(argv[1], "--unattended-disable") == 0;
    if (!unattended_change &&
        AcquireInstance(cli_instance, crossdesk::platform::InstanceRole::kServiceCli) !=
            crossdesk::platform::InstanceResult::kAcquired) return 1;
    crossdesk::PathManager paths("CrossDesk");
    crossdesk::InitLogger(paths.GetLogPath(), "crossdesk-service-cli");
    return HandleServiceCliCommand(argv[1]);
  }
#endif

#ifdef __linux__
  // Wait before taking the per-user lease so the administrator can provision
  // the login identity with the ordinary device CLI while a desktop is active.
  crossdesk::X11Greeter greeter;
  if (login_host && !greeter.Wait()) return 1;
#endif
  using crossdesk::platform::InstanceResult;
#if CROSSDESK_HAS_UPDATER
  // Installer CLI commands above stay available during maintenance. Ordinary
  // launches (including daemon restarts) must not reopen the installation.
  try {
    if (crossdesk::updater::MaintenanceActive(crossdesk::updater::ExecutablePath()))
      return 0;
  } catch (const std::exception& error) {
    std::cerr << "Cannot check update maintenance: " << error.what() << '\n';
    return 1;
  }
#endif
  using crossdesk::platform::InstanceRole;
  crossdesk::platform::SingleInstanceGuard launcher_instance;
  crossdesk::platform::SingleInstanceGuard client_instance;
  const bool login_launch = HasArgument(argc, argv, "--autostart");
  const bool child = HasArgument(argc, argv, "--child");
  if (!child) {
    const auto result = AcquireInstance(launcher_instance, InstanceRole::kLauncher);
    if (result != InstanceResult::kAcquired)
      return ExitForExistingInstance(result, !login_launch, shortcut_token);
  }
  const auto result = AcquireInstance(client_instance, InstanceRole::kClient, login_launch && !child);
  if (result != InstanceResult::kAcquired)
    return ExitForExistingInstance(result, !child && !login_launch, shortcut_token);

#ifdef __linux__
  if (login_host) {
    crossdesk::Render render;
    return render.RunX11Login(greeter);
  }
  const int exit_code = crossdesk::RunWithLinuxDisplay(
      argc, argv, [&] { return RunApplication(argc, argv, login_launch); }, [&] {
        crossdesk::PathManager paths("CrossDesk");
        if (console.Enable(paths.GetLogPath(), paths.GetCachePath() / "config.ini")) return true;
        std::cerr << "无法初始化日志或控制台，启动失败。\n";
        return false;
      });
  if (console.active()) {
    console.Notify(exit_code == 0 ? console.Text("console_exited")
        : console.Text("console_stopped") + " " + std::to_string(exit_code) +
          "; " + console.Text("console_log_file") + ": " + console.diagnostic_path());
  }
  return exit_code;
#elif defined(_WIN32)
  try {
    return RunApplication(argc, argv, login_launch, shortcut_token);
  } catch (const std::exception& error) {
    crossdesk::platform::WindowsRuntimeDaemon::Instance().Shutdown(false);
    std::string message = "CrossDesk could not continue.\n\n";
    message += error.what();
    if (const auto* system = dynamic_cast<const std::system_error*>(&error)) {
      message += " (" + std::string(system->code().category().name()) + " " +
                 std::to_string(system->code().value()) + ")";
    }
    try {
      crossdesk::get_logger()->error("{}", message);
    } catch (const std::exception&) {
      // The failure itself may have prevented the file logger from opening.
      std::cerr << message << '\n';
    }
    MessageBoxA(nullptr, message.c_str(), "CrossDesk", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return 1;
  }
#else
  return RunApplication(argc, argv, login_launch);
#endif
}
