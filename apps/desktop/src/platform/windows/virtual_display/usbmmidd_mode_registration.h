#pragma once

#include <Windows.h>
#include <memory>
#include <string>
#include <type_traits>

#include "usbmmidd_policy.h"
#include <display_resolution.h>

namespace crossdesk {

// Amyuni reads numbered REG_SZ modes when a monitor is attached. Reserve a
// free entry only for a new privacy output; the default and occupied entries
// belong to the driver or user.
class UsbmmiddModeRegistration {
 public:
  UsbmmiddModeRegistration() = default;
  UsbmmiddModeRegistration(const UsbmmiddModeRegistration&) = delete;
  UsbmmiddModeRegistration& operator=(const UsbmmiddModeRegistration&) = delete;
  ~UsbmmiddModeRegistration() { Reset(); }

  bool Prepare(HKEY root, const wchar_t* path, VirtualDisplayMode mode,
               const wchar_t* state_path = kUsbmmiddInstallMarkerKey) {
    Reset();
    if (!ValidPrivacyFitMode({mode.width, mode.height})) return false;
    // A kernel handle survives a change of worker thread, but is closed by
    // Windows if the helper exits. Only its owner may reclaim the saved slot.
    std::wstring name(state_path);
    std::replace(name.begin(), name.end(), L'\\', L'.');
    Handle lease(CreateEventW(nullptr, TRUE, FALSE,
        (L"Global\\CrossDesk.UsbmmiddModeTable." + name).c_str()), CloseHandle);
    if (!lease || GetLastError() == ERROR_ALREADY_EXISTS) return false;
    HKEY raw = nullptr;
    constexpr REGSAM access = KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY;
    if (RegOpenKeyExW(root, path, 0, access, &raw) != ERROR_SUCCESS) return false;
    Key table(raw, RegCloseKey);
    if (RegCreateKeyExW(root, state_path, 0, nullptr, 0, access, nullptr, &raw, nullptr)
        != ERROR_SUCCESS) return false;
    Key state(raw, RegCloseKey);
    if (!RemoveRecorded(table.get(), state.get())) return false;

    const auto value = Format(mode.width, mode.height);
    int free_slot = -1;
    for (int i = 0; i < 10; ++i) {
      wchar_t existing[64]{};
      DWORD bytes = sizeof(existing);
      const LONG result = RegGetValueW(table.get(), nullptr, std::to_wstring(i).c_str(),
                                       RRF_RT_REG_SZ, nullptr, existing, &bytes);
      if (result == ERROR_SUCCESS && value == existing) return true;
      if (result == ERROR_FILE_NOT_FOUND && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return false;
    const Record record{DWORD(free_slot), DWORD(mode.width), DWORD(mode.height)};
    if (RegSetValueExW(state.get(), kRecord, 0, REG_BINARY,
        reinterpret_cast<const BYTE*>(&record), sizeof(record)) != ERROR_SUCCESS) return false;
    if (RegSetValueExW(table.get(), std::to_wstring(free_slot).c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()), DWORD((value.size() + 1) * sizeof(wchar_t)))
        != ERROR_SUCCESS) {
      RegDeleteValueW(state.get(), kRecord);
      return false;
    }
    table_ = std::move(table);
    state_ = std::move(state);
    lease_ = std::move(lease);
    return true;
  }

  void Reset() {
    if (table_) RemoveRecorded(table_.get(), state_.get());
    table_.reset();
    state_.reset();
    lease_.reset();
  }

 private:
  using Key = std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)>;
  using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
  struct Record { DWORD slot, width, height; };
  static constexpr wchar_t kRecord[] = L"PrivacyUsbmmiddModeSlot";
  static std::wstring Format(DWORD w, DWORD h) {
    return std::to_wstring(w) + L"," + std::to_wstring(h);
  }
  static bool RemoveRecorded(HKEY table, HKEY state) {
    Record saved{};
    DWORD bytes = sizeof(saved);
    const LONG found = RegGetValueW(state, nullptr, kRecord, RRF_RT_REG_BINARY, nullptr, &saved, &bytes);
    if (found == ERROR_FILE_NOT_FOUND) return true;
    if (found != ERROR_SUCCESS || bytes != sizeof(saved) || saved.slot >= 10) return false;
    const auto slot = std::to_wstring(saved.slot);
    wchar_t current[64]{};
    bytes = sizeof(current);
    const LONG read = RegGetValueW(table, nullptr, slot.c_str(), RRF_RT_REG_SZ, nullptr, current, &bytes);
    if (read == ERROR_SUCCESS && Format(saved.width, saved.height) == current) {
      if (RegDeleteValueW(table, slot.c_str()) != ERROR_SUCCESS) return false;
    } else if (read != ERROR_SUCCESS && read != ERROR_FILE_NOT_FOUND &&
               read != ERROR_MORE_DATA && read != ERROR_UNSUPPORTED_TYPE) return false;
    return RegDeleteValueW(state, kRecord) == ERROR_SUCCESS;
  }

  Key table_{nullptr, RegCloseKey}, state_{nullptr, RegCloseKey};
  Handle lease_{nullptr, CloseHandle};
};

}  // namespace crossdesk
