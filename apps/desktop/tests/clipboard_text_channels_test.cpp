#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "clipboard_text_channels.h"
#include "clipboard_write_ack_policy.h"

namespace {

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(current / "libs/wire/include/web_clipboard_protocol.h")) {
      return current;
    }
    current = current.parent_path();
  }
  return {};
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return {};
  std::ostringstream stream;
  stream << file.rdbuf();
  return stream.str();
}

bool ExpectContains(const char* name, const std::string& value,
                    const std::string& expected) {
  if (value.find(expected) != std::string::npos) return true;
  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}

bool VerifyCapabilityPolicy() {
  using crossdesk::ResolveClipboardWriteAckCapability;
  if (!ResolveClipboardWriteAckCapability(true, true, false, false) ||
      ResolveClipboardWriteAckCapability(true, false, false, true) ||
      !ResolveClipboardWriteAckCapability(true, false, true, true) ||
      ResolveClipboardWriteAckCapability(true, true, true, false) ||
      ResolveClipboardWriteAckCapability(false, true, true, true)) {
    std::cerr << "clipboard write acknowledgment policy mismatch\n";
    return false;
  }
  return true;
}

bool VerifyReceiptClearedWhenAcknowledgmentsAreDisabled() {
  crossdesk::ClipboardTextChannels channels;
  channels.SetSupport("controller", true, true);
  const auto receipt = channels.StartWrite("controller", 7);
  if (!receipt || receipt->state != crossdesk::ClipboardTextChannels::WriteState::Pending ||
      channels.LastWrite("controller", 7) != receipt) {
    std::cerr << "acknowledged clipboard write did not create a pending receipt\n";
    return false;
  }

  channels.Acknowledge("controller", receipt->id, false);
  if (receipt->state != crossdesk::ClipboardTextChannels::WriteState::Rejected) {
    std::cerr << "rejected clipboard write did not update its receipt\n";
    return false;
  }

  channels.SetSupport("controller", true, false);
  if (receipt->state != crossdesk::ClipboardTextChannels::WriteState::Rejected ||
      channels.LastWrite("controller", 7) || channels.StartWrite("controller", 8)) {
    std::cerr << "disabling write acknowledgments did not clear the old receipt\n";
    return false;
  }

  channels.SetSupport("controller", true, true);
  if (!channels.StartWrite("controller", 9)) {
    std::cerr << "re-enabled write acknowledgments did not accept a new receipt\n";
    return false;
  }
  return true;
}

bool VerifyHostCapabilityRefresh() {
  const auto root = FindRepoRoot();
  if (root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return false;
  }

  const std::string peer_events = ReadFile(
      root / "apps/desktop/src/gui/runtime/peer_event_handler.cpp");
  const std::string application = ReadFile(
      root / "apps/desktop/src/gui/application/gui_application.cpp");
  const auto send_start = peer_events.find("void GuiRuntime::SendHostInformation(");
  const auto send_end = peer_events.find("\nvoid ", send_start + 1);
  const std::string send_body = send_start == std::string::npos
      ? std::string{}
      : peer_events.substr(send_start, send_end - send_start);

  bool ok = true;
  ok &= ExpectContains("BuildHostInformation", peer_events,
      "action.i.supports_clipboard_write_ack =\n      ResolveClipboardWriteAckCapability(\n          UserSessionFeaturesAvailable(), clipboard_.SyncEnabled(),\n          unattended_host_, false);");
  ok &= ExpectContains("SendHostInformation", send_body,
      "std::lock_guard publish(host_information_mutex_);\n  auto& host_info = information[\"host_info\"];\n  host_info[\"supports_clipboard_write_ack\"] = ResolveClipboardWriteAckCapability(\n      UserSessionFeaturesAvailable(), clipboard_.SyncEnabled(), unattended_host_,\n      host_info.value(\"supports_clipboard_write_ack\", false));");
  ok &= ExpectContains("SendHostInformation", send_body,
      "const auto message = information.dump();");
  ok &= ExpectContains("SaveClipboardSyncSetting", application,
      "clipboard_.SetSyncEnabled(enabled);\n  for (const auto& id : ConnectedControllers())\n    if (IsAuthorizedController(id)) AnnounceHostCapabilities(id);");
  return ok;
}

}  // namespace

int main() {
  if (!VerifyCapabilityPolicy() ||
      !VerifyReceiptClearedWhenAcknowledgmentsAreDisabled() ||
      !VerifyHostCapabilityRefresh()) {
    return 1;
  }
  std::cout << "Clipboard write acknowledgment capability passed.\n";
  return 0;
}
