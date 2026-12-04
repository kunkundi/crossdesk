#include "platform/autostart_backend.h"

#import <Foundation/Foundation.h>

#include <limits.h>
#include <mach-o/dyld.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>

namespace crossdesk::platform {
namespace {

std::filesystem::path AutostartPath(const std::string& app_name) {
  const char* home = std::getenv("HOME");
  if (!home || !home[0]) return {};
  return std::filesystem::path(home) / "Library" / "LaunchAgents" /
         (app_name + ".plist");
}

// The GUI domain of the logged-in user, e.g. "gui/501". launchd only accepts
// plists from this domain on behalf of the owning session.
NSString* LaunchAgentDomainTarget() {
  return [NSString stringWithFormat:@"gui/%u", static_cast<unsigned>(getuid())];
}

// A job inside the domain, e.g. "gui/501/CrossDesk": the target that `print`
// and `bootout` take as an argument.
NSString* LaunchAgentServiceTarget(NSString* label) {
  return [NSString stringWithFormat:@"%@/%@", LaunchAgentDomainTarget(), label];
}

int RunLaunchctl(NSArray<NSString*>* arguments) {
  NSTask* task = [[NSTask alloc] init];
  task.executableURL = [NSURL fileURLWithPath:@"/bin/launchctl"];
  task.arguments = arguments;
  task.standardOutput = [NSFileHandle fileHandleWithNullDevice];
  task.standardError = [NSFileHandle fileHandleWithNullDevice];
  NSError* error = nil;
  if (![task launchAndReturnError:&error]) return -1;
  [task waitUntilExit];
  return static_cast<int>(task.terminationStatus);
}

bool LaunchAgentIsLoaded(const std::string& app_name) {
  NSString* label = @(app_name.c_str());
  return RunLaunchctl(@[ @"print", LaunchAgentServiceTarget(label) ]) == 0;
}

bool BootoutLaunchAgent(const std::string& app_name) {
  NSString* label = @(app_name.c_str());
  if (!LaunchAgentIsLoaded(app_name)) return true;
  RunLaunchctl(@[ @"bootout", LaunchAgentServiceTarget(label) ]);
  // bootout is asynchronous; the plist is the source of truth either way.
  return !LaunchAgentIsLoaded(app_name);
}

// Registers the plist with launchd so the job starts at the next login instead
// of waiting for one. `bootstrap` takes the domain and the plist path, not the
// service target.
bool BootstrapLaunchAgent(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;
  // A job that is already registered keeps running from the plist it was
  // loaded with, so drop the old registration before registering the new one.
  BootoutLaunchAgent(app_name);
  NSString* plist = @(path.c_str());
  if (RunLaunchctl(@[ @"bootstrap", LaunchAgentDomainTarget(), plist ]) == 0) {
    return true;
  }
  // The domain rejects a plist whose label is already registered; a job that
  // is loaded after the attempt is the outcome we want regardless.
  return LaunchAgentIsLoaded(app_name);
}

enum class LaunchAgentState { kFailed, kUnchanged, kChanged };

LaunchAgentState ConfigureLaunchAgent(const std::string& app_name,
                                      const std::string& executable_path,
                                      bool create) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return LaunchAgentState::kFailed;

  std::error_code error;
  @autoreleasepool {
    NSString* label = @(app_name.c_str());
    NSString* executable = @(executable_path.c_str());
    NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
    NSMutableDictionary* agent = [NSMutableDictionary dictionary];
    NSArray* arguments = @[executable];
    if (std::filesystem::exists(path, error)) {
      // Add the marker to our existing job without losing launchd overrides.
      NSDictionary* existing = [NSDictionary dictionaryWithContentsOfURL:url error:nullptr];
      if (!existing) return LaunchAgentState::kFailed;
      arguments = existing[@"ProgramArguments"];
      if (![existing[@"Label"] isEqual:label] || ![arguments isKindOfClass:NSArray.class] ||
          ![arguments.firstObject isEqual:executable]) {
        return create ? LaunchAgentState::kFailed : LaunchAgentState::kUnchanged;
      }
      if ([arguments containsObject:@"--autostart"] || (!create && arguments.count != 1)) {
        return LaunchAgentState::kUnchanged;
      }
      [agent addEntriesFromDictionary:existing];
    } else {
      if (error) return LaunchAgentState::kFailed;
      if (!create) return LaunchAgentState::kUnchanged;
      std::filesystem::create_directories(path.parent_path(), error);
      if (error) return LaunchAgentState::kFailed;
      agent[@"Label"] = label;
      agent[@"RunAtLoad"] = @YES;
    }
    agent[@"ProgramArguments"] = [arguments arrayByAddingObject:@"--autostart"];
    NSData* plist = [NSPropertyListSerialization
        dataWithPropertyList:agent format:NSPropertyListXMLFormat_v1_0
                     options:0 error:nullptr];
    if (![plist writeToURL:url options:NSDataWritingAtomic error:nullptr]) {
      return LaunchAgentState::kFailed;
    }
    return LaunchAgentState::kChanged;
  }
}

}  // namespace

std::string GetAutostartExecutablePath() {
  char path[PATH_MAX] = {};
  uint32_t size = sizeof(path);
  if (_NSGetExecutablePath(path, &size) != 0) return {};
  char resolved[PATH_MAX] = {};
  return realpath(path, resolved) ? std::string(resolved) : std::string(path);
}

bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path) {
  const LaunchAgentState state =
      ConfigureLaunchAgent(app_name, executable_path, true);
  if (state == LaunchAgentState::kFailed) return false;
  if (state == LaunchAgentState::kUnchanged && LaunchAgentIsLoaded(app_name)) {
    // The plist is already right and registered; re-bootstrapping would end
    // the running instance and start a second one.
    return true;
  }
  return BootstrapLaunchAgent(app_name);
}

bool MigrateLegacyAutostart(const std::string& app_name) {
  const auto executable = GetAutostartExecutablePath();
  if (executable.empty()) return false;
  const LaunchAgentState state =
      ConfigureLaunchAgent(app_name, executable, false);
  if (state == LaunchAgentState::kFailed) return false;
  // The installer runs this for every account, including users without an
  // active GUI session whose domain does not exist yet. The job loads at the
  // next login either way, so a failed bootstrap must not fail the migration.
  if (state == LaunchAgentState::kChanged) BootstrapLaunchAgent(app_name);
  return true;
}

bool DisableAutostart(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;
  // Unregister first: a job that is still loaded would be started by launchd
  // from a plist that no longer exists.
  BootoutLaunchAgent(app_name);
  std::error_code error;
  return std::filesystem::remove(path, error) && !error;
}

bool IsAutostartEnabled(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  return !path.empty() && std::filesystem::is_regular_file(path);
}

}  // namespace crossdesk::platform
