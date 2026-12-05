#include "linux_unlock.h"

#include <libintl.h>
#include <locale.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-login.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "credential_store.h"

namespace crossdesk::linux_unlock {
struct HostRequest {
  std::atomic<Outcome> outcome{Outcome::pending};
};

namespace {
using namespace std::chrono_literals;
using Bus = std::unique_ptr<sd_bus, decltype(&sd_bus_flush_close_unref)>;
using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;
constexpr char kLogin[] = "org.freedesktop.login1";
constexpr char kSession[] = "org.freedesktop.login1.Session";
constexpr char kManager[] = "org.gnome.DisplayManager.Manager";
constexpr char kPath[] = "/org/gnome/DisplayManager/Session";
constexpr char kVerifier[] = "org.gnome.DisplayManager.UserVerifier";
constexpr char kService[] = "gdm-password";
constexpr uint64_t kCallTimeout = 2000000;

std::string TakeString(char* value) {
  std::string result = value ? value : "";
  std::free(value);
  return result;
}

std::string SessionProperty(int (*read)(const char*, char**), const std::string& id) {
  char* value = nullptr;
  read(id.c_str(), &value);
  return TakeString(value);
}

Bus SystemBus() {
  sd_bus* bus = nullptr;
  if (sd_bus_open_system(&bus) >= 0) sd_bus_set_method_call_timeout(bus, kCallTimeout);
  return {bus, sd_bus_flush_close_unref};
}

// A systemd user service may live outside the session scope. GDM also resolves
// such callers to their user's graphical session. Never follow a different VT.
LockedConsole ReadConsole(bool want_locked) {
  if (getuid() == 0 || geteuid() != getuid() || std::getenv("CROSSDESK_HEADLESS_ACTIVE")) return {};
  const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  if (!desktop || (":" + std::string(desktop) + ":").find(":GNOME:") == std::string::npos)
    return {};
  char* value = nullptr;
  if (sd_pid_get_session(0, &value) < 0 && sd_uid_get_display(getuid(), &value) < 0) return {};
  const auto id = TakeString(value);
  const char* inherited = std::getenv("XDG_SESSION_ID");
  if (inherited && *inherited && id != inherited) return {};
  uid_t owner;
  if (sd_session_get_uid(id.c_str(), &owner) < 0 || owner != getuid() ||
      sd_session_is_active(id.c_str()) <= 0 || sd_session_is_remote(id.c_str()) != 0 ||
      SessionProperty(sd_session_get_class, id) != "user" ||
      SessionProperty(sd_session_get_seat, id).empty() ||
      !SessionProperty(sd_session_get_service, id).starts_with("gdm-"))
    return {};
  const auto type = SessionProperty(sd_session_get_type, id);
  if (type != "wayland" && type != "x11") return {};

  auto bus = SystemBus();
  sd_bus_message* raw = nullptr;
  if (!bus || sd_bus_call_method(bus.get(), kLogin, "/org/freedesktop/login1",
                                 "org.freedesktop.login1.Manager", "GetSession", nullptr, &raw, "s",
                                 id.c_str()) < 0)
    return {};
  Message session(raw, sd_bus_message_unref);
  const char* path = nullptr;
  int locked = 0;
  if (sd_bus_message_read(session.get(), "o", &path) <= 0 ||
      sd_bus_get_property_trivial(bus.get(), kLogin, path, kSession, "LockedHint", nullptr, 'b',
                                  &locked) < 0 ||
      bool(locked) != want_locked)
    return {};
  value = nullptr;
  if (sd_bus_get_property_string(bus.get(), kLogin, path, kSession, "Name", nullptr, &value) < 0)
    return {};
  auto name = TakeString(value);
  if (name.empty()) return {};
  return {id, name, "linux:" + std::to_string(owner) + ":" + name};
}

bool PasswordAuthenticationEnabled() {
  // Read the effective GNOME login-screen policy using the system GSettings
  // backend. CrossDesk also links a private GLib for its media stack.
  FILE* result = popen(
      "/usr/bin/gsettings get org.gnome.login-screen enable-password-authentication 2>/dev/null",
      "re");
  if (!result) return false;
  char output[16]{};
  const bool enabled =
      std::fgets(output, sizeof(output), result) && std::strcmp(output, "true\n") == 0;
  return pclose(result) == 0 && enabled;
}

bool Matches(const LockedConsole& expected, bool locked) {
  const auto actual = ReadConsole(locked);
  return !actual.session.empty() && actual.session == expected.session &&
         actual.account == expected.account;
}

Bus OpenVerifier(const std::string& username) {
  auto system = SystemBus();
  Bus peer(nullptr, sd_bus_flush_close_unref);
  sd_bus_message* raw = nullptr;
  if (!system ||
      sd_bus_call_method(system.get(), "org.gnome.DisplayManager",
                         "/org/gnome/DisplayManager/Manager", kManager,
                         "OpenReauthenticationChannel", nullptr, &raw, "s", username.c_str()) < 0)
    return peer;
  Message reply(raw, sd_bus_message_unref);
  const char* address = nullptr;
  sd_bus* connection = nullptr;
  if (sd_bus_message_read(reply.get(), "s", &address) <= 0 ||
      !std::string_view(address).starts_with("unix:") || sd_bus_new(&connection) < 0)
    return peer;
  peer.reset(connection);
  if (sd_bus_set_address(connection, address) < 0 ||
      sd_bus_set_method_call_timeout(connection, kCallTimeout) < 0 || sd_bus_start(connection) < 0)
    peer.reset();
  return peer;
}

bool IsPasswordPrompt(std::string_view prompt) {
  auto trim = [](std::string_view s) { return s.substr(0, s.find_last_not_of(" \t") + 1); };
  if (trim(prompt) == "Password:") return true;
  // PAM supplies localized prompts. Limit gettext's locale to this worker.
  locale_t locale = newlocale(LC_ALL_MASK, "", nullptr);
  if (!locale) return false;
  locale_t previous = uselocale(locale);
  const bool matches = trim(prompt) == trim(dgettext("Linux-PAM", "Password: "));
  uselocale(previous);
  freelocale(locale);
  return matches;
}

bool Answer(sd_bus* bus, const std::string& password) {
  sd_bus_message* raw = nullptr;
  if (sd_bus_message_new_method_call(bus, &raw, nullptr, kPath, kVerifier, "AnswerQuery") < 0)
    return false;
  Message answer(raw, sd_bus_message_unref);
  sd_bus_message_sensitive(raw);
  return sd_bus_message_append(raw, "ss", kService, password.c_str()) >= 0 &&
         sd_bus_call(bus, raw, kCallTimeout, nullptr, nullptr) >= 0;
}

Outcome Authenticate(const LockedConsole& console, credential_store::Secret& password,
                     const std::weak_ptr<HostRequest>& request) {
  // GDM associates reauthentication channels with the caller PID. Only one
  // controller at a time may converse with this process's session worker.
  static std::mutex conversation;
  std::unique_lock lock(conversation, std::try_to_lock);
  if (!lock || request.expired() || !Matches(console, true) || !PasswordAuthenticationEnabled())
    return Outcome::expired;
  auto peer = OpenVerifier(console.username);
  if (!peer || sd_bus_call_method(peer.get(), nullptr, kPath, kVerifier, "BeginVerificationForUser",
                                  nullptr, nullptr, "ss", kService, console.username.c_str()) < 0)
    return Outcome::expired;

  const auto deadline = std::chrono::steady_clock::now() + 20s;
  bool answered = false;
  while (!request.expired() && std::chrono::steady_clock::now() < deadline) {
    sd_bus_message* raw = nullptr;
    const int rc = sd_bus_process(peer.get(), &raw);
    Message signal(raw, sd_bus_message_unref);
    if (rc < 0) break;
    if (!rc) {
      if (sd_bus_wait(peer.get(), 100000) < 0) break;
      continue;
    }
    if (!raw || !sd_bus_message_is_signal(raw, kVerifier, nullptr) ||
        std::strcmp(sd_bus_message_get_path(raw), kPath) != 0)
      continue;
    const char* service = nullptr;
    if (sd_bus_message_read(raw, "s", &service) <= 0 || std::strcmp(service, kService) != 0)
      continue;
    const std::string_view member = sd_bus_message_get_member(raw);
    if (member == "SecretInfoQuery") {
      const char* prompt = nullptr;
      if (answered || sd_bus_message_read(raw, "s", &prompt) <= 0 || !IsPasswordPrompt(prompt) ||
          !Matches(console, true) || request.expired() || !Answer(peer.get(), password.text))
        break;
      OPENSSL_cleanse(password.text.data(), password.text.size());
      password.text.clear();
      answered = true;
    } else if (member == "VerificationComplete") {
      // GDM performs the unlock itself. An unrelated manual unlock or a
      // successful password check without an unlocked desktop cannot save a password.
      if (!answered) break;
      while (!request.expired() && std::chrono::steady_clock::now() < deadline) {
        if (Matches(console, false)) return Outcome::accepted;
        std::this_thread::sleep_for(100ms);
      }
      break;
    } else if (member == "VerificationFailed") {
      return answered ? Outcome::rejected : Outcome::expired;
    } else if (member == "InfoQuery" || member == "ServiceUnavailable" ||
               member == "ConversationStopped") {
      break;
    }
  }
  return Outcome::expired;
}
}  // namespace

LockedConsole CurrentLock() {
  auto console = ReadConsole(true);
  if (!console.session.empty() && !PasswordAuthenticationEnabled()) return {};
  return console;
}
bool StillLocked(const LockedConsole& console) { return Matches(console, true); }

std::shared_ptr<HostRequest> Request(const LockedConsole& console, std::string_view password) {
  auto request = std::make_shared<HostRequest>();
  auto secret = std::make_shared<credential_store::Secret>();
  secret->text.assign(password);
  std::thread([console, secret, weak = std::weak_ptr(request)] {
    const auto outcome = Authenticate(console, *secret, weak);
    if (auto active = weak.lock()) active->outcome = outcome;
  }).detach();
  return request;
}
Outcome Poll(const std::shared_ptr<HostRequest>& request) { return request->outcome.load(); }
}  // namespace crossdesk::linux_unlock
