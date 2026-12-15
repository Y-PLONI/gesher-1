// Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0
// Run on Windows: the crash notice's restart checks (compat/shell/app_crash_restart.h)
// against real processes, the real environment block and real files. The dialog and
// the launch itself are covered by tools/test_app_crash_diagnostics.py --launcher.
#include "../../compat/shell/app_crash_restart.h"

#include <shellapi.h>

#include <cstdio>
#include <cstring>
#include <string>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "shell32.lib")
#endif

static int checks;
static int failures;

static void Check(bool ok, const char* label) {
  ++checks;
  if (!ok) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
  }
}

static bool Parse(std::vector<std::wstring> words, GesherAppCrashArgs* out) {
  std::vector<wchar_t*> argv;
  for (auto& word : words) argv.push_back(word.data());
  *out = GesherAppCrashArgs();
  return GesherParseAppCrashArgs(static_cast<int>(argv.size()), argv.data(), out);
}

static uint64_t Created(HANDLE process) {
  FILETIME times[4];
  return GetProcessTimes(process, &times[0], &times[1], &times[2], &times[3])
             ? GesherFileTime(times[0]) : 0;
}

static std::wstring Self() {
  wchar_t path[MAX_PATH * 4];
  const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH * 4);
  return std::wstring(path, n);
}

static bool Start(const std::wstring& command, PROCESS_INFORMATION* process) {
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  std::wstring line = command;
  return CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &startup, process) != FALSE;
}

static DWORD Finish(PROCESS_INFORMATION* process) {
  DWORD code = 99;
  WaitForSingleObject(process->hProcess, 30000);
  GetExitCodeProcess(process->hProcess, &code);
  CloseHandle(process->hThread);
  CloseHandle(process->hProcess);
  return code;
}

// The helper's side, in a process started after the "crashed" one (as the notice
// is): hold PID CREATED and report what it found, and whether it waited.
static int Hold(const wchar_t* pid_text, const wchar_t* created_text, const wchar_t* expect) {
  uint64_t pid = 0, created = 0;
  if (!GesherPositiveDecimal(pid_text, 0xffffffffULL, &pid) ||
      !GesherPositiveDecimal(created_text, 0x7fffffffffffffffULL, &created)) return 10;
  HANDLE held = nullptr;
  const GesherCrashedProcess found = GesherHoldCrashedProcess(static_cast<DWORD>(pid), created, &held);
  if (wcscmp(expect, L"held") == 0) {
    if (found != GesherCrashedProcess::kHeld || held == nullptr) return 11;
    // Still running: a restart must not start yet.
    if (WaitForSingleObject(held, 0) != WAIT_TIMEOUT) return 12;
    // It ends: the held handle (the exact process) is signalled.
    const DWORD waited = WaitForSingleObject(held, 20000);
    CloseHandle(held);
    return waited == WAIT_OBJECT_0 ? 0 : 13;
  }
  if (wcscmp(expect, L"ended") == 0) return found == GesherCrashedProcess::kEnded && !held ? 0 : 14;
  return 15;
}

int wmain(int argc, wchar_t** argv) {
  if (argc == 5 && wcscmp(argv[1], L"--hold") == 0) return Hold(argv[2], argv[3], argv[4]);

  // Package names: the Android grammar with a separator, nothing to quote.
  for (const wchar_t* good : {L"com.example.app", L"a.b", L"A_1.b2.C_", L"org.x9.y_z"}) {
    Check(GesherAndroidPackageName(good), "valid package");
  }
  for (const wchar_t* bad : {L"", L"com", L".a.b", L"a..b", L"a.b.", L"1a.b", L"a.1b", L"a b.c",
                             L"a.b\"", L"a.b c", L"a-b.c", L"fixture.pkg{1}", L"a.b\\c", L"_a.b",
                             L"\u05d0.b"}) {
    Check(!GesherAndroidPackageName(bad), "invalid package");
  }
  std::wstring longest = L"a." + std::wstring(253, L'b');
  Check(GesherAndroidPackageName(longest.c_str()), "255 characters");
  longest += L"b";
  Check(!GesherAndroidPackageName(longest.c_str()), "256 characters");

  uint64_t value = 0;
  Check(GesherPositiveDecimal(L"1", 10, &value) && value == 1, "decimal 1");
  Check(GesherPositiveDecimal(L"4294967295", 0xffffffffULL, &value) && value == 0xffffffffULL,
        "largest pid");
  Check(!GesherPositiveDecimal(L"4294967296", 0xffffffffULL, &value), "pid overflow");
  Check(GesherPositiveDecimal(L"9223372036854775807", 0x7fffffffffffffffULL, &value),
        "largest FILETIME");
  Check(!GesherPositiveDecimal(L"9223372036854775808", 0x7fffffffffffffffULL, &value),
        "FILETIME overflow");
  Check(!GesherPositiveDecimal(L"18446744073709551616", ~0ULL, &value), "uint64 overflow");
  for (const wchar_t* bad : {L"", L"0", L"01", L"+1", L"-1", L"1a", L" 1", L"1 ", L"0x10",
                             L"123456789012345678901"}) {
    Check(!GesherPositiveDecimal(bad, ~0ULL, &value), "invalid decimal");
  }

  // The ordinary notices keep their grammar and loose display-only package text.
  GesherAppCrashArgs parsed;
  Check(Parse({L"gesher-launch", L"--app-crash", L"fixture pkg{1}", L"generic", L"C:\\log", L"e1"},
              &parsed) && !parsed.webview && strcmp(parsed.key, "app_crash_generic") == 0,
        "generic notice");
  for (const wchar_t* kind : {L"bluetooth", L"security", L"compatibility"}) {
    Check(Parse({L"x", L"--app-crash", L"p", kind, L"log", L"event"}, &parsed) && !parsed.webview,
          "ordinary kinds");
  }
  Check(!Parse({L"x", L"--app-crash", L"p", L"generic", L"log", L"event", L"1", L"2"}, &parsed),
        "an ordinary notice takes no process");
  Check(!Parse({L"x", L"--app-crash", L"p", L"generic", L"log"}, &parsed), "missing event");
  Check(!Parse({L"x", L"--app-crash", L"p", L"unknown", L"log", L"event"}, &parsed), "unknown kind");
  Check(!Parse({L"x", L"--app-crash", L"", L"generic", L"log", L"event"}, &parsed), "empty package");
  Check(Parse({L"x", L"--app-crash", L"com.example.app", L"webview", L"C:\\l og", L"e1", L"4242",
               L"133800000000000000"}, &parsed) && parsed.webview &&
            strcmp(parsed.key, "app_crash_webview") == 0 && parsed.pid == 4242 &&
            parsed.created == 133800000000000000ULL &&
            wcscmp(parsed.package, L"com.example.app") == 0,
        "webview notice");
  Check(!Parse({L"x", L"--app-crash", L"com.example.app", L"webview", L"log", L"event"}, &parsed),
        "webview needs its process");
  Check(!Parse({L"x", L"--app-crash", L"fixture.pkg{1}", L"webview", L"log", L"event", L"1", L"2"},
               &parsed), "webview package grammar");
  Check(!Parse({L"x", L"--app-crash", L"a.b", L"webview", L"log", L"event", L"0", L"2"}, &parsed),
        "pid 0");
  Check(!Parse({L"x", L"--app-crash", L"a.b", L"webview", L"log", L"event", L"1", L"0"}, &parsed),
        "creation time 0");
  Check(!Parse({L"x", L"--app-crash", L"a.b", L"webview", L"log", L"event", L"1", L"2", L"3"},
               &parsed), "extra argument");
  Check(!Parse({L"x", L"--app-crash", L"a.b", L"webview", L"log", L"event", L"1",
                L"launch other.app"}, &parsed), "no command text");

  // The protected device's notice: exactly PACKAGE webview-restart, nothing else.
  Check(Parse({L"x", L"--app-crash", L"com.example.app", L"webview-restart"}, &parsed) &&
            parsed.webview && parsed.device && parsed.pid == 0 && parsed.created == 0 &&
            strcmp(parsed.key, "app_crash_webview_device") == 0 &&
            wcscmp(parsed.package, L"com.example.app") == 0 && wcscmp(parsed.report, L"") == 0,
        "device notice");
  for (const std::vector<std::wstring>& bad : std::vector<std::vector<std::wstring>>{
           {L"x", L"--app-crash", L"fixture.pkg{1}", L"webview-restart"},
           {L"x", L"--app-crash", L"a.b c.d", L"webview-restart"},
           {L"x", L"--app-crash", L"", L"webview-restart"},
           {L"x", L"--app-crash", L"a.b", L"webview-restart", L"1"},
           {L"x", L"--app-crash", L"a.b", L"webview-restart", L"C:\\log", L"e1"},
           {L"x", L"--app-crash", L"a.b", L"webview-restart", L"C:\\log", L"e1", L"1", L"2"},
           {L"x", L"--app-crash", L"a.b", L"WEBVIEW-RESTART"},
           {L"x", L"--app-crash", L"a.b", L"generic"}}) {
    Check(!Parse(bad, &parsed), "device notice grammar");
  }
  {
    // What the authority starts (GesherWebViewRestartArguments), split as Windows
    // splits a command line, is what the helper accepts.
    const std::wstring line = L"gesher-launch.exe " + GesherWebViewRestartArguments(L"com.example.app");
    int count = 0;
    LPWSTR* words = CommandLineToArgvW(line.c_str(), &count);
    Check(words != nullptr && GesherParseAppCrashArgs(count, words, &parsed) && parsed.device &&
              wcscmp(parsed.package, L"com.example.app") == 0,
          "the authority's arguments are the grammar the helper parses");
    if (words != nullptr) LocalFree(words);
  }

  // This process, identified exactly: held and running.
  const uint64_t own = Created(GetCurrentProcess());
  HANDLE held = nullptr;
  Check(GesherHoldCrashedProcess(GetCurrentProcessId(), own, &held) == GesherCrashedProcess::kHeld &&
            held != nullptr && WaitForSingleObject(held, 0) == WAIT_TIMEOUT, "exact process held");
  if (held) CloseHandle(held);
  // The same id with another creation time is not it (reuse): never waited on.
  Check(GesherHoldCrashedProcess(GetCurrentProcessId(), own - 1, &held) == GesherCrashedProcess::kEnded &&
            held == nullptr, "a reused id is not the crashed process");
  // A creation time after the helper's own cannot be its parent's.
  Check(GesherHoldCrashedProcess(GetCurrentProcessId(), own + 10000000, &held) ==
            GesherCrashedProcess::kUnknown && held == nullptr, "future creation time");

  // A real "crashed" process, older than the helper: held while it runs, then ended.
  PROCESS_INFORMATION crashed = {};
  Check(Start(L"cmd.exe /d /c ping -n 4 127.0.0.1 >nul", &crashed), "start the crashed stand-in");
  const uint64_t crashed_created = Created(crashed.hProcess);
  const std::wstring pid = std::to_wstring(crashed.dwProcessId);
  PROCESS_INFORMATION helper = {};
  Check(Start(L"\"" + Self() + L"\" --hold " + pid + L" " + std::to_wstring(crashed_created) + L" held",
              &helper), "start the helper");
  Check(Finish(&helper) == 0, "the helper waited for the exact process to end");
  Check(Finish(&crashed) == 0, "the crashed stand-in ended");
  // Its id is released once no handle is left: the helper finds it ended.
  Check(Start(L"\"" + Self() + L"\" --hold " + pid + L" " + std::to_wstring(crashed_created) + L" ended",
              &helper), "start a later helper");
  Check(Finish(&helper) == 0, "a released process is ended");

  // The desktop environment is the user's own, not this process's.
  SetEnvironmentVariableW(L"GESHER_BINDER", L"leaked-app-binder");
  SetEnvironmentVariableW(L"GESHER_PROFILE", L"C:\\leaked-app-profile");
  std::vector<std::wstring> desktop;
  Check(GesherDesktopEnvironment(&desktop), "desktop environment");
  Check(GesherEnvironmentValue(desktop, L"GESHER_BINDER").empty(), "no app binder inherited");
  Check(GesherEnvironmentValue(desktop, L"GESHER_PROFILE") != L"C:\\leaked-app-profile",
        "no app profile inherited");
  Check(!GesherEnvironmentValue(desktop, L"SystemRoot").empty() &&
            !GesherEnvironmentValue(desktop, L"systemroot").empty(), "the user's variables");

  // The profile gesher-app would select.
  Check(GesherSelectedProfile({L"GESHER_PROFILE=C:\\Profiles\\Mine\\", L"LOCALAPPDATA=C:\\L"},
                              L"C:\\Gesher") == L"C:\\Profiles\\Mine", "explicit profile");
  wchar_t temp[MAX_PATH + 1];
  GetTempPathW(MAX_PATH + 1, temp);
  const std::wstring root = GesherProfilePath(std::wstring(temp) + L"gesher-restart-" +
                                              std::to_wstring(GetCurrentProcessId()));
  CreateDirectoryW(root.c_str(), nullptr);
  CreateDirectoryW((root + L"\\App").c_str(), nullptr);
  Check(GesherSelectedProfile({L"LOCALAPPDATA=C:\\Local"}, root) == L"C:\\Local\\Gesher",
        "installed profile");
  Check(GesherSelectedProfile({L"USERPROFILE=C:\\Users\\u"}, root) ==
            L"C:\\Users\\u\\AppData\\Local\\Gesher", "profile without LOCALAPPDATA");
  Check(GesherSelectedProfile({}, root).empty(), "no profile without the user's folders");
  HANDLE marker = CreateFileW((root + L"\\portable.marker").c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);
  Check(GesherSelectedProfile({L"LOCALAPPDATA=C:\\Local"}, root) == root + L"\\Data",
        "portable profile");
  Check(GesherSelectedProfile({L"LOCALAPPDATA=C:\\Local"}, root + L"\\App") == root + L"\\Data",
        "portable App folder");
  DeleteFileW((root + L"\\portable.marker").c_str());
  RemoveDirectoryW((root + L"\\App").c_str());
  RemoveDirectoryW(root.c_str());
  Check(GesherSameProfile(L"C:\\Users\\U\\AppData\\Local\\Gesher\\",
                          L"c:\\users\\u\\appdata\\local\\gesher"), "same profile");
  Check(!GesherSameProfile(L"C:\\A", L"C:\\B") && !GesherSameProfile(L"", L"C:\\A") &&
            !GesherSameProfile(L"C:\\A", L""), "different or unknown profile");

  std::printf("interactive desktop user: %s\n", GesherInteractiveDesktopUser() ? "yes" : "no");

  // The authority's environment, as the device notice keeps it: the authority's
  // profile and the user's own variables stay; what Gesher gives guest processes
  // (ANDROID_*, GESHER_* but GESHER_PROFILE) never reaches a restart.
  SetEnvironmentVariableW(L"GESHER_PROFILE", L"D:\\Custom Gesher Profile");
  SetEnvironmentVariableW(L"Gesher_App_Package", L"leaked.package");
  SetEnvironmentVariableW(L"ANDROID_DATA", L"C:\\leaked-data");
  SetEnvironmentVariableW(L"GESHER_LOG_FILE", L"C:\\leaked.logcat");
  SetEnvironmentVariableW(L"USER_OWN_SETTING", L"kept");
  std::vector<std::wstring> authority;
  Check(GesherAuthorityEnvironment(&authority), "authority environment");
  Check(GesherEnvironmentValue(authority, L"GESHER_PROFILE") == L"D:\\Custom Gesher Profile",
        "the authority's custom profile is kept");
  Check(GesherEnvironmentValue(authority, L"USER_OWN_SETTING") == L"kept" &&
            !GesherEnvironmentValue(authority, L"SystemRoot").empty(), "the user's variables are kept");
  Check(GesherEnvironmentValue(authority, L"GESHER_APP_PACKAGE").empty() &&
            GesherEnvironmentValue(authority, L"ANDROID_DATA").empty() &&
            GesherEnvironmentValue(authority, L"GESHER_LOG_FILE").empty() &&
            GesherEnvironmentValue(authority, L"GESHER_BINDER").empty(),
        "guest variables are dropped, in any letter case");
  for (const std::wstring& entry : authority) Check(!entry.empty() && entry[0] != L'=', "no drive entries");
  Check(GesherGuestPrivateVariable(L"android_root") && GesherGuestPrivateVariable(L"GESHER_X") &&
            !GesherGuestPrivateVariable(L"GESHER_") && !GesherGuestPrivateVariable(L"gesher_profile") &&
            GesherGuestPrivateVariable(L"GESHER_PROFILEX") && !GesherGuestPrivateVariable(L"PATH"),
        "guest variable names");

  // Last: replacing this process's environment drops what it inherited.
  Check(GesherReplaceEnvironment({L"GESHER_RESTART_TEST=1", L"SystemRoot=C:\\Windows"}),
        "replace environment");
  wchar_t buffer[64];
  Check(GetEnvironmentVariableW(L"GESHER_BINDER", buffer, 64) == 0 &&
            GetLastError() == ERROR_ENVVAR_NOT_FOUND, "inherited variable removed");
  Check(GetEnvironmentVariableW(L"GESHER_RESTART_TEST", buffer, 64) == 1 && buffer[0] == L'1',
        "desktop variable set");

  if (failures != 0) {
    std::fprintf(stderr, "%d of %d crash restart checks failed\n", failures, checks);
    return 1;
  }
  std::printf("PASS: %d crash restart checks\n", checks);
  return 0;
}
