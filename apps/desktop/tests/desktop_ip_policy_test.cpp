#include "runtime/host_ip_policy.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void TestHostAcknowledgement() {
  crossdesk::HostIpPolicy policy;
  Check(!policy.Ready() && !policy.Begin(true), "An older or detached host cannot enable IP-only");
  Check(!policy.BlocksIdViewer(false), "Legacy policy defaults to allowing ID");
  Check(policy.BlocksIdViewer(true), "Saved policy blocks detached ID fallback");
  policy.Report(false);
  Check(policy.Ready() && !policy.ConfirmedOnly(), "ID enabled after verified host report");
  auto request = policy.Begin(true);
  Check(request.has_value(), "Toggle requires a verified host report");
  Check(policy.BlocksIdViewer(false) && !policy.ConfirmedOnly(), "No ID viewer and no false success while pending");
  policy.Report(false);
  Check(policy.Pending() && !policy.ConfirmedOnly(), "An old heartbeat is not an acknowledgement");
  Check(!policy.Reject(*request + 1), "Do not consume an unrelated rejection");
  policy.Report(std::nullopt);
  Check(policy.HasReport() && !policy.Ready() && !policy.ConfirmedOnly(), "Host must drain old ID transports before confirming");
  policy.Report(true);
  Check(policy.ConfirmedOnly() && !policy.Pending(), "Closed SYSTEM transport confirms IP-only");
  Check(!policy.Detach() && !policy.ConfirmedOnly() && policy.BlocksIdViewer(false),
        "Detach invalidates confirmation, not the managed viewer gate");
  policy.Report(true);
  request = policy.Begin(false);
  Check(request && policy.BlocksIdViewer(true), "Keep blocking while restoring ID");
  Check(policy.Reject(*request) && policy.ConfirmedOnly(), "Persist failure keeps the verified host policy active");
  request = policy.Begin(false);
  Check(request && policy.Detach() && !policy.Ready() && policy.BlocksIdViewer(true),
        "Disconnect while applying is not permission to use ID");
  policy.Report(false);
  Check(!policy.BlocksIdViewer(true) && !policy.ConfirmedOnly(), "Confirmed restore permits ID, even if GUI cache is stale");
  Check(policy.Begin(true).has_value() && policy.Detach(), "Enable interrupted before confirmation");
  Check(policy.BlocksIdViewer(false) && !policy.ConfirmedOnly(), "Interrupted enable fails closed locally");
  policy.Report(true);
  Check(policy.ConfirmedOnly(), "Reattachment can confirm a change saved before the lost reply");
}

std::string Read(const std::filesystem::path& file) {
  std::ifstream input(file, std::ios::binary);
  Check(bool(input), "Run from the repository (runtime source was not found)");
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string_view Section(std::string_view source, std::string_view start, std::string_view end) {
  const auto pos = source.find(start);
  Check(pos != source.npos, "Missing regression anchor");
  const auto stop = source.find(end, pos + start.size());
  Check(stop != source.npos, "Missing regression anchor");
  return source.substr(pos, stop - pos);
}

bool Before(std::string_view source, std::string_view a, std::string_view b) {
  const auto first = source.find(a);
  const auto second = source.find(b);
  return first != source.npos && second != source.npos && first < second;
}

// Architectural smoke checks are deliberately not end-to-end transport tests.
// They keep all ID entry points wired into the native policy under test, and
// guard against substituting the global network shutdown for selective cleanup.
void TestRuntimeWiring(std::filesystem::path root) {
  while (!std::filesystem::exists(root / "apps/desktop/src/gui")) {
    Check(root != root.parent_path(), "Cannot locate the repository root");
    root = root.parent_path();
  }
  const auto desktop = root / "apps/desktop/src";
  const auto runtime = Read(desktop / "gui/runtime/gui_runtime.cpp");
  const auto create = Section(runtime, "int GuiRuntime::CreateConnectionPeer", "void GuiRuntime::ReloadRecentConnections");
  Check(Before(create, "!managed_host_frontend_ && !IdConnectionsAllowed()", "MiniRtcCreatePeerWithVideoCodec"),
        "Both ordinary GUI and SYSTEM host must gate peer creation before MiniRTC");
  const auto proxy = Section(create, "if (managed_host_frontend_)", "// An incoming connection");
  Check(proxy.find("BindLocalPeer") != proxy.npos && proxy.find("MiniRtcInit(") == proxy.npos,
        "Managed GUI keeps the IPC proxy, not a second signaling connection");
  const auto connection = Read(desktop / "gui/runtime/connection_runtime.cpp");
  const auto stop = Section(connection, "void GuiRuntime::StopIdConnections", "bool GuiRuntime::IdConnectionsStopped");
  Check(Before(stop, "!session->lan_session_", "CloseRemoteSession(session)") &&
        stop.find("CloseAllRemoteSessions") == stop.npos && stop.find("lan_->Stop") == stop.npos,
        "IP-only teardown must not stop LAN sessions or listeners");
  const auto connect = Section(connection, "int GuiRuntime::ConnectTo", "}  // namespace crossdesk");
  Check(Before(connect, "!IdConnectionsAllowed()", "MiniRtcCreatePeerWithVideoCodec"),
        "Outgoing viewer path, including DeskHub/rejoins, must not bypass policy");
  const auto reconnect = Section(connection, "int GuiRuntime::ForceSignalReconnect", "void GuiRuntime::CloseRemoteSession");
  Check(Before(reconnect, "!IdConnectionsAllowed()", "PeerReconnectSignal"),
        "Reconnect and registration must not bypass policy");
  const auto host = Read(desktop / "platform/windows/gui/application/local_host_application.cpp");
  const auto apply = Section(host, "op == \"ip_policy\"", "op == \"config\"");
  Check(Before(apply, "shared_identity_->Publish", "UsePersistedHostIpPolicy") &&
        Before(apply, "UsePersistedHostIpPolicy", "StopIdConnections"),
        "SYSTEM snapshot must persist before switching transport policy");
  Check(host.find("IdConnectionsStopped() ? Json(true) : Json(nullptr)") != host.npos,
        "Do not confirm IP-only before SYSTEM peer cleanup");
  const auto unattended = Read(desktop / "platform/windows/gui/application/unattended_application.cpp");
  Check(Before(unattended, "IdConnectionsAllowed()", "CreateConnectionPeer()"),
        "SYSTEM retry loop must respect IP-only");
  const auto application = Read(desktop / "gui/application/gui_application.cpp");
  const auto startup = Section(application, "int GuiApplication::Run", "void GuiApplication::InitializeLogger");
  Check(Before(startup, "console_ip_only_unsupported", "InitializeModules()"),
        "Linux headless must reject an IP-only profile before creating the ID peer");
}

}  // namespace

int main() {
  try {
    TestHostAcknowledgement();
    TestRuntimeWiring(std::filesystem::current_path());
    std::cout << "Desktop IP-only policy tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
