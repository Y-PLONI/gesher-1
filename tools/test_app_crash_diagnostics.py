#!/usr/bin/env python3
"""Run production Java crash classification/reporting with explicit host boundaries.

With --launcher EXE on Windows, also exercise the actual localized Win32 dialog,
argument parsing and dismissal. This does not substitute for Windows/ART app tests.
"""
import argparse
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def host_test():
    java_home = os.environ.get('JAVA_HOME_21_X64') or os.environ.get('JAVA_HOME')
    javac = str(Path(java_home) / 'bin/javac') if java_home else 'javac'
    java = str(Path(java_home) / 'bin/java') if java_home else 'java'
    stubs = {
        'android/app/ActivityThread.java': 'package android.app; public class ActivityThread { public static Application currentApplication() { return new Application(); } }',
        'android/app/Application.java': 'package android.app; public class Application { public static String name = "test.pkg"; public String getPackageName() { return name; } }',
        'android/os/Process.java': 'package android.os; public class Process { public static int myPid() { return 123; } }',
        'com/gesher/app/shell/Shell.java': 'package com.gesher.app.shell; public class Shell { public static boolean exists(String p) { return true; } }',
        'com/gesher/app/window/WindowSession.java': 'package com.gesher.app.window; public class WindowSession { public static boolean shown; public static WindowSession get() { return new WindowSession(); } public boolean hasShownApplicationWindow() { return shown; } }',
        'com/gesher/server/Device.java': 'package com.gesher.server; public class Device { public static java.io.File packageLog(String p) { return new java.io.File(p+".log"); } public static java.io.File logsDir() { return new java.io.File("logs"); } }',
        'com/gesher/server/WindowsBluetooth.java': 'package com.gesher.server; public class WindowsBluetooth { public static int hr; public static boolean present; public static class Adapter { public int hr = WindowsBluetooth.hr; public boolean present = WindowsBluetooth.present; } public static Adapter cachedAdapter(long age) { return new Adapter(); } }',
        'com/gesher/server/Zygote.java': '''package com.gesher.server; public class Zygote {
            public static String command, lastQuoted; public static boolean breakaway, fail;
            public static long startTime; public static int startTimePid;
            public static String exePath() { return "C:\\\\Gesher\\\\dalvikvm.exe"; }
            public static String windowsPath(String s) { return s; }
            public static String quote(String s) { lastQuoted = s; return "\\\""+s+"\\\""; }
            public static long startTime(int pid) { startTimePid = pid; return startTime; }
            public static int webViewReports, webViewReportStatus = 5; public static boolean webViewReportFails;
            public static boolean reportWebViewFailure() {
                webViewReports++; if(webViewReportFails) throw new UnsatisfiedLinkError("no native");
                return webViewReportStatus == 0;
            }
            public static int spawn(String s, java.util.List<String> e, String l, boolean b) {
                if(fail) throw new IllegalStateException("spawn failed"); command=s; breakaway=b; return 1;
            }}''',
    }
    with tempfile.TemporaryDirectory(prefix='gesher-crash-') as tmp:
        work = Path(tmp)
        sources = []
        for path, content in stubs.items():
            target = work / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(content, encoding='utf-8')
            sources.append(str(target))
        sources += [str(ROOT / 'app/java/com/gesher/app' / p) for p in ('AppCrash.java', 'CrashDiagnosis.java', 'CrashReport.java', 'LogRedaction.java')]
        sources += [str(ROOT / 'app/java/com/gesher/app/webview/WebViewProcessFailure.java')]
        sources += [str(ROOT / 'tests/app-crash' / p) for p in ('CrashDiagnosisTest.java', 'WebViewProcessFailureFixture.java')]
        subprocess.run([javac, '--release', '11', '-encoding', 'UTF-8', '-d', str(work), *sources], check=True, timeout=60)
        subprocess.run([java, '-cp', str(work), 'CrashDiagnosisTest'], cwd=work,
                       env=dict(os.environ, GESHER_CRASH_DIALOGS='1'), check=True, timeout=20)
        subprocess.run([java, '-cp', str(work), 'CrashDiagnosisTest', 'disabled'],
                       cwd=work, env=dict(os.environ, GESHER_CRASH_DIALOGS='0'), check=True, timeout=20)
        cache = work / 'cache-test'
        cache.mkdir()
        subprocess.run([javac, '--release', '11', '-d', str(cache),
                        str(ROOT / 'app/java/com/gesher/server/WindowsBluetooth.java'),
                        str(ROOT / 'tests/app-crash/BluetoothSnapshotTest.java')], check=True, timeout=60)
        subprocess.run([java, '-cp', str(cache), 'BluetoothSnapshotTest'], check=True, timeout=20)


def native_test(launcher, long_report=False):
    from ctypes import wintypes as w
    u = ctypes.WinDLL('user32', use_last_error=True)
    callback = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    u.EnumWindows.argtypes = [callback, w.LPARAM]
    u.EnumChildWindows.argtypes = [w.HWND, callback, w.LPARAM]
    u.GetWindowThreadProcessId.argtypes = [w.HWND, ctypes.POINTER(w.DWORD)]
    u.SendMessageTimeoutW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM,
                                    w.UINT, w.UINT, ctypes.POINTER(ctypes.c_size_t)]
    u.SendMessageTimeoutW.restype = w.LPARAM
    u.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, ctypes.c_int]
    u.GetDlgItem.argtypes = [w.HWND, ctypes.c_int]
    u.GetDlgItem.restype = w.HWND
    u.IsWindowVisible.argtypes = [w.HWND]
    u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
    expected = {'generic': ('because of an error', 'עקב שגיאה'),
                'bluetooth': ('Windows currently reports no Bluetooth adapter', 'Windows מדווח כרגע שאין מתאם'),
                'security': ('security or permission check', 'בדיקת אבטחה או הרשאות'),
                'compatibility': ('could not be linked', 'לא ניתן היה לקשר')}
    for lang in ('en', 'he'):
        for kind, texts in expected.items():
            package, log, event = 'fixture.pkg{1}', 'C:\\תיקייה עם רווחים\\app{0}.log', 'event{0}'
            if long_report:
                log = 'C:\\' + ('תיקייה עם רווחים\\' * 80) + 'app{0}.log'
            env = dict(os.environ, GESHER_LOCALES=lang)
            p = subprocess.Popen([str(launcher), '--app-crash', package, kind, log, event], env=env)
            found = []
            @callback
            def visit(hwnd, unused):
                pid = w.DWORD()
                u.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
                name = ctypes.create_unicode_buffer(256)
                u.GetClassNameW(hwnd, name, len(name))
                if pid.value == p.pid and name.value == '#32770' and u.IsWindowVisible(hwnd):
                    found.append(hwnd)
                return True
            try:
                deadline = time.monotonic() + 10
                text = ''
                ready = False
                required = (package, log, event, texts[lang == 'he'])
                while time.monotonic() < deadline and p.poll() is None:
                    found.clear()
                    u.EnumWindows(visit, 0)
                    if found:
                        hwnd = found[0]
                        labels, unreadable = [], []
                        @callback
                        def child(ch, unused):
                            buffer = ctypes.create_unicode_buffer(16384)
                            result = ctypes.c_size_t()
                            # GetWindowTextW cannot read another process's EDIT
                            # contents. WM_GETTEXT is marshalled by Windows;
                            # bound the send in case the launcher is unresponsive.
                            if u.SendMessageTimeoutW(ch, 0x000D, len(buffer),
                                    ctypes.addressof(buffer), 0x3, 1000,
                                    ctypes.byref(result)):  # SMTO_BLOCK | SMTO_ABORTIFHUNG
                                labels.append(buffer.value)
                            else:
                                unreadable.append(ch)
                            return True
                        u.EnumChildWindows(hwnd, child, 0)
                        text = '\n'.join(labels)
                        # The dialog HWND exists before WM_INITDIALOG finishes
                        # creating its body and buttons. Wait for the real text.
                        if not unreadable and all(part in text for part in required):
                            ready = True
                            break
                    time.sleep(.02)
                assert found, (lang, kind, 'dialog not shown')
                assert ready and all(part in text for part in required), (lang, kind, text)
                # Inspect what both native text controls actually receive, not
                # only whether the arguments occur somewhere in the message.
                assert '\u2068' not in text and '\u2069' not in text, (lang, kind, text)
                for value in (package, log, event):
                    assert '\u202a' + value + '\u202c' in text, (lang, kind, value)
                body = u.GetDlgItem(hwnd, 1901)  # GESHER_HOST_MESSAGE_TEXT
                name = ctypes.create_unicode_buffer(256)
                u.GetClassNameW(body, name, len(name))
                if long_report:
                    assert name.value == 'Edit', name.value
                elif kind == 'generic':
                    assert name.value == 'Static', name.value
                # Verify the real Hebrew text here; the native prompt and
                # generated catalog tests also check RTL language selection.
                assert u.PostMessageW(hwnd, 0x10, 0, 0)  # WM_CLOSE: dismiss the notice
                assert p.wait(timeout=5) == 0
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
    for args in ([], ['pkg'], ['pkg', 'unknown', 'log', 'event'], ['', 'generic', 'log', 'event'], ['pkg', 'generic', 'log'],
                 ['pkg', 'generic', 'log', 'event', '1', '2'],
                 ['com.example.app', 'webview', 'log', 'event'],
                 ['fixture.pkg{1}', 'webview', 'log', 'event', '1', '2'],
                 ['com.example.app', 'webview', 'log', 'event', '0', '2'],
                 ['com.example.app', 'webview', 'log', 'event', '1', '-2'],
                 ['com.example.app', 'webview', 'log', 'event', '1', 'launch other.app']):
        assert subprocess.run([str(launcher), '--app-crash', *args], timeout=5).returncode == 1
    print('PASS: 8 actual Windows crash dialogs (%s), literal Unicode arguments, Hebrew and malformed arguments'
          % ('scrolling EDIT' if long_report else 'ordinary text'))


def desktop_profile():
    """The profile gesher-app selects in the desktop user's own environment block."""
    from ctypes import wintypes as w
    advapi = ctypes.WinDLL('advapi32', use_last_error=True)
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    userenv = ctypes.WinDLL('userenv', use_last_error=True)
    kernel.GetCurrentProcess.restype = w.HANDLE
    advapi.OpenProcessToken.argtypes = [w.HANDLE, w.DWORD, ctypes.POINTER(w.HANDLE)]
    userenv.CreateEnvironmentBlock.argtypes = [ctypes.POINTER(ctypes.c_void_p), w.HANDLE, w.BOOL]
    userenv.DestroyEnvironmentBlock.argtypes = [ctypes.c_void_p]
    token = w.HANDLE()
    assert advapi.OpenProcessToken(kernel.GetCurrentProcess(), 0x8 | 0x2 | 0x4, ctypes.byref(token))
    block = ctypes.c_void_p()
    assert userenv.CreateEnvironmentBlock(ctypes.byref(block), token, False)
    kernel.CloseHandle(token)
    values, at = {}, block.value
    while True:
        entry = ctypes.wstring_at(at)
        if not entry:
            break
        name, _, value = entry[1:].partition('=')
        values[(entry[0] + name).upper()] = value
        at += (len(entry) + 1) * 2
    userenv.DestroyEnvironmentBlock(block)
    if values.get('GESHER_PROFILE'):
        return os.path.abspath(values['GESHER_PROFILE'])
    return os.path.join(values['LOCALAPPDATA'], 'Gesher')


def restart_test(launcher):
    """The WebView failure notice's consented restart, on the real Win32 dialog.

    The launcher copy runs from an isolated directory whose gesher-app.ps1 stand-in
    (the documented script fallback, as there is no gesher-app.exe beside it) only
    records how it was started. A real process stands in for the crashed app."""
    from ctypes import wintypes as w
    u = ctypes.WinDLL('user32', use_last_error=True)
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    callback = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    u.EnumWindows.argtypes = [callback, w.LPARAM]
    u.EnumChildWindows.argtypes = [w.HWND, callback, w.LPARAM]
    u.GetWindowThreadProcessId.argtypes = [w.HWND, ctypes.POINTER(w.DWORD)]
    u.SendMessageTimeoutW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM,
                                    w.UINT, w.UINT, ctypes.POINTER(ctypes.c_size_t)]
    u.SendMessageTimeoutW.restype = w.LPARAM
    u.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, ctypes.c_int]
    u.GetDlgItem.argtypes = [w.HWND, ctypes.c_int]
    u.GetDlgItem.restype = w.HWND
    u.IsWindowVisible.argtypes = [w.HWND]
    u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
    k.OpenProcess.restype = w.HANDLE
    k.GetProcessTimes.argtypes = [w.HANDLE] + [ctypes.POINTER(w.FILETIME)] * 4
    IDOK, IDCANCEL, IDYES, WM_CLOSE, WM_COMMAND = 1, 2, 6, 0x10, 0x111

    def created(pid):
        handle = k.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        assert handle, ctypes.get_last_error()
        times = [w.FILETIME() for _ in range(4)]
        assert k.GetProcessTimes(handle, *[ctypes.byref(t) for t in times])
        k.CloseHandle(handle)
        return (times[0].dwHighDateTime << 32) | times[0].dwLowDateTime

    def dialog(process, required, timeout=15):
        """The helper's visible #32770 once its text has all of `required`."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and process.poll() is None:
            found = []
            @callback
            def visit(hwnd, unused):
                pid = w.DWORD()
                u.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
                name = ctypes.create_unicode_buffer(256)
                u.GetClassNameW(hwnd, name, len(name))
                if pid.value == process.pid and name.value == '#32770' and u.IsWindowVisible(hwnd):
                    found.append(hwnd)
                return True
            u.EnumWindows(visit, 0)
            for hwnd in found:
                labels = []
                @callback
                def child(ch, unused):
                    buffer = ctypes.create_unicode_buffer(16384)
                    result = ctypes.c_size_t()
                    if u.SendMessageTimeoutW(ch, 0x000D, len(buffer), ctypes.addressof(buffer),
                                             0x3, 1000, ctypes.byref(result)):
                        labels.append(buffer.value)
                    return True
                u.EnumChildWindows(hwnd, child, 0)
                text = '\n'.join(labels)
                if all(part in text for part in required):
                    return hwnd, text
            time.sleep(.05)
        raise AssertionError(('no dialog with', required, process.poll()))

    def button(hwnd, ident):
        return bool(u.GetDlgItem(hwnd, ident))

    profile = desktop_profile()
    with tempfile.TemporaryDirectory(prefix='gesher-crash-restart-') as tmp:
        root = Path(tmp)
        helper = root / 'gesher-launch.exe'
        helper.write_bytes(Path(launcher).read_bytes())
        record = root / 'launched.txt'
        (root / 'gesher-app.ps1').write_text(
            "$lines = @(\n"
            "  ('args=' + ($args -join '|'))\n"
            "  ('binder=' + $env:GESHER_BINDER)\n"
            "  ('package=' + $env:GESHER_APP_PACKAGE)\n"
            "  ('detach=' + $env:GESHER_LAUNCH_DETACH)\n"
            "  ('locales=' + $env:GESHER_LOCALES)\n"
            "  ('profile=' + $env:GESHER_PROFILE)\n"
            "  ('android=' + $env:ANDROID_DATA)\n"
            ")\n"
            "Set-Content -LiteralPath (Join-Path $PSScriptRoot 'launched.txt') -Value $lines -Encoding UTF8\n"
            "exit 0\n", encoding='utf-8')
        package = 'com.example.crash'

        def run(case, lang='en', app_profile=profile, created_offset=0):
            """Starts a crashed stand-in, then the notice for it (as the app starts it)."""
            crashed = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(600)'])
            pid = crashed.pid
            start = created(pid) + created_offset
            # The dying app's environment: its private variables must not reach the launch.
            env = dict(os.environ, GESHER_LOCALES=lang, GESHER_BINDER='app-binder-' + case,
                       GESHER_APP_PACKAGE=package, GESHER_SPLASH='0')
            env.pop('GESHER_PROFILE', None)
            if app_profile is not None:
                env['GESHER_PROFILE'] = app_profile
            notice = subprocess.Popen([str(helper), '--app-crash', package, 'webview',
                                       str(root / 'app.crash.log'), 'event-' + case, str(pid),
                                       str(start)], env=env)
            return crashed, notice

        def finish(*processes):
            for p in processes:
                if p.poll() is None:
                    p.kill()
                p.wait()

        offer_en = ('start the application again', 'not saved before it closed is lost')
        offer_he = ('אפשר להפעיל את האפליקציה מחדש', 'כל מה שלא נשמר לפני שנסגרה אבד')
        checks = 0
        # 1. Close (the default button) refuses: nothing is started, the app stays as it is.
        for lang, texts in (('en', offer_en), ('he', offer_he)):
            crashed, notice = run('close-' + lang, lang)
            try:
                hwnd, text = dialog(notice, (package, 'event-close-' + lang) + texts)
                assert button(hwnd, IDYES) and button(hwnd, IDCANCEL) and not button(hwnd, IDOK), text
                assert u.PostMessageW(hwnd, WM_COMMAND, IDCANCEL, 0)
                assert notice.wait(timeout=5) == 0
                time.sleep(2)
                assert not record.exists() and crashed.poll() is None
                checks += 1
            finally:
                finish(notice, crashed)
        # 2. Esc/X (WM_CLOSE) is no restart either.
        crashed, notice = run('escape')
        try:
            hwnd, _ = dialog(notice, offer_en)
            assert u.PostMessageW(hwnd, WM_CLOSE, 0, 0)
            assert notice.wait(timeout=5) == 0
            time.sleep(2)
            assert not record.exists()
            checks += 1
        finally:
            finish(notice, crashed)
        # 3. Unavailable: the app ran in another profile than the desktop launch would
        #    use, or no app profile is known: the notice offers no restart at all.
        for other in (str(root / 'other-profile'), None):
            crashed, notice = run('unavailable', app_profile=other)
            try:
                hwnd, text = dialog(notice, (package, 'Microsoft Edge WebView2'))
                assert not any(part in text for part in offer_en), text
                assert button(hwnd, IDOK) and not button(hwnd, IDYES) and not button(hwnd, IDCANCEL)
                assert u.PostMessageW(hwnd, WM_COMMAND, IDOK, 0)
                assert notice.wait(timeout=5) == 0
                time.sleep(1)
                assert not record.exists()
                checks += 1
            finally:
                finish(notice, crashed)
        # 4. Restart starts nothing while the exact crashed process runs; once it has
        #    ended, `launch PACKAGE` in the desktop user's environment.
        crashed, notice = run('restart')
        try:
            hwnd, _ = dialog(notice, offer_en)
            assert u.PostMessageW(hwnd, WM_COMMAND, IDYES, 0)
            time.sleep(4)
            assert not record.exists() and notice.poll() is None, 'restarted before the app ended'
            crashed.kill()
            crashed.wait()
            deadline = time.monotonic() + 30
            while not record.exists() and time.monotonic() < deadline:
                time.sleep(.1)
            time.sleep(.5)
            lines = record.read_text(encoding='utf-8-sig').splitlines()
            assert lines[0] == 'args=launch|' + package, lines
            assert 'binder=' in lines and 'package=' in lines, lines  # nothing of the app's
            assert 'detach=1' in lines and 'locales=en' not in lines, lines
            record.unlink()
            checks += 1
        finally:
            finish(notice, crashed)
        # 5. A live process with the id but another creation time is not the app (a
        #    reused id): it is never waited on; the crashed app has ended.
        crashed, notice = run('reused', created_offset=-1)
        try:
            hwnd, _ = dialog(notice, offer_en)
            assert u.PostMessageW(hwnd, WM_COMMAND, IDYES, 0)
            deadline = time.monotonic() + 30
            while not record.exists() and time.monotonic() < deadline:
                time.sleep(.1)
            assert record.exists() and crashed.poll() is None
            time.sleep(.5)
            record.unlink()
            checks += 1
        finally:
            finish(notice, crashed)
        # 6. The crashed process does not end in time: no restart, and the user is told.
        crashed, notice = run('timeout')
        try:
            hwnd, _ = dialog(notice, offer_en)
            assert u.PostMessageW(hwnd, WM_COMMAND, IDYES, 0)
            warning, text = dialog(notice, (package, 'did not finish closing'), timeout=40)
            assert u.PostMessageW(warning, WM_COMMAND, IDOK, 0)
            assert notice.wait(timeout=5) == 1
            assert not record.exists() and crashed.poll() is None
            checks += 1
        finally:
            finish(notice, crashed)

        # 7. The notice the protected device's authority starts after the exact
        #    registered process ended with exit 1: `--app-crash PACKAGE webview-restart`,
        #    its environment the authority's (the desktop user's own, with the device's
        #    profile). Here the test starts it as the authority would, with a custom
        #    profile and desktop settings that must remain intact. The authority
        #    itself, its process checks and the real gesher-app are not run here.
        device_offer = offer_en + ('export the Gesher logs',)
        custom = str(root / 'Custom Profile')

        def device(case, lang='en', extra=()):
            env = dict(os.environ)
            for private in ('GESHER_BINDER', 'GESHER_APP_PACKAGE', 'ANDROID_DATA', 'GESHER_LOG_FILE'):
                env.pop(private, None)
            env.update(GESHER_LOCALES=lang, GESHER_PROFILE=custom, GESHER_SPLASH='0')
            return subprocess.Popen([str(helper), '--app-crash', package, 'webview-restart', *extra], env=env)

        for lang, texts in (('en', device_offer), ('he', offer_he + ('לייצא את יומני גשר',))):
            notice = device('close-' + lang, lang)
            try:
                hwnd, text = dialog(notice, (package,) + texts)
                assert 'Event' not in text and 'מזהה אירוע' not in text and 'crash.log' not in text, text
                assert button(hwnd, IDYES) and button(hwnd, IDCANCEL) and not button(hwnd, IDOK), text
                assert u.PostMessageW(hwnd, WM_COMMAND, IDCANCEL, 0)
                assert notice.wait(timeout=5) == 0
                time.sleep(2)
                assert not record.exists()
                checks += 1
            finally:
                finish(notice)
        notice = device('escape')
        try:
            hwnd, _ = dialog(notice, device_offer)
            assert u.PostMessageW(hwnd, WM_CLOSE, 0, 0)
            assert notice.wait(timeout=5) == 0
            time.sleep(2)
            assert not record.exists()
            checks += 1
        finally:
            finish(notice)
        for extra in (('1',), (str(root / 'app.crash.log'), 'event'), (str(root / 'x'), 'e', '1', '2')):
            notice = device('malformed', extra=extra)
            try:
                assert notice.wait(timeout=10) == 1  # refused before any dialog
                assert not record.exists()
                checks += 1
            finally:
                finish(notice)
        notice = device('restart')
        try:
            hwnd, _ = dialog(notice, device_offer)
            assert u.PostMessageW(hwnd, WM_COMMAND, IDYES, 0)
            deadline = time.monotonic() + 30
            while not record.exists() and time.monotonic() < deadline:
                time.sleep(.1)
            time.sleep(.5)
            lines = record.read_text(encoding='utf-8-sig').splitlines()
            assert lines[0] == 'args=launch|' + package, lines
            assert 'profile=' + custom in lines and 'locales=en' in lines, lines
            assert 'binder=' in lines and 'package=' in lines and 'android=' in lines, lines
            assert 'detach=1' in lines, lines
            record.unlink()
            checks += 1
        finally:
            finish(notice)
    print('PASS: %d actual Windows WebView crash notices: refusal, Esc, unavailable restart, '
          'restart only after the exact process ended, reused id, bounded wait, the protected '
          "device's notice (refusal, Esc, grammar, profile and desktop settings kept)" % checks)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launcher', type=Path)
    args = parser.parse_args()
    host_test()
    if args.launcher:
        native_test(args.launcher.resolve())
        native_test(args.launcher.resolve(), long_report=True)
        restart_test(args.launcher.resolve())
