// Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0
#pragma once

// The desktop crash notice's arguments, and what it checks before it may offer
// to start a crashed application again (docs/app-crash-notices.md). Only an
// application that ended because WebView2's browser or renderer process exited
// unhandled is offered a restart, and only with the user's explicit consent.
// Everything here fails closed: an unknown state offers no restart.
//
// Two forms:
//  - kind "webview": the notice the dying application starts itself (no
//    protected device). Nothing is taken from it except the validated package
//    name, its process id and its Windows creation time.
//  - kind "webview-restart": the notice the protected device's authority starts
//    in the desktop user's session after the exact registered process ended
//    with exit code 1 (compat/usb_storage/protected_app_failure.h). Only the
//    package, from the authority's own record. A desktop user running this form
//    gets nothing they could not do with `gesher-launch launch PACKAGE`.

#include <windows.h>
#include <userenv.h>

#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

#include "app_crash_grammar.h"

// The ordinary notices: gesher-launch --app-crash PACKAGE KIND REPORT EVENT.
// A WebView process failure: ... PACKAGE webview REPORT EVENT PID CREATED, where
// PID and CREATED (the process's creation FILETIME) are positive decimals.
// The protected device's notice: gesher-launch --app-crash PACKAGE webview-restart.
struct GesherAppCrashArgs {
  const wchar_t* package = nullptr;
  const char* key = nullptr;  // the notice's catalog key
  const wchar_t* report = nullptr;
  const wchar_t* event = nullptr;
  bool webview = false;
  bool device = false;  // webview-restart: started by the protected authority
  DWORD pid = 0;
  uint64_t created = 0;
};

// A positive decimal (digits only, no sign or leading zero) no larger than `max`.
static inline bool GesherPositiveDecimal(const wchar_t* text, uint64_t max, uint64_t* out) {
  if (text == nullptr || text[0] < L'1' || text[0] > L'9' || wcslen(text) > 20) return false;
  uint64_t value = 0;
  for (const wchar_t* at = text; *at != L'\0'; ++at) {
    if (*at < L'0' || *at > L'9') return false;
    const uint64_t digit = static_cast<uint64_t>(*at - L'0');
    if (value > (max - digit) / 10) return false;
    value = value * 10 + digit;
  }
  *out = value;
  return true;
}

static inline bool GesherParseAppCrashArgs(int argc, wchar_t** argv, GesherAppCrashArgs* out) {
  if (argc == 4 && wcscmp(argv[3], kGesherWebViewRestartKind) == 0) {
    if (!GesherAndroidPackageName(argv[2])) return false;
    out->package = argv[2];
    out->key = "app_crash_webview_device";
    out->report = out->event = L"";
    out->webview = out->device = true;
    return true;
  }
  if (argc < 6) return false;
  const wchar_t* kind = argv[3];
  if (wcscmp(kind, L"generic") == 0) out->key = "app_crash_generic";
  else if (wcscmp(kind, L"bluetooth") == 0) out->key = "app_crash_bluetooth";
  else if (wcscmp(kind, L"security") == 0) out->key = "app_crash_security";
  else if (wcscmp(kind, L"compatibility") == 0) out->key = "app_crash_compatibility";
  else if (wcscmp(kind, L"webview") == 0) out->key = "app_crash_webview";
  else return false;
  out->webview = wcscmp(kind, L"webview") == 0;
  if (argc != (out->webview ? 8 : 6) || wcslen(argv[2]) == 0 || wcslen(argv[2]) > 255 ||
      wcslen(argv[4]) == 0 || wcslen(argv[4]) > 8192 ||
      wcslen(argv[5]) == 0 || wcslen(argv[5]) > 64) return false;
  out->package = argv[2];
  out->report = argv[4];
  out->event = argv[5];
  if (!out->webview) return true;
  uint64_t pid = 0, created = 0;
  if (!GesherAndroidPackageName(argv[2]) || !GesherPositiveDecimal(argv[6], 0xffffffffULL, &pid) ||
      !GesherPositiveDecimal(argv[7], 0x7fffffffffffffffULL, &created)) return false;
  out->pid = static_cast<DWORD>(pid);
  out->created = created;
  return true;
}

static inline uint64_t GesherFileTime(const FILETIME& time) {
  return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

enum class GesherCrashedProcess {
  kEnded,    // no process has that id, or a later process reuses it: it ended
  kHeld,     // the exact process (id and creation time), its handle held
  kUnknown,  // it could not be identified: no restart
};

// Identifies the crashed process by id and creation time. A held handle keeps
// Windows from reusing the id, so waiting on it waits for exactly that process.
// A creation time after this helper's own is impossible (the process started
// this helper) and is rejected.
static inline GesherCrashedProcess GesherHoldCrashedProcess(DWORD pid, uint64_t created,
                                                            HANDLE* held) {
  *held = nullptr;
  FILETIME times[4];
  if (pid == 0 || created == 0 ||
      !GetProcessTimes(GetCurrentProcess(), &times[0], &times[1], &times[2], &times[3]) ||
      created > GesherFileTime(times[0])) {
    return GesherCrashedProcess::kUnknown;
  }
  HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr) {
    // ERROR_INVALID_PARAMETER: no process (running or not yet released) has this id.
    return GetLastError() == ERROR_INVALID_PARAMETER ? GesherCrashedProcess::kEnded
                                                     : GesherCrashedProcess::kUnknown;
  }
  if (!GetProcessTimes(process, &times[0], &times[1], &times[2], &times[3])) {
    CloseHandle(process);
    return GesherCrashedProcess::kUnknown;
  }
  if (GesherFileTime(times[0]) != created) {
    CloseHandle(process);
    // A different process has the id now: never wait on it or treat it as the app.
    return GesherCrashedProcess::kEnded;
  }
  *held = process;
  return GesherCrashedProcess::kHeld;
}

// Whether this process runs as the interactive desktop user, as a Start menu
// shortcut would: not in an AppContainer, not restricted, and in the logon
// session of the window station it shows its windows on. A contained or
// separate-identity process (an app of the protected device) is not, and so is
// never offered a restart it cannot perform as the desktop user. The protected
// authority's notice runs with the desktop user's ordinary token derived from
// their WTS logon (AuthorityLaunch::CreateDesktop: not contained, LUA filtering
// adds no restricting SIDs, the same logon SID) and is expected to pass; that is
// not yet verified on Windows, and a failure offers no restart.
static inline bool GesherInteractiveDesktopUser() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  bool ok = false;
  DWORD container = 1, size = 0;
  if (GetTokenInformation(token, TokenIsAppContainer, &container, sizeof(container), &size) &&
      container == 0 && !IsTokenRestricted(token)) {
    GetTokenInformation(token, TokenGroups, nullptr, 0, &size);
    std::vector<unsigned char> groups_buffer(size);
    DWORD station_size = 0;
    HWINSTA station = GetProcessWindowStation();
    GetUserObjectInformationW(station, UOI_USER_SID, nullptr, 0, &station_size);
    std::vector<unsigned char> station_sid(station_size);
    if (size != 0 && station_size != 0 &&
        GetTokenInformation(token, TokenGroups, groups_buffer.data(), size, &size) &&
        GetUserObjectInformationW(station, UOI_USER_SID, station_sid.data(), station_size,
                                  &station_size) &&
        IsValidSid(station_sid.data())) {
      const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(groups_buffer.data());
      for (DWORD i = 0; i < groups->GroupCount && !ok; ++i) {
        ok = (groups->Groups[i].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID &&
             EqualSid(groups->Groups[i].Sid, station_sid.data());
      }
    }
  }
  CloseHandle(token);
  return ok;
}

// The desktop user's own default environment, as Explorer gives a Start menu
// shortcut (CreateEnvironmentBlock without inheriting this process's): never the
// dying application's (its binder, uid, package, data and log variables).
static inline bool GesherDesktopEnvironment(std::vector<std::wstring>* out) {
  out->clear();
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE,
                        &token)) {
    return false;
  }
  void* block = nullptr;
  const bool created = CreateEnvironmentBlock(&block, token, FALSE) != FALSE;
  CloseHandle(token);
  if (!created) return false;
  for (const wchar_t* at = static_cast<const wchar_t*>(block); *at != L'\0'; at += wcslen(at) + 1) {
    out->emplace_back(at);
  }
  DestroyEnvironmentBlock(block);
  return !out->empty();
}

static inline std::wstring GesherEnvironmentValue(const std::vector<std::wstring>& environment,
                                                  const wchar_t* name) {
  const size_t length = wcslen(name);
  for (const std::wstring& entry : environment) {
    if (entry.size() > length && entry[length] == L'=' &&
        CompareStringOrdinal(entry.c_str(), static_cast<int>(length), name,
                             static_cast<int>(length), TRUE) == CSTR_EQUAL) {
      return entry.substr(length + 1);
    }
  }
  return std::wstring();
}

// The protected authority's notice (kind webview-restart) runs with the
// environment the authority built: the desktop user's own (CreateEnvironmentBlock
// of the WTS token), its profile as GESHER_PROFILE. Its token grants the user only
// TOKEN_QUERY, so it cannot build one itself, and the authority's choice of
// profile must be kept. This process's environment without the variables Gesher
// gives guest processes (ANDROID_* and GESHER_* other than GESHER_PROFILE), so
// that none of a guest's reaches a restart even if this form is started another way.
static inline bool GesherGuestPrivateVariable(const std::wstring& name) {
  auto prefixed = [&](const wchar_t* prefix) {
    const size_t length = wcslen(prefix);
    return name.size() > length &&
           CompareStringOrdinal(name.c_str(), static_cast<int>(length), prefix,
                                static_cast<int>(length), TRUE) == CSTR_EQUAL;
  };
  if (CompareStringOrdinal(name.c_str(), -1, L"GESHER_PROFILE", -1, TRUE) == CSTR_EQUAL) return false;
  return prefixed(L"ANDROID_") || prefixed(L"GESHER_");
}

static inline bool GesherAuthorityEnvironment(std::vector<std::wstring>* out) {
  out->clear();
  wchar_t* current = GetEnvironmentStringsW();
  if (current == nullptr) return false;
  for (const wchar_t* at = current; *at != L'\0'; at += wcslen(at) + 1) {
    const wchar_t* equals = wcschr(at + 1, L'=');
    if (at[0] == L'=' || equals == nullptr) continue;
    if (GesherGuestPrivateVariable(std::wstring(at, equals))) continue;
    out->emplace_back(at);
  }
  FreeEnvironmentStringsW(current);
  return !out->empty();
}

// Replaces this process's environment (but for the per-drive "=C:" entries).
static inline bool GesherReplaceEnvironment(const std::vector<std::wstring>& environment) {
  std::vector<std::wstring> names;
  wchar_t* current = GetEnvironmentStringsW();
  if (current == nullptr) return false;
  for (const wchar_t* at = current; *at != L'\0'; at += wcslen(at) + 1) {
    const wchar_t* equals = wcschr(at + 1, L'=');
    if (at[0] != L'=' && equals != nullptr) names.emplace_back(at, equals);
  }
  FreeEnvironmentStringsW(current);
  for (const std::wstring& name : names) {
    if (!SetEnvironmentVariableW(name.c_str(), nullptr)) return false;
  }
  for (const std::wstring& entry : environment) {
    const size_t equals = entry.find(L'=', 1);
    if (entry.empty() || entry[0] == L'=' || equals == std::wstring::npos) continue;
    if (!SetEnvironmentVariableW(entry.substr(0, equals).c_str(), entry.c_str() + equals + 1)) {
      return false;
    }
  }
  return true;
}

static inline std::wstring GesherProfilePath(const std::wstring& path) {
  if (path.empty()) return path;
  const DWORD required = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
  if (required == 0) return std::wstring();
  std::vector<wchar_t> full(required);
  const DWORD count = GetFullPathNameW(path.c_str(), required, full.data(), nullptr);
  if (count == 0 || count >= required) return std::wstring();
  std::wstring result(full.data(), count);
  while (result.size() > 3 && (result.back() == L'\\' || result.back() == L'/')) result.pop_back();
  return result;
}

// The profile gesher-app selects (gesher_app.cc SetupProfileEnv) for an
// installation in `here` with `environment`: GESHER_PROFILE, else the portable
// root's Data, else %LOCALAPPDATA%\Gesher.
static inline std::wstring GesherSelectedProfile(const std::vector<std::wstring>& environment,
                                                 const std::wstring& here) {
  const std::wstring selected = GesherEnvironmentValue(environment, L"GESHER_PROFILE");
  if (!selected.empty()) return GesherProfilePath(selected);
  const std::wstring install = GesherProfilePath(here);
  if (install.empty()) return std::wstring();
  auto marked = [](const std::wstring& dir) {
    const DWORD attributes = GetFileAttributesW((dir + L"\\portable.marker").c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
  };
  if (marked(install)) return install + L"\\Data";
  const size_t slash = install.find_last_of(L"\\/");
  if (slash != std::wstring::npos && slash > 0 &&
      CompareStringOrdinal(install.c_str() + slash + 1, -1, L"app", -1, TRUE) == CSTR_EQUAL) {
    std::wstring parent = install.substr(0, slash);
    if (parent.size() == 2 && parent[1] == L':') parent += L'\\';
    if (marked(parent)) return GesherProfilePath(parent + L"\\Data");
  }
  std::wstring local = GesherEnvironmentValue(environment, L"LOCALAPPDATA");
  if (local.empty()) {
    const std::wstring user = GesherEnvironmentValue(environment, L"USERPROFILE");
    if (user.empty()) return std::wstring();
    local = user + L"\\AppData\\Local";
  }
  return GesherProfilePath(local + L"\\Gesher");
}

static inline bool GesherSameProfile(const std::wstring& a, const std::wstring& b) {
  const std::wstring x = GesherProfilePath(a), y = GesherProfilePath(b);
  return !x.empty() && !y.empty() &&
         CompareStringOrdinal(x.c_str(), -1, y.c_str(), -1, TRUE) == CSTR_EQUAL;
}
