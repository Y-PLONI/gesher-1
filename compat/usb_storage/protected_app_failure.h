// Copyright (C) 2026 The Gesher Authors
// All rights reserved.
#pragma once

// The protected authority's policy for an installed app's WebView failure
// notice (docs/app-crash-notices.md). An admitted application process whose
// WebView2 browser or renderer process exited unhandled marks its own process
// record once (wire::Operation::kReportWebViewFailure: no payload, every other
// field zero). The authority alone decides, after that exact process object has
// ended with the ordinary uncaught-failure exit code, whether to start the
// desktop notice, and builds its fixed command from its own record. The guest
// supplies no command, path, package, process id, creation time or handle.
// Portable: the session applies these decisions; host tests run them as is.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "../shell/app_crash_grammar.h"
#include "protected_runtime_wire.h"

namespace gesher::usb_storage::app_failure {

// What the authority itself knows about the calling process (its Entry), never
// what the request claims.
struct Caller {
  bool initialized = false;      // completed its authenticated kInitialize
  bool system_server = false;
  bool operator_process = false;
  bool fork_child = false;
  bool root_process = false;     // registration == root_app: a process the server spawned for the app
  uint32_t uid = 0;
  bool persistent_device = false;  // the installed device, whose session outlives the app
  // The record's package is in the notice's grammar and the desktop user's
  // installed gesher-launch.exe exists: otherwise the app shows its own notice.
  bool notice_available = false;
  bool installation_revoked = false;
  bool already_reported = false;
};

enum class Admission {
  kMark,           // record the failure on the caller's own entry
  kDenied,         // not an admitted application's own root process
  kInvalid,        // a payload, handle or nonzero field: nothing is a parameter
  kNotSupported,   // no persistent session to outlive the app, or no notice to start
  kAlreadyMarked,  // once per process
};

inline Admission Admit(const Caller& caller, const runtime_wire::Request& request, size_t payload_bytes) {
  if (request.operation != runtime_wire::Operation::kReportWebViewFailure) return Admission::kInvalid;
  if (payload_bytes || request.payload_bytes || request.pid || request.uid || request.target_sdk ||
      request.flags || request.start_time || request.start_sequence || request.lifetime_milliseconds ||
      request.reserved || request.standard_handles[0] || request.standard_handles[1] ||
      request.standard_handles[2]) return Admission::kInvalid;
  if (!caller.initialized || caller.system_server || caller.operator_process || caller.fork_child ||
      !caller.root_process || caller.uid < 10000 || caller.uid > 19999 || caller.installation_revoked)
    return Admission::kDenied;
  if (!caller.persistent_device || !caller.notice_available) return Admission::kNotSupported;
  if (caller.already_reported) return Admission::kAlreadyMarked;
  return Admission::kMark;
}

// GesherAppProcess.main and Main.main exit with 1 after an uncaught failure
// (AppCrash). Authority terminations use other codes (137, ERROR_OPERATION_ABORTED,
// a transport error), so a stopped, uninstalled or isolated app is never offered.
inline constexpr uint32_t kUncaughtFailureExitCode = 1;

// A marked process's runtime may close its authority pipe while it is exiting.
// The authority waits this long for the exact process to end on its own before
// terminating it with the transport status (which would then offer nothing).
inline constexpr uint32_t kExitGraceMilliseconds = 5000;

struct Ended {
  bool reported = false;        // its own record was marked through Admit
  bool root_process = false;
  uint32_t exit_code = 0;       // of the exact retained process object, which has ended
  bool persistent_device = false;
  bool stopping = false;        // the session or the service is stopping
  bool installation_revoked = false;  // being stopped, updated or uninstalled
};

inline bool Offer(const Ended& ended) {
  return ended.reported && ended.root_process && ended.exit_code == kUncaughtFailureExitCode &&
      ended.persistent_device && !ended.stopping && !ended.installation_revoked;
}

// Notices running at once: one per package, at most this many in all.
inline constexpr size_t kMaximumNotices = 8;

enum class Start { kStart, kAlreadyShown, kQuota };
inline Start MayStart(size_t running, bool running_for_package) {
  if (running_for_package) return Start::kAlreadyShown;
  if (running >= kMaximumNotices) return Start::kQuota;
  return Start::kStart;
}

// The desktop user's installation directory as the session joins file names to
// it (DIRECTORY\gesher-launch.exe): Inno Setup records InstallLocation with a
// trailing separator, so trailing separators are dropped and the notice's
// command line names its image with exactly one. A drive root (C:\) stays.
inline std::wstring InstallationDirectory(std::wstring path) {
  while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
  return path;
}

}  // namespace gesher::usb_storage::app_failure
