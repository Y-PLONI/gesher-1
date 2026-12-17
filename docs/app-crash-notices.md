# Desktop app crash notices

An uncaught Java failure reaching `GesherAppProcess.main` or the standalone
`Main.main` is still logged and exits with status 1. If the process has a shown
application window, `AppCrash` writes a UTF-8 text crash report and starts
`gesher-launch --app-crash PACKAGE KIND REPORT EVENT` (for a WebView process
failure, also `PID CREATED`, below) as an independent host dialog. For a WebView
process failure of an installed (protected) app, the device's authority starts
the notice instead, after the process has ended (below).
The dying Android process does not wait for dismissal. This also works after
Explorer's original detached launcher has exited. Hidden/headless runs and
background-only processes do not open dialogs; `GESHER_CRASH_DIALOGS=0` explicitly
suppresses them. Failure to write or start a notice leaves the original failure
and exit path intact.

The helper uses Gesher's host language (English/Hebrew, including RTL flags),
identifies the package, and displays the path of its text report and event ID.
The package report appends complete event records under a nonblocking file lock;
retries and sibling processes cannot truncate an older notice's evidence. Each
stack trace is capped at 128 KiB of characters with a truncation marker, and
credential values in it are redacted ([logging.md](logging.md)). There
is one append-only report file per package, following the existing package-log
lifetime; old records are retained until the user clears the logs. It accepts
only known diagnosis kinds. The ordinary notices never start PowerShell or
relaunch the app; only the WebView notice below may start the app again, and
only after the user explicitly chooses to.
Application/path arguments are quoted as Windows arguments and substituted once
into localized templates, so braces and Unicode paths stay literal.

## WebView process failure: restart only with consent

When WebView2's browser or renderer process exits and the app's
`WebViewClient.onRenderProcessGone` does not handle it, Android ends the app's
process. Gesher does the same: the WebView raises Gesher's own
`WebViewProcessFailure`, the process ends through the ordinary uncaught-failure
path above (exit 1, the crash report), and `CrashDiagnosis` recognizes that type
(never a message text) as kind `webview`. On the main thread's Looper it is
thrown there; a WebView on another Looper (a `HandlerThread`) throws it on the
main thread instead, ahead of its queued messages, because a throw there would
end only that thread (Gesher's default uncaught-exception handler logs, unlike
Android's, and stays so for unrelated failures). Gesher never reloads the page,
recreates the WebView, replays a request or keeps the broken process. An app that
handles the failure keeps running; other failure kinds are only logged
(docs/webview.md).

Maintainer decision (PR #859, CONTRIBUTING.md): the notice for this failure may
offer to start the whole app again, with **Restart app** and **Close** (the
default). Its text warns that the app starts from the beginning and anything not
saved before it closed is lost and not restored. Close, Esc and the window's X
start nothing. The offer is made only when every check below passes; otherwise
the notice has only OK, as the ordinary ones. A restart is `gesher-launch launch
PACKAGE`, the path a Start menu shortcut takes: the native `gesher-app.exe`
(PowerShell only where there is none), detached, with the splash, the launch
failure dialog and no output handles inherited from the app. Nothing is started
before the user chooses Restart app.

### Installed apps (the protected device)

An app of the installed device runs in an AppContainer under the device's
separate service identity, or, when the operator approved it, unisolated under
the desktop user's account started by the device's authority
(`AuthorityLaunch::CreateDesktop`, docs/sandbox.md). Either way a notice the app
started itself could not start the app again as the desktop user, and its report
is in the device's private logs: the failure and its stack trace, which the process
writes to standard error, in the app's device log (the authority's handle). The app
writes no separate `PACKAGE.crash.log` there, since the logs directory is the
authority's and an app identity cannot create files in it. So its process only
reports the failure to the device's authority (`kReportWebViewFailure`,
`compat/usb_storage/protected_app_failure.h`) and starts no notice of its own:

- The request has no payload and every other field is zero. The authority
  accepts it only from an initialized application's own root process (the
  process the system server spawned for the app: not system_server, an operator,
  a fork or a command it started; an app uid), of an installation that is not
  being revoked, once, on the persistent device, and only when the record's
  package is in the notice's grammar and the desktop user's installed
  `gesher-launch.exe` exists. It then only marks its own record of that process.
  Refused (no protected device, a one-app session, no launcher), the app shows
  its own notice as below.
- After that exact retained process object has ended with exit code 1 (the
  ordinary uncaught-failure exit; a kill, force stop, uninstall, update,
  isolation change or transport error ends it with another code), and the
  device is not stopping, the authority starts the desktop user's installed
  `gesher-launch.exe --app-crash PACKAGE webview-restart` with the package from
  its own record: a fixed grammar with no report path, event, process id or
  other text of the app's. If the app's runtime closes its connection while
  exiting, the authority first waits up to 5 seconds for the process to end on
  its own, so that its own exit code decides.
- The notice is started as the Control Center is
  (`Session::OpenControlPanel`): the desktop user's ordinary medium-integrity
  token from their WTS logon, the install location from their uninstall record
  (else `%LOCALAPPDATA%\Programs\Gesher`), the desktop user's own environment
  (`CreateEnvironmentBlock`) with the device's profile as `GESHER_PROFILE`, no
  inherited handles, in the session's system job: it outlives the app and ends
  with the device. One notice per package, at most 8 at once. Stopping, updating
  or uninstalling the app closes its notice and drops a pending report.
- The notice checks that it runs as the interactive desktop user (below) and
  that `gesher-app` is beside it. It keeps the fresh desktop environment the
  authority supplied, including the user's language and launch settings and
  the device's profile, including a custom one. No guest environment is inherited.
  Its text has no report path; it points to exporting the Gesher logs from the
  Control Center. Restart then launches the package as above, so the device's
  own admission, isolation mode and profile apply, as for a Start menu shortcut.

A desktop user (or a program running as them) can start this form directly; it
then offers nothing they could not do with `gesher-launch launch PACKAGE`. An
AppContainer process fails the desktop-user check and is offered no restart.

### Without the protected device

The app starts `gesher-launch --app-crash PACKAGE webview REPORT EVENT PID
CREATED` itself: an Android package name (two or more `[A-Za-z][A-Za-z0-9_]*`
segments), the dying process's id and its Windows creation time
(`Zygote.startTime`, a FILETIME), both positive decimals. Without a creation time
the notice is the generic one. The offer needs:

- the helper runs as the interactive desktop user;
- `gesher-app.exe` or `gesher-app.ps1` is beside the launcher or in its `App`
  folder;
- the desktop user's own environment (`CreateEnvironmentBlock`, not inherited)
  selects the same profile as the app's `GESHER_PROFILE` (compared only, never
  used): an app run with a profile chosen only in the launching shell is offered
  no restart;
- the crashed process is identified: its id is free (it ended), or the process
  with that id has exactly that creation time (its handle is then held, so the
  id cannot be reused), or a process with another creation time has the id (a
  reuse: the app has ended, and that process is never waited on). A creation
  time after the helper's own is rejected.

After Restart, the helper waits up to 20 seconds for that exact process to end.
If it does not, nothing is started and a notice says so. Otherwise the helper's
environment becomes the desktop user's own and it launches the package.

The desktop-user check: not in an AppContainer, not a restricted token
(`IsTokenRestricted`; Windows' LUA filtering adds no restricting SIDs), and the
token's logon SID is the window station's `UOI_USER_SID`. A failing check offers
no restart (it fails closed).

The classic Win32 text controls receive LTR embeddings around the package,
absolute Windows report path and event ID. Only the catalog's isolate markers
are translated: this prevents visible missing-glyph boxes in both ordinary
and scrolling messages without changing the report path or shared catalogs.

## Component audit and diagnosis limits

| Failure/component | Notice | Evidence required |
|---|---|---|
| Bluetooth | No adapter; connect/enable one in Windows and retry | ART's null-receiver exception explicitly names `BluetoothAdapter`, plus a real Windows observation no older than 10 seconds with `ERROR_DEVICE_NOT_CONNECTED` (`0x8007048f`). A missing JNI backend, failed activation, stale cache or an available/off adapter cannot produce this diagnosis. The crash path reads the cache only; it never starts an activation or hardware probe. |
| Security/permissions (including Bluetooth, camera and location operations) | An operation failed a security/permission check; check permissions and the log | An uncaught `SecurityException` in the cause chain. The notice does not claim a particular permission is missing or grant it. |
| Class/method/native-library compatibility | A linkage error; include the log in a report | An uncaught `LinkageError` in the cause chain, excluding initialization/bootstrap errors themselves. Those remain generic unless an underlying cause independently establishes a diagnosis. This is a diagnostic hint, not a claim that Gesher is necessarily responsible. |
| WebView2 browser/renderer process exit the app did not handle | The app's web content process stopped; with the checks above, Restart app / Close | Gesher's `WebViewProcessFailure` in the cause chain, raised only by the WebView for `ProcessFailed` kinds 0 and 1 after `onRenderProcessGone` returned false. Other kinds (unresponsive, frame, utility, GPU) are only logged. For an installed app, the authority's record of that exact process and its exit code 1. |
| Camera, microphone, USB, sensors, location and other failures | Generic failure with text report | A null or exception alone cannot prove that a host device is missing. Camera access may instead fail because a device is busy or permission was denied; a missing USB service differs from a missing USB device; an absent sensor can be normal Android behavior. Do not invent device diagnoses from such failures. |

No Android capability, adapter result, callback, permission, application exception
handler or process exit status is changed by a notice; a consented restart is a
new launch of the app, as from the Start menu. In particular, the documented
[`BluetoothAdapter.getDefaultAdapter()`](https://developer.android.com/reference/android/bluetooth/BluetoothAdapter#getDefaultAdapter())
null result without Bluetooth is preserved. There are no package-name exceptions.
Native faults, app-owned exception handlers that terminate the process themselves,
and crashes before any app window is shown are not covered by this Java entry-point
notice. Existing launch-failure reporting remains in place.

## Validation

`python tools/test_app_crash_diagnostics.py` compiles the actual classifier and
reporter against explicit host boundary stand-ins. It covers real failure shapes,
wrapped causes, cycles, unrelated nulls, missing natives, a failed reporter,
background suppression and the explicit opt-out. The separate cache test compiles
the production `WindowsBluetooth` and exercises freshness and invalidation.
`--launcher PATH` additionally opens, inspects and closes all four actual Win32
dialog variants in both languages, including Unicode paths/literal braces,
long paths forcing the scrolling EDIT control, native direction markers and
rejected helper arguments. These checks inspect live control text and class;
they do not establish glyph placement on every Windows version or font.
The host test also covers `WebViewProcessFailure` (which kinds end the app),
its typed classification, the `webview` command with pid and creation time, its
generic fallback and suppression when hidden or opted out; the report to the
protected device (no notice of the app's own when the authority accepts it, the
app's own notice when it refuses or is missing, never for other kinds or hidden
or opted-out runs); and a WebView on another Looper: a real thread runs a loop as
the main Looper does, the failure is not thrown on the WebView's thread but
first on the main loop's, out of it into the real `AppCrash` (exit 1, kind
`webview`), and on the main thread itself it is thrown at once.

With `--launcher`, the WebView notices run from an isolated copy of the
launcher whose only neighbour is a `gesher-app.ps1` stand-in that records how
it was started. For the app's own notice a real process stands in for the
crashed app: Close and Esc start nothing (English and Hebrew), a mismatched or
unknown profile offers no restart, Restart starts nothing while the exact
process runs and then `launch PACKAGE` without the app's environment, a live
process with the id but another creation time is not waited on, and a process
that does not end in time is not restarted. The device's form is started as the
authority would start it: Close and Esc start nothing, extra arguments are
refused, the text has no report path, and Restart launches the package with the
given custom `GESHER_PROFILE` and the desktop user's language settings.
`tests/native/app_crash_restart_test.cc` (Windows CI) checks both grammars,
process identity with real processes, the desktop environment block, profile
selection, the device form's environment and environment replacement.
`tests/native/protected_app_failure_test.cc` (Windows CI and the Linux sanitizer
job) runs the authority's production admission, exit-code, stop/uninstall and
bound decisions and the command it builds. These component tests do not run
the authority or establish an installed restart.

The installer's `tests/windows/shell/WebViewProtectedRestartChecks.ps1` gate
runs the installed protected authority and `webapp.apk` in a separate custom
profile. The fixture crashes its own renderer through CDP; the gate checks the
exact app process ends with exit 1 before the authority's desktop notice,
the notice token and profile, no launch before consent, Close and window X,
uninstall and shutdown without a restart, and explicit Restart through the
installed launcher to the default Activity in a fresh protected process. It
requires PowerShell 7 (`pwsh`), real Windows, WebView2 and the installed
service and fails if any is missing. It prints a progress line before each
case and each wait, with its deadline and the process ids it concerns (also in
`progress.log`), writes each case's `case-NAME.json` when the case starts and
when it ends (once the setup checks have passed, `not-run` for a case it never
reached), runs its cases before one overall deadline (`-TimeoutMinutes`) and
its cleanup before its own (`-CleanupMinutes`); a
window in which nothing may start is never shortened by a deadline, the gate
fails instead. The workflow keeps its `progress.log`,
`case-NAME.json` and per-case process and window evidence
(`out/webview-protected-restart`). Wiring this gate is not proof of a
successful run: review the final head's Windows job and artifacts before
approving a merge.

`python tools/test_app_crash_runtime.py --runtime RUNTIME --fixture crashnotice.apk
--output OUTPUT` runs on Windows without a Bluetooth radio. The isolated fixture
calls the production Android Bluetooth API after drawing a real application
window. It verifies the original null-receiver exception, exit 1, a readable text
report, the Hebrew Bluetooth notice surviving ART process exit, explicit
suppression, and suppression after drawing an offscreen `--hidden-window` frame.
The visibility gate also respects the nearest activity's desktop visibility,
including attached dialogs. It uses standalone Android services and a separate profile. It does
not establish multi-process device-mode behavior, native crash handling, or JBL
headphone connectivity. It never uses the synthetic Bluetooth backend.
