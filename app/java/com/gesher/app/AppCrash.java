/* Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0 */
package com.gesher.app;

import android.app.ActivityThread;
import android.app.Application;
import com.gesher.app.shell.Shell;
import com.gesher.app.window.WindowSession;
import com.gesher.server.Device;
import com.gesher.server.WindowsBluetooth;
import com.gesher.server.Zygote;
import java.util.Collections;

/** Best-effort desktop notice for an app whose main entry point is already failing. */
public final class AppCrash {
    private AppCrash() {}

    /** gesher-launch's grammar for a restartable package (app_crash_restart.h). */
    private static final String PACKAGE_NAME = "[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+";

    public static void report(Throwable failure) {
        try {
            if ("0".equals(System.getenv("GESHER_CRASH_DIALOGS"))) return;
            WindowSession session = WindowSession.get();
            // Background-only processes and hidden/headless automation must stay quiet.
            if (session == null || !session.hasShownApplicationWindow()) return;
            Application app = ActivityThread.currentApplication();
            if (app == null) return;
            String pkg = app.getPackageName();
            String kind = CrashDiagnosis.kind(failure, () -> {
                WindowsBluetooth.Adapter adapter = WindowsBluetooth.cachedAdapter(10_000);
                // An activation/JNI failure is not evidence of missing hardware.
                if (adapter == null || adapter.hr != 0x8007048f) {
                    throw new IllegalStateException("unknown radio state");
                }
                return adapter.present;
            });
            int pid = android.os.Process.myPid();
            // An app of the installed (protected) device runs under a separate service
            // identity: a notice it starts cannot start the app again as the desktop user,
            // and its report is not readable there. Its process only records the WebView
            // failure with the device's authority, which, once this exact process has
            // ended with exit code 1, shows the desktop notice itself (with the consented
            // restart). Without such an authority, or when it refuses, the notice is this
            // process's own, as below. An accepted report writes no file of its own: the
            // device's logs directory is the authority's, and this app identity cannot
            // create files in it (protected_runtime_session.cc grants an app only its
            // own .logcat). The failure and its stack trace already reached the device's
            // log of this app through this process's standard error (GesherAppProcess).
            if ("webview".equals(kind) && reportedToDevice()) return;
            String exe = Zygote.exePath();
            String reporter = exe.substring(0, exe.lastIndexOf('\\')) + "\\gesher-launch.exe";
            if (!Shell.exists(reporter)) return;
            // Standalone/console runs may have redirected their output elsewhere.
            // Give every notice its own text report rather than pointing at a log
            // which may not exist (or at the binary .logcat stream).
            // A WebView process failure's notice may offer to start the app again, after
            // the user agrees and this exact process (pid and Windows creation time) has
            // ended. Without its creation time, or for a package name outside the
            // helper's grammar (it would refuse the notice), it is the generic notice.
            if ("webview".equals(kind) && (pkg.length() > 255 || !pkg.matches(PACKAGE_NAME))) {
                kind = "generic";
            }
            long created = "webview".equals(kind) ? Zygote.startTime(pid) : 0;
            if ("webview".equals(kind) && created <= 0) kind = "generic";
            java.io.File report = new java.io.File(Device.logsDir(), pkg + ".crash.log");
            String event = CrashReport.append(report, pkg, pid, failure);
            String log = Zygote.windowsPath(report.getAbsolutePath());
            String command = Zygote.quote(reporter) + " --app-crash " + Zygote.quote(pkg)
                    + " " + Zygote.quote(kind) + " " + Zygote.quote(log) + " " + Zygote.quote(event);
            if (created > 0 && "webview".equals(kind)) {
                command += " " + pid + " " + Long.toUnsignedString(created);
            }
            // A separate host process owns the dialog. Never wait for its dismissal or
            // replace the original exception, exit code, or process cleanup.
            Zygote.spawn(command, Collections.emptyList(),
                    new java.io.File(Device.logsDir(), "crash-dialog.log").getAbsolutePath(), true);
        } catch (Throwable noticeFailure) {
            System.err.println("gesher-app: crash notice unavailable: " + noticeFailure);
        }
    }

    private static boolean reportedToDevice() {
        try {
            return Zygote.reportWebViewFailure();
        } catch (Throwable unavailable) {
            System.err.println("gesher-app: protected crash notice unavailable: " + unavailable);
            return false;
        }
    }
}
