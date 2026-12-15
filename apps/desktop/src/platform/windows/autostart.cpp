#include "platform/autostart_backend.h"

#include <windows.h>
#include <sddl.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "autostart_task.h"
#include "executable_path.h"
#include "rd_log.h"

namespace crossdesk::platform {
namespace {

using Microsoft::WRL::ComPtr;
using Bstr = std::unique_ptr<OLECHAR, decltype(&SysFreeString)>;

constexpr wchar_t kRunKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

Bstr MakeBstr(const std::wstring& value) {
  return Bstr(SysAllocString(value.c_str()), SysFreeString);
}

std::wstring FromUtf8(const std::string& value) {
  if (value.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                       value.c_str(), -1, nullptr, 0);
  if (size <= 0) return {};
  std::wstring result(size, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1,
                           result.data(), size))
    return {};
  result.pop_back();
  return result;
}

std::wstring CurrentUserSid() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<BYTE> data(size);
  const bool read =
      GetTokenInformation(token, TokenUser, data.data(), size, &size) != FALSE;
  CloseHandle(token);
  if (!read) return {};
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(
          reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid))
    return {};
  const std::wstring result(sid);
  LocalFree(sid);
  return result;
}

bool Check(HRESULT result, const char* operation) {
  if (SUCCEEDED(result)) return true;
  LOG_ERROR("Windows autostart {} failed: HRESULT=0x{:08x}", operation,
            static_cast<unsigned long>(result));
  return false;
}

class ComApartment {
 public:
  ComApartment() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
  ~ComApartment() {
    if (SUCCEEDED(result_)) CoUninitialize();
  }
  bool ready() const {
    // Settings can run on a UI thread that already uses a different apartment.
    return result_ == RPC_E_CHANGED_MODE || Check(result_, "initialize COM");
  }

 private:
  HRESULT result_;
};

class TaskScheduler {
 private:
  // COM interfaces must be released before the apartment is uninitialized.
  ComApartment apartment_;
  ComPtr<ITaskService> service_;

 public:
  ComPtr<ITaskFolder> folder;

  bool Open() {
    if (!apartment_.ready()) return false;
    if (!Check(
            CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(service_.GetAddressOf())),
            "create scheduler"))
      return false;
    const VARIANT empty{};
    if (!Check(service_->Connect(empty, empty, empty, empty), "connect"))
      return false;
    auto root = MakeBstr(L"\\");
    return root && Check(service_->GetFolder(root.get(), folder.GetAddressOf()),
                         "open task folder");
  }
};

LONG ReadRunEntry(const std::wstring& app_name, std::wstring* command) {
  DWORD size = 0;
  LONG result = RegGetValueW(HKEY_CURRENT_USER, kRunKey, app_name.c_str(),
                             RRF_RT_REG_SZ, nullptr, nullptr, &size);
  if (result != ERROR_SUCCESS) return result;
  std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
  result = RegGetValueW(HKEY_CURRENT_USER, kRunKey, app_name.c_str(),
                        RRF_RT_REG_SZ, nullptr, buffer.data(), &size);
  if (result == ERROR_SUCCESS) *command = buffer.data();
  return result;
}

bool RemoveRunEntry(const std::wstring& app_name) {
  const LONG result =
      RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, app_name.c_str());
  if (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND ||
      result == ERROR_PATH_NOT_FOUND)
    return true;
  LOG_ERROR("Windows autostart remove Run entry failed: error={}", result);
  return false;
}

bool EnableRunEntry(const std::wstring& app_name,
                    const std::wstring& executable) {
  HKEY key = nullptr;
  const LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                                      KEY_SET_VALUE, nullptr, &key, nullptr);
  if (opened != ERROR_SUCCESS) {
    LOG_ERROR("Windows autostart open Run key failed: error={}", opened);
    return false;
  }
  const std::wstring command = L"\"" + executable + L"\"";
  const LONG result = RegSetValueExW(
      key, app_name.c_str(), 0, REG_SZ,
      reinterpret_cast<const BYTE*>(command.c_str()),
      static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  if (result != ERROR_SUCCESS)
    LOG_ERROR("Windows autostart set Run entry failed: error={}", result);
  return result == ERROR_SUCCESS;
}

bool RegisterLogonTask(const std::wstring& app_name,
                       const std::filesystem::path& executable,
                       const std::function<bool()>& finish_setup) {
  const auto sid = CurrentUserSid();
  if (sid.empty()) return false;
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app_name, sid));
  auto xml = MakeBstr(BuildAutostartTaskXml(
      sid, executable.wstring(), executable.parent_path().wstring(), L"--autostart"));
  auto user = MakeBstr(sid);
  if (!name || !xml || !user) return false;
  VARIANT user_id{};
  user_id.vt = VT_BSTR;
  user_id.bstrVal = user.get();  // Borrowed for this synchronous call.
  const VARIANT empty{};
  ComPtr<ITaskDefinition> previous;
  if (finish_setup) {
    ComPtr<IRegisteredTask> existing;
    const HRESULT found = scheduler.folder->GetTask(name.get(), existing.GetAddressOf());
    if (SUCCEEDED(found)) {
      if (!Check(existing->get_Definition(previous.GetAddressOf()), "read previous logon task"))
        return false;
    } else if (found != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) &&
               found != HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
      Check(found, "query previous logon task");
      return false;
    }
  }
  ComPtr<IRegisteredTask> task;
  if (!Check(scheduler.folder->RegisterTask(
                 name.get(), xml.get(), TASK_CREATE_OR_UPDATE, user_id, empty,
                 TASK_LOGON_INTERACTIVE_TOKEN, empty, task.GetAddressOf()),
             "register elevated logon task")) return false;
  if (!finish_setup || finish_setup()) return true;

  if (previous) {
    ComPtr<IRegisteredTask> restored;
    Check(scheduler.folder->RegisterTaskDefinition(
              name.get(), previous.Get(), TASK_UPDATE | TASK_IGNORE_REGISTRATION_TRIGGERS,
              user_id, empty, TASK_LOGON_INTERACTIVE_TOKEN, empty, restored.GetAddressOf()),
          "restore previous logon task");
  } else {
    Check(scheduler.folder->DeleteTask(name.get(), 0), "remove new logon task");
  }
  return false;
}

bool RemoveLogonTask(const std::wstring& app_name) {
  const auto sid = CurrentUserSid();
  if (sid.empty()) return false;
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app_name, sid));
  if (!name) return false;
  const HRESULT result = scheduler.folder->DeleteTask(name.get(), 0);
  return result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
         result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND) ||
         Check(result, "delete logon task");
}

// Uninstall and ordinary migrations require this exact installation. After
// service relocation the caller can also recognize its own renamed directory.
bool ReadInstalledAction(IRegisteredTask* task, const std::wstring& executable,
                         ComPtr<ITaskDefinition>& definition,
                         ComPtr<IExecAction>& exec, bool* relocated = nullptr) {
  if (relocated) *relocated = false;
  ComPtr<IActionCollection> actions;
  ComPtr<IAction> action;
  LONG count = 0;
  if (!Check(task->get_Definition(definition.GetAddressOf()), "read task definition") ||
      !Check(definition->get_Actions(actions.GetAddressOf()), "read task actions") ||
      !Check(actions->get_Count(&count), "count task actions")) return false;
  if (count != 1) return true;
  if (!Check(actions->get_Item(1, action.GetAddressOf()), "read task action")) return false;
  const HRESULT result = action.As(&exec);
  if (result == E_NOINTERFACE) return true;
  if (!Check(result, "read executable action")) return false;
  BSTR raw_path = nullptr;
  if (!Check(exec->get_Path(&raw_path), "read task executable")) return false;
  Bstr path(raw_path, SysFreeString);
  if (!path || _wcsicmp(path.get(), executable.c_str()) != 0) {
    const std::filesystem::path registered(path ? path.get() : L"");
    if (relocated && registered.is_absolute() &&
        _wcsicmp(registered.filename().c_str(),
                 std::filesystem::path(executable).filename().c_str()) == 0)
      *relocated = true;
    else
      exec.Reset();
  }
  return true;
}

// Retry the 1.7.7 logon task in XML form when Scheduler rejects the COM
// definition update. The XML carries the original principal, triggers and
// settings. A logon-only task can be updated without firing on registration.
HRESULT RepairLegacyLogonTask(ITaskFolder* folder, BSTR name,
                              ITaskDefinition* definition,
                              IRegisteredTask** updated) {
  ComPtr<ITriggerCollection> triggers;
  HRESULT result = definition->get_Triggers(triggers.GetAddressOf());
  if (FAILED(result)) return result;
  LONG count = 0;
  result = triggers->get_Count(&count);
  if (FAILED(result)) return result;
  if (count != 1) return E_INVALIDARG;
  ComPtr<ITrigger> trigger;
  result = triggers->get_Item(1, trigger.GetAddressOf());
  if (FAILED(result)) return result;
  TASK_TRIGGER_TYPE2 type;
  result = trigger->get_Type(&type);
  if (FAILED(result)) return result;
  if (type != TASK_TRIGGER_LOGON) return E_INVALIDARG;

  BSTR raw_xml = nullptr;
  result = definition->get_XmlText(&raw_xml);
  Bstr xml(raw_xml, SysFreeString);
  if (FAILED(result)) return result;
  const VARIANT empty{};
  return folder->RegisterTask(name, xml.get(), TASK_UPDATE, empty, empty,
                              TASK_LOGON_NONE, empty, updated);
}

bool MigrateLogonTask(const std::wstring& app_name, const std::wstring& executable,
                      bool relocate_login_task) {
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  ComPtr<IRegisteredTaskCollection> tasks;
  if (!Check(scheduler.folder->GetTasks(TASK_ENUM_HIDDEN, tasks.GetAddressOf()),
             "enumerate logon tasks"))
    return false;
  LONG count = 0;
  if (!Check(tasks->get_Count(&count), "count logon tasks")) return false;
  const auto prefix = app_name + L" Autostart ";
  std::wstring own_task;
  if (relocate_login_task) {
    const auto sid = CurrentUserSid();
    if (sid.empty()) return false;
    own_task = AutostartTaskName(app_name, sid);
  }
  bool all_updated = true;
  for (LONG index = 1; index <= count; ++index) {
    VARIANT item{};
    item.vt = VT_I4;
    item.lVal = index;
    ComPtr<IRegisteredTask> task;
    if (!Check(tasks->get_Item(item, task.GetAddressOf()), "read logon task"))
      return false;
    BSTR raw_name = nullptr;
    if (!Check(task->get_Name(&raw_name), "read task name")) return false;
    Bstr name(raw_name, SysFreeString);
    const std::wstring task_text(name.get() ? name.get() : L"");
    if (task_text.compare(0, prefix.size(), prefix) != 0) continue;
    ComPtr<ITaskDefinition> definition;
    ComPtr<IExecAction> exec;
    bool relocated = false;
    if (!ReadInstalledAction(task.Get(), executable, definition, exec,
                             task_text == own_task ? &relocated : nullptr)) return false;
    if (!exec) continue;
    BSTR raw_args = nullptr;
    if (!Check(exec->get_Arguments(&raw_args), "read logon arguments")) return false;
    Bstr args(raw_args, SysFreeString);
    if (args && *args.get() && (!relocated || wcscmp(args.get(), L"--autostart") != 0))
      continue;  // Already current or customized.
    if (relocated) {
      VARIANT_BOOL enabled = VARIANT_FALSE;
      if (!Check(task->get_Enabled(&enabled), "read login task state")) return false;
      if (enabled != VARIANT_TRUE) continue;
      auto path = MakeBstr(executable);
      auto directory = MakeBstr(std::filesystem::path(executable).parent_path().wstring());
      if (!path || !directory || !Check(exec->put_Path(path.get()), "update login executable") ||
          !Check(exec->put_WorkingDirectory(directory.get()), "update login directory")) return false;
    }
    auto marker = MakeBstr(L"--autostart");
    if (!marker || !Check(exec->put_Arguments(marker.get()), "set logon arguments"))
      return false;
    ComPtr<IPrincipal> principal;
    TASK_LOGON_TYPE logon;
    BSTR raw_user = nullptr;
    if (!Check(definition->get_Principal(principal.GetAddressOf()),
               "read task principal") ||
        !Check(principal->get_LogonType(&logon), "read task logon type"))
      return false;
    if (logon != TASK_LOGON_INTERACTIVE_TOKEN) continue;
    if (!Check(principal->get_UserId(&raw_user), "read task principal user")) return false;
    Bstr user(raw_user, SysFreeString);
    if (!user || !*user.get()) continue;
    VARIANT user_id{};
    user_id.vt = VT_BSTR;
    user_id.bstrVal = user.get();
    const VARIANT empty{};
    ComPtr<IRegisteredTask> updated;
    HRESULT result = scheduler.folder->RegisterTaskDefinition(
        name.get(), definition.Get(), TASK_UPDATE | TASK_IGNORE_REGISTRATION_TRIGGERS,
        user_id, empty, TASK_LOGON_INTERACTIVE_TOKEN, empty, updated.GetAddressOf());
    if (result == E_INVALIDARG) {
      LOG_INFO("Windows rejected the legacy logon task update (0x80070057); retrying with task XML");
      result = RepairLegacyLogonTask(scheduler.folder.Get(), name.get(), definition.Get(),
                                     updated.ReleaseAndGetAddressOf());
    }
    if (!Check(result, "update logon arguments")) {
      all_updated = false;
      continue;
    }
    ComPtr<ITaskDefinition> saved;
    ComPtr<IExecAction> saved_exec;
    BSTR raw_saved_args = nullptr;
    if (!updated || !ReadInstalledAction(updated.Get(), executable, saved, saved_exec) ||
        !saved_exec || !Check(saved_exec->get_Arguments(&raw_saved_args), "read saved logon arguments")) {
      all_updated = false;
      continue;
    }
    Bstr saved_args(raw_saved_args, SysFreeString);
    if (!saved_args || wcscmp(saved_args.get(), marker.get()) != 0) {
      LOG_WARN("Windows did not retain the silent startup argument");
      all_updated = false;
    }
  }
  return all_updated;
}

}  // namespace

std::string GetAutostartExecutablePath() {
  return std::filesystem::path(CurrentExecutablePath()).u8string();
}

bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path) {
  return EnableAutostart(app_name, executable_path, {});
}

bool EnableAutostart(const std::string& app_name, const std::string& executable_path,
                     const std::function<bool()>& finish_setup) {
  const auto name = FromUtf8(app_name);
  const auto path = FromUtf8(executable_path);
  if (name.empty() || path.empty()) return false;
  const std::filesystem::path executable(path);
  std::error_code error;
  if (!executable.is_absolute() ||
      !std::filesystem::is_regular_file(executable, error))
    return false;
  if (!kAutostartRequiresElevation) return EnableRunEntry(name, path);
  // Do not remove the old entry unless registering its replacement succeeded.
  if (!RegisterLogonTask(name, executable, finish_setup)) return false;
  RemoveRunEntry(name);
  return true;
}

bool DisableAutostart(const std::string& app_name) {
  const auto name = FromUtf8(app_name);
  if (name.empty()) return false;
  // Portable builds must not modify an installed build's elevated task.
  if (kAutostartRequiresElevation && !RemoveLogonTask(name)) return false;
  return RemoveRunEntry(name);
}

bool IsAutostartEnabled(const std::string& app_name) {
  const auto app = FromUtf8(app_name);
  if (app.empty()) return false;
  if (!kAutostartRequiresElevation) {
    std::wstring command;
    return ReadRunEntry(app, &command) == ERROR_SUCCESS;
  }
  const auto sid = CurrentUserSid();
  if (sid.empty()) return false;
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app, sid));
  if (!name) return false;
  ComPtr<IRegisteredTask> task;
  if (FAILED(scheduler.folder->GetTask(name.get(), task.GetAddressOf())))
    return false;
  VARIANT_BOOL enabled = VARIANT_FALSE;
  return SUCCEEDED(task->get_Enabled(&enabled)) && enabled == VARIANT_TRUE;
}

bool MigrateLegacyAutostart(const std::string& app_name) {
  return MigrateInstalledAutostart(app_name, false);
}

bool MigrateInstalledAutostart(const std::string& app_name, bool relocate_login_task) {
  if (!kAutostartRequiresElevation) return true;
  std::wstring command;
  const auto name = FromUtf8(app_name);
  const auto executable = GetAutostartExecutablePath();
  if (name.empty() || executable.empty()) return false;
  const auto path = FromUtf8(executable);
  const LONG result = ReadRunEntry(name, &command);
  if (result == ERROR_SUCCESS) {
    if (command.size() >= 2 && command.front() == L'"' && command.back() == L'"')
      command = command.substr(1, command.size() - 2);
    if (_wcsicmp(command.c_str(), path.c_str()) == 0 &&
        !EnableAutostart(app_name, executable))
      return false;
  } else if (result != ERROR_FILE_NOT_FOUND && result != ERROR_PATH_NOT_FOUND) {
    return false;
  }
  return MigrateLogonTask(name, path, relocate_login_task);
}

namespace {

bool CollectInstalledAutostart(const std::string& app_name,
                              const std::wstring& executable,
                              TaskScheduler& scheduler,
                              std::vector<std::wstring>& matching_tasks,
                              bool& matching_run_entry) {
  matching_tasks.clear();
  matching_run_entry = false;
  const auto name = FromUtf8(app_name);
  if (name.empty() || executable.empty()) return false;
  if (!scheduler.Open()) return false;
  ComPtr<IRegisteredTaskCollection> tasks;
  if (!Check(scheduler.folder->GetTasks(TASK_ENUM_HIDDEN, tasks.GetAddressOf()),
             "enumerate logon tasks"))
    return false;
  LONG count = 0;
  if (!Check(tasks->get_Count(&count), "count logon tasks")) return false;
  const auto prefix = name + L" Autostart ";
  for (LONG index = 1; index <= count; ++index) {
    VARIANT item{};
    item.vt = VT_I4;
    item.lVal = index;
    ComPtr<IRegisteredTask> task;
    if (!Check(tasks->get_Item(item, task.GetAddressOf()), "read logon task"))
      return false;
    BSTR raw_name = nullptr;
    if (!Check(task->get_Name(&raw_name), "read task name")) return false;
    Bstr task_name(raw_name, SysFreeString);
    const std::wstring task_text(task_name.get() ? task_name.get() : L"");
    if (task_text.compare(0, prefix.size(), prefix) != 0) continue;
    ComPtr<ITaskDefinition> definition;
    ComPtr<IExecAction> exec;
    if (!ReadInstalledAction(task.Get(), executable, definition, exec)) return false;
    if (exec) matching_tasks.push_back(task_text);
  }
  std::wstring command;
  const LONG result = ReadRunEntry(name, &command);
  if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND)
    return true;
  if (result != ERROR_SUCCESS) return false;
  if (command.size() >= 2 && command.front() == L'"' && command.back() == L'"')
    command = command.substr(1, command.size() - 2);
  matching_run_entry = _wcsicmp(command.c_str(), executable.c_str()) == 0;
  return true;
}

}  // namespace

bool IsInstalledAutostartAbsent(const std::string& app_name) {
  TaskScheduler scheduler;
  std::vector<std::wstring> tasks;
  bool run_entry = false;
  return CollectInstalledAutostart(app_name, CurrentExecutablePath(), scheduler,
                                   tasks, run_entry) &&
         tasks.empty() && !run_entry;
}

bool RemoveInstalledAutostart(const std::string& app_name) {
  return RemoveInstalledAutostart(app_name, CurrentExecutablePath());
}

bool RemoveInstalledAutostart(const std::string& app_name,
                              const std::wstring& executable) {
  TaskScheduler scheduler;
  std::vector<std::wstring> tasks;
  bool run_entry = false;
  if (!CollectInstalledAutostart(app_name, executable, scheduler, tasks, run_entry))
    return false;
  // Collect names first; deleting during enumeration can change its indices.
  for (const auto& task : tasks) {
    auto task_name = MakeBstr(task);
    if (!task_name || !Check(scheduler.folder->DeleteTask(task_name.get(), 0),
                             "remove installed logon task"))
      return false;
  }
  return !run_entry || RemoveRunEntry(FromUtf8(app_name));
}

}  // namespace crossdesk::platform
