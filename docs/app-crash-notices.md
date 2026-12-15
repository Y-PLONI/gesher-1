# Desktop app crash notices

An uncaught Java failure reaching `GesherAppProcess.main` or the standalone
`Main.main` is still logged and exits with status 1. If the process has a shown
application window, `AppCrash` writes a UTF-8 text crash report and starts
`gesher-launch --app-crash PACKAGE KIND REPORT EVENT` (for a WebView process
failure, also `PID CREATED`, below) as an independent host dialog.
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
process. Gesher does the same: the WebView throws Gesher's own
`WebViewProcessFailure` on its Looper, the process ends through the ordinary
uncaught-failure path above (exit 1, the crash report), and `CrashDiagnosis`
recognizes that type (never a message text) as kind `webview`. Gesher never
reloads the page, recreates the WebView, replays a request or keeps the broken
process. An app that handles the failure keeps running (docs/webview.md).

The notice for this kind is
`gesher-launch --app-crash PACKAGE webview REPORT EVENT PID CREATED`: a fixed
grammar with an Android package name (two or more `[A-Za-z][A-Za-z0-9_]*`
segments), the dying process's id and its Windows creation time
(`Zygote.startTime`, a FILETIME), both positive decimals. No command, URL or
other text of the app's is passed. Without a creation time the notice is the
generic one. Maintainer decision (PR #859, CONTRIBUTING.md): the notice may offer
to start the whole app again, with **Restart app** and **Close** (the default).
Its text warns that the app starts from the beginning and anything not saved
before it closed is lost and not restored. Close, Esc and the window's X start
nothing. The offer is made only when every check passes; otherwise the notice
has only OK, as the ordinary ones:

- the helper runs as the interactive desktop user: not in an AppContainer, not
  restricted, and in the logon session of its window station. The protected
  installed runtime's applications (an AppContainer under a separate service
  identity, docs/sandbox.md) and operator-approved unisolated ones (the service
  identity) fail this check, so **the installed protected runtime does not offer
  a restart**: it would need a launch through the protected authority, which is
  not implemented;
- `gesher-app.exe` or `gesher-app.ps1` is beside the launcher or in its `App`
  folder;
- the desktop user's own environment (`CreateEnvironmentBlock`, not inherited)
  selects the same profile as the app's `GESHER_PROFILE` (compared only, never
  used);
- the crashed process is identified: its id is free (it ended), or the process
  with that id has exactly that creation time (its handle is then held, so the
  id cannot be reused), or a process with another creation time has the id (a
  reuse: the app has ended, and that process is never waited on). A creation
  time after the helper's own is rejected.

After Restart, the helper waits up to 20 seconds for that exact process to end.
If it does not, nothing is started and a notice says so. Otherwise the helper's
environment becomes the desktop user's own and it continues as
`gesher-launch launch PACKAGE`, the path a Start menu shortcut takes: the native
`gesher-app.exe` (PowerShell only where there is none), detached, with the
splash, the launch failure dialog and no output handles inherited from the app.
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
| WebView2 browser/renderer process exit the app did not handle | The app's web content process stopped; with the checks above, Restart app / Close | Gesher's `WebViewProcessFailure` in the cause chain, thrown only by the WebView for `ProcessFailed` kinds 0 and 1 after `onRenderProcessGone` returned false. Other kinds (unresponsive, frame, utility, GPU) are only logged. |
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
generic fallback and suppression when hidden or opted out.

With `--launcher`, the WebView notice runs from an isolated copy of the
launcher whose only neighbour is a `gesher-app.ps1` stand-in that records how
it was started, and a real process stands in for the crashed app: Close and Esc
start nothing (English and Hebrew), a mismatched or unknown profile offers no
restart, Restart starts nothing while the exact process runs and then
`launch PACKAGE` without the app's environment, a live process with the id but
another creation time is not waited on, and a process that does not end in
time is not restarted. `tests/native/app_crash_restart_test.cc` (Windows CI)
checks the grammar, process identity with real processes, the desktop
environment block, profile selection and environment replacement. Neither
runs a real app's WebView2 failure, the installed `gesher-app.exe` restart or
the protected runtime.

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
