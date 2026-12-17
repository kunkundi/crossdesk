/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SESSION_UI_PROCESSES_H_
#define _SESSION_UI_PROCESSES_H_

#include <Windows.h>
#include <TlHelp32.h>

#include <cwchar>

namespace crossdesk {

struct SessionUiProcesses {
  bool logon = false;
  bool consent = false;
  bool lock_app = false;
  bool complete = false;
};

inline SessionUiProcesses QuerySessionUiProcesses(DWORD session_id) {
  SessionUiProcesses result;
  if (session_id == 0xFFFFFFFF) return result;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return result;

  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  result.complete = true;
  BOOL more = Process32FirstW(snapshot, &entry);
  for (; more; more = Process32NextW(snapshot, &entry)) {
    bool* found;
    if (_wcsicmp(entry.szExeFile, L"LogonUI.exe") == 0) found = &result.logon;
    else if (_wcsicmp(entry.szExeFile, L"Consent.exe") == 0) found = &result.consent;
    else if (_wcsicmp(entry.szExeFile, L"LockApp.exe") == 0) found = &result.lock_app;
    else continue;
    DWORD session = 0;
    if (!ProcessIdToSessionId(entry.th32ProcessID, &session)) {
      // The user-session helper may not be able to inspect a SYSTEM process.
      result.complete = false;
    } else if (session == session_id) {
      *found = true;
    }
    if (result.logon && result.consent && result.lock_app) break;
  }
  if (!more && GetLastError() != ERROR_NO_MORE_FILES) result.complete = false;
  CloseHandle(snapshot);
  return result;
}

}  // namespace crossdesk

#endif
