// Copyright (C) 2026 The Gesher Authors
// All rights reserved.
// The protected authority's production policy for an installed app's WebView
// failure notice (compat/usb_storage/protected_app_failure.h) and the notice's
// fixed grammar (compat/shell/app_crash_grammar.h), as the session applies them.
// Portable: no transport, process or Windows session; the session's use of these
// decisions (Dispatch, Serve, Reap, StopInstallation) is not run here.
#include "../../compat/usb_storage/protected_app_failure.h"

#include <cstdio>
#include <initializer_list>

namespace failure = gesher::usb_storage::app_failure;
namespace wire = gesher::usb_storage::runtime_wire;

namespace {
int checks = 0, failures = 0;
void Check(bool condition, const char* description) {
  ++checks;
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", description);
  }
}

failure::Caller App() {
  failure::Caller caller;
  caller.initialized = true;
  caller.root_process = true;
  caller.uid = 10057;
  caller.persistent_device = true;
  caller.notice_available = true;
  return caller;
}

wire::Request Report() {
  wire::Request request{};
  request.operation = wire::Operation::kReportWebViewFailure;
  return request;
}
}  // namespace

int main() {
  using failure::Admission;
  Check(failure::Admit(App(), Report(), 0) == Admission::kMark, "an admitted app's own root process marks its record");
  Check(static_cast<uint32_t>(wire::Operation::kReportWebViewFailure) ==
            static_cast<uint32_t>(wire::Operation::kRefreshDesktopResources) + 1,
        "the operation is appended; earlier opcodes keep their values");

  // Nothing in the request is a parameter.
  {
    auto request = Report();
    Check(failure::Admit(App(), request, 4) == Admission::kInvalid, "a payload is refused");
    request.payload_bytes = 4;
    Check(failure::Admit(App(), request, 0) == Admission::kInvalid, "a declared payload is refused");
  }
  for (int field = 0; field < 11; ++field) {
    auto request = Report();
    switch (field) {
      case 0: request.pid = 4242; break;
      case 1: request.uid = 10057; break;
      case 2: request.target_sdk = 34; break;
      case 3: request.flags = 1; break;
      case 4: request.start_time = 133800000000000000ULL; break;
      case 5: request.start_sequence = 7; break;
      case 6: request.lifetime_milliseconds = 1000; break;
      case 7: request.reserved = 1; break;
      case 8: request.standard_handles[0] = 4; break;
      case 9: request.standard_handles[1] = 8; break;
      default: request.standard_handles[2] = 12; break;
    }
    Check(failure::Admit(App(), request, 0) == Admission::kInvalid,
          "a pid, uid, sdk, flag, creation time, sequence, lifetime, reserved or handle is refused");
  }
  {
    auto request = Report();
    request.operation = wire::Operation::kOpenControlPanel;
    Check(failure::Admit(App(), request, 0) == Admission::kInvalid, "only this operation");
  }

  // Only an admitted application's own root process.
  for (int role = 0; role < 9; ++role) {
    auto caller = App();
    switch (role) {
      case 0: caller.initialized = false; break;
      case 1: caller.system_server = true; caller.uid = 1000; break;
      case 2: caller.system_server = true; break;
      case 3: caller.operator_process = true; break;
      case 4: caller.fork_child = true; break;
      case 5: caller.root_process = false; break;  // a command or other child it spawned
      case 6: caller.uid = 9999; break;
      case 7: caller.uid = 20000; break;
      default: caller.installation_revoked = true; break;
    }
    Check(failure::Admit(caller, Report(), 0) == Admission::kDenied,
          "uninitialized, system_server, operator, fork, child, non-app uid or revoked callers are refused");
  }
  {
    auto caller = App();
    caller.uid = 10000;
    Check(failure::Admit(caller, Report(), 0) == Admission::kMark, "first app uid");
    caller.uid = 19999;
    Check(failure::Admit(caller, Report(), 0) == Admission::kMark, "last app uid");
  }
  {
    auto caller = App();
    caller.persistent_device = false;
    Check(failure::Admit(caller, Report(), 0) == Admission::kNotSupported,
          "a one-app session that ends with the app cannot outlive it: the app's own notice");
    caller = App();
    caller.notice_available = false;
    Check(failure::Admit(caller, Report(), 0) == Admission::kNotSupported,
          "no installed launcher or package outside the grammar: the app's own notice");
    caller = App();
    caller.already_reported = true;
    Check(failure::Admit(caller, Report(), 0) == Admission::kAlreadyMarked, "once per process");
    caller.system_server = true;
    Check(failure::Admit(caller, Report(), 0) == Admission::kDenied, "role is checked before the mark");
  }

  // After the exact process ended: only the ordinary uncaught-failure exit.
  const auto ended = [] {
    failure::Ended value;
    value.reported = true;
    value.root_process = true;
    value.exit_code = 1;
    value.persistent_device = true;
    return value;
  };
  Check(failure::Offer(ended()), "a marked root process that exited with 1 is offered");
  for (const uint32_t code : {0u, 2u, 3u, 137u, 995u /* ERROR_OPERATION_ABORTED */, 109u /* broken pipe */,
                               1223u, 0xc0000005u, 0xffffffffu}) {
    auto value = ended();
    value.exit_code = code;
    Check(!failure::Offer(value), "a kill, stop, isolation change, transport status or native fault is not offered");
  }
  for (int reason = 0; reason < 5; ++reason) {
    auto value = ended();
    switch (reason) {
      case 0: value.reported = false; break;  // any other crash
      case 1: value.root_process = false; break;
      case 2: value.persistent_device = false; break;
      case 3: value.stopping = true; break;
      default: value.installation_revoked = true; break;  // stopped, updated or uninstalled
    }
    Check(!failure::Offer(value), "unmarked, child, one-app, stopping or revoked is not offered");
  }

  // Bounded: one notice per package, a fixed total.
  Check(failure::MayStart(0, false) == failure::Start::kStart, "first notice");
  Check(failure::MayStart(3, true) == failure::Start::kAlreadyShown, "one per package");
  Check(failure::MayStart(failure::kMaximumNotices - 1, false) == failure::Start::kStart, "below the bound");
  Check(failure::MayStart(failure::kMaximumNotices, false) == failure::Start::kQuota, "bounded in all");

  // The fixed helper command, built from the authority's own record.
  Check(GesherWebViewRestartArguments(L"com.example.app") == L"--app-crash com.example.app webview-restart",
        "exact arguments");
  for (const wchar_t* good : {L"a.b", L"A_1.b2.C_", L"org.x9.y_z"}) {
    Check(GesherAndroidPackageName(good) && !GesherWebViewRestartArguments(good).empty(), "valid package");
  }
  for (const wchar_t* bad : {L"", L"com", L".a.b", L"a..b", L"a.b.", L"1a.b", L"a.1b", L"a b.c",
                             L"a.b\"", L"a.b c", L"a-b.c", L"a.b\\c", L"_a.b", L"א.b",
                             L"a.b launch c.d", L"a.b\t--x"}) {
    Check(!GesherAndroidPackageName(bad) && GesherWebViewRestartArguments(bad).empty(),
          "a package outside the grammar gives no command");
  }
  const std::wstring nul(L"a.b\0c.d", 7);
  Check(!GesherAndroidPackageName(nul), "an embedded NUL is refused");
  std::wstring longest = L"a." + std::wstring(253, L'b');
  Check(GesherAndroidPackageName(longest), "255 characters");
  longest += L"b";
  Check(!GesherAndroidPackageName(longest), "256 characters");

  // The notice's image is the installation directory joined with one separator.
  const std::wstring program = L"C:\\Users\\u\\AppData\\Local\\Programs\\Gesher";
  Check(failure::InstallationDirectory(program + L"\\") == program,
        "Inno Setup's InstallLocation loses its trailing separator");
  Check(failure::InstallationDirectory(program) == program, "a directory without one is unchanged");
  Check(failure::InstallationDirectory(program + L"\\/\\") + L"\\gesher-launch.exe" ==
            program + L"\\gesher-launch.exe",
        "every trailing separator is dropped");
  Check(failure::InstallationDirectory(L"C:\\") == L"C:\\", "a drive root stays a root");
  Check(failure::InstallationDirectory(L"").empty(), "nothing stays nothing");

  if (failures) {
    std::fprintf(stderr, "%d of %d protected app failure checks failed\n", failures, checks);
    return 1;
  }
  std::printf("PASS: %d protected app failure notice policy checks\n", checks);
  return 0;
}
