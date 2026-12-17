/* Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0 */
import com.gesher.app.CrashDiagnosis;
import com.gesher.app.AppCrash;
import com.gesher.app.window.WindowSession;
import com.gesher.server.WindowsBluetooth;
import com.gesher.server.Zygote;

public final class CrashDiagnosisTest {
    private static int checks;
    private static void check(boolean value) {
        checks++;
        if (!value) throw new AssertionError("check " + checks);
    }
    public static void main(String[] args) throws Exception {
        if (args.length != 0) {
            WindowSession.shown = true;
            Zygote.startTime = 1;
            AppCrash.report(new IllegalStateException());
            check(Zygote.command == null);
            // GESHER_CRASH_DIALOGS=0 also suppresses the WebView notice and its offer.
            AppCrash.report(com.gesher.app.webview.WebViewProcessFailureFixture.unhandled(0, ""));
            check(Zygote.command == null && Zygote.startTimePid == 0);
            // ...and the protected device is not asked for its notice either.
            check(Zygote.webViewReports == 0);
            System.out.println("PASS: explicit dialog suppression");
            return;
        }
        Throwable npe = new NullPointerException("Attempt to invoke virtual method "
                + "'android.bluetooth.le.BluetoothLeScanner android.bluetooth.BluetoothAdapter."
                + "getBluetoothLeScanner()' on a null object reference");
        check(CrashDiagnosis.kind(npe, () -> false).equals("bluetooth"));
        check(CrashDiagnosis.kind(npe, () -> true).equals("generic"));
        check(CrashDiagnosis.kind(npe, () -> { throw new UnsatisfiedLinkError(); }).equals("generic"));
        check(CrashDiagnosis.kind(new RuntimeException(npe), () -> false).equals("bluetooth"));
        check(CrashDiagnosis.kind(new NullPointerException("BluetoothAdapter"), () -> false).equals("generic"));
        java.util.concurrent.atomic.AtomicInteger probes = new java.util.concurrent.atomic.AtomicInteger();
        check(CrashDiagnosis.kind(new NullPointerException("Attempt to invoke virtual method "
                + "'void android.hardware.usb.UsbManager.open()' on a null object reference"),
                () -> { probes.incrementAndGet(); return false; }).equals("generic"));
        check(probes.get() == 0);
        check(CrashDiagnosis.kind(new SecurityException("denied"), () -> true).equals("security"));
        check(CrashDiagnosis.kind(new RuntimeException(new NoSuchMethodError()), () -> true).equals("compatibility"));
        check(CrashDiagnosis.kind(new UnsatisfiedLinkError(), () -> true).equals("compatibility"));
        check(CrashDiagnosis.kind(new ExceptionInInitializerError(new NullPointerException()), () -> true).equals("generic"));
        check(CrashDiagnosis.kind(new BootstrapMethodError(new IllegalStateException()), () -> true).equals("generic"));
        check(CrashDiagnosis.kind(new IllegalStateException(), () -> true).equals("generic"));
        Throwable cycle = new Throwable() { @Override public Throwable getCause() { return this; } };
        check(CrashDiagnosis.kind(cycle, () -> true).equals("generic"));

        // Run the complete production reporting method. Only Android/Windows boundaries
        // are stand-ins; no real hardware, process or UI is claimed by this host test.
        WindowSession.shown = false;
        AppCrash.report(npe);
        check(Zygote.command == null);
        WindowSession.shown = true;
        WindowsBluetooth.hr = 0x8007048f;
        AppCrash.report(npe);
        check(Zygote.command.contains(" --app-crash "));
        check(Zygote.command.contains("\"bluetooth\""));
        check(Zygote.command.contains("test.pkg"));
        check(Zygote.breakaway);
        WindowsBluetooth.hr = 0x80004001; // missing JNI is not absent hardware
        AppCrash.report(npe);
        check(Zygote.command.contains("\"generic\""));
        WindowsBluetooth.hr = 0;
        WindowsBluetooth.present = true;
        AppCrash.report(npe);
        check(Zygote.command.contains("\"generic\""));
        // The generic grammar is unchanged: exactly package, kind, report and event.
        check(Zygote.command.endsWith("\"" + Zygote.lastQuoted + "\""));

        // An unhandled WebView2 browser/renderer exit: Gesher's typed failure, not text.
        RuntimeException browser = com.gesher.app.webview.WebViewProcessFailureFixture
                .unhandled(0, "reason=3 exit=0xc0000005");
        RuntimeException renderer = com.gesher.app.webview.WebViewProcessFailureFixture
                .unhandled(1, null);
        check(browser instanceof com.gesher.app.webview.WebViewProcessFailure
                && ((com.gesher.app.webview.WebViewProcessFailure) browser).kind() == 0);
        check(browser.getMessage().contains("browser process")
                && browser.getMessage().contains("[reason=3 exit=0xc0000005]")
                && browser.getMessage().contains("onRenderProcessGone did not handle it"));
        check(renderer != null && renderer.getMessage().contains("renderer process")
                && !renderer.getMessage().contains("["));
        // Unresponsive, frame, utility, sandbox helper, GPU, plugin and unknown failures
        // are only logged: they do not end the app.
        for (int kind = 2; kind <= 10; kind++) {
            check(com.gesher.app.webview.WebViewProcessFailureFixture.unhandled(kind, "x") == null);
        }
        check(com.gesher.app.webview.WebViewProcessFailureFixture.unhandled(-1, "x") == null);
        check(CrashDiagnosis.kind(browser, () -> true).equals("webview"));
        check(CrashDiagnosis.kind(renderer, () -> true).equals("webview"));
        check(CrashDiagnosis.kind(new RuntimeException(browser), () -> true).equals("webview"));
        check(CrashDiagnosis.kind(new SecurityException("wrapped", browser), () -> true)
                .equals("webview"));
        // The same words from any other exception are not the typed failure.
        check(CrashDiagnosis.kind(new IllegalStateException(browser.getMessage()), () -> true)
                .equals("generic"));
        // Production reporting: the notice gets this process's pid and Windows creation
        // time, in decimal, after the four generic arguments.
        Zygote.startTime = 0x01db2f0e12345678L;
        // Hidden/headless runs stay quiet for this failure too.
        WindowSession.shown = false;
        String before = Zygote.command;
        AppCrash.report(browser);
        check(Zygote.command == before && Zygote.startTimePid == 0);
        WindowSession.shown = true;
        AppCrash.report(browser);
        check(Zygote.command.contains(" --app-crash \"test.pkg\" \"webview\" "));
        check(Zygote.command.endsWith("\" 123 " + Long.toUnsignedString(0x01db2f0e12345678L)));
        check(Zygote.startTimePid == 123);
        // A package name the helper's restart grammar refuses gets the generic notice
        // (the helper would otherwise reject the arguments and show nothing).
        for (String name : new String[] {"testpkg", "test.pkg-x", "1test.pkg"}) {
            android.app.Application.name = name;
            AppCrash.report(browser);
            check(Zygote.command.contains("\"generic\"") && !Zygote.command.contains(" 123 "));
        }
        android.app.Application.name = "test.pkg";
        // Without a valid creation time (0: unknown; Windows FILETIMEs are positive) no
        // restart can be offered: the generic notice and grammar.
        for (long invalid : new long[] {0, -2L}) {
            Zygote.startTime = invalid;
            AppCrash.report(browser);
            check(Zygote.command.contains("\"generic\"") && !Zygote.command.contains("\"webview\"")
                    && Zygote.command.endsWith("\"" + Zygote.lastQuoted + "\""));
        }

        Zygote.startTime = 0x01db2f0e12345678L;

        // An app of the protected device: its process only asks the device's authority
        // (no arguments cross: the native boundary takes none) and starts no notice of
        // its own; the authority shows it after this process has ended. It writes no
        // report file of its own (the device's logs directory is the authority's; the
        // failure reached the app's device log on standard error). Other kinds never ask
        // the authority.
        int reportsBefore = Zygote.webViewReports;
        AppCrash.report(npe);
        check(Zygote.webViewReports == reportsBefore);
        Zygote.webViewReportStatus = 0;  // ERROR_SUCCESS: the authority marked its record
        Zygote.command = null;
        Zygote.startTimePid = 0;
        java.io.File deviceReport = new java.io.File("logs/test.pkg.crash.log");
        long reportBytes = deviceReport.length();
        AppCrash.report(browser);
        check(Zygote.webViewReports == reportsBefore + 1);
        check(Zygote.command == null && Zygote.startTimePid == 0);
        check(deviceReport.length() == reportBytes);
        // Hidden/headless: not asked.
        WindowSession.shown = false;
        AppCrash.report(browser);
        check(Zygote.webViewReports == reportsBefore + 1 && Zygote.command == null);
        WindowSession.shown = true;
        // Refused (5: ERROR_ACCESS_DENIED, no protected device) or failing: the app's own
        // notice, with its process identity, exactly as without a device.
        for (int refusal : new int[] {5, 50, -1}) {
            Zygote.webViewReportStatus = refusal;
            Zygote.webViewReportFails = refusal < 0;
            AppCrash.report(browser);
            check(Zygote.command != null && Zygote.command.contains(" --app-crash \"test.pkg\" \"webview\" ")
                    && Zygote.command.endsWith("\" 123 " + Long.toUnsignedString(0x01db2f0e12345678L)));
            Zygote.command = null;
        }
        Zygote.webViewReportFails = false;

        // A WebView on a Looper other than the main one: the failure is not thrown on
        // that thread (Gesher's default handler only logs, so the process would live on)
        // but ahead of the main thread's queued messages, out of its loop, into the
        // ordinary reporting path. A real thread runs the loop, as Looper.loop does in
        // GesherAppProcess.main, whose catch reports it and exits with 1.
        Zygote.webViewReportStatus = 5;
        java.util.concurrent.LinkedBlockingDeque<Runnable> mainQueue =
                new java.util.concurrent.LinkedBlockingDeque<>();
        java.util.List<String> ran = java.util.Collections.synchronizedList(new java.util.ArrayList<>());
        Throwable[] escaped = new Throwable[1];
        int[] exitCode = {0};
        Thread mainThread = new Thread(() -> {
            try {
                while (true) mainQueue.take().run();
            } catch (Throwable t) {
                escaped[0] = t;
                AppCrash.report(t);
                exitCode[0] = 1;
            }
        }, "main");
        mainQueue.add(() -> ran.add("queued before the failure"));
        Throwable[] workerThrew = new Throwable[1];
        boolean[] delivered = new boolean[1];
        Thread webViewThread = new Thread(() -> {
            try {
                delivered[0] = com.gesher.app.webview.WebViewProcessFailureFixture.endProcess(
                        renderer, false, r -> { mainQueue.addFirst(r); return true; });
                ran.add("WebView thread went on");
            } catch (Throwable t) {
                workerThrew[0] = t;
            }
        }, "webview-looper");
        webViewThread.start();
        webViewThread.join(10_000);
        check(workerThrew[0] == null && delivered[0] && ran.contains("WebView thread went on"));
        Zygote.command = null;
        mainThread.start();
        mainThread.join(10_000);
        check(!mainThread.isAlive());
        check(escaped[0] == renderer && exitCode[0] == 1);
        check(!ran.contains("queued before the failure"));  // it went first
        check(Zygote.command != null && Zygote.command.contains("\"webview\""));
        // On the main thread itself it is thrown there, without posting anything.
        boolean[] posted = new boolean[1];
        try {
            com.gesher.app.webview.WebViewProcessFailureFixture.endProcess(
                    browser, true, r -> { posted[0] = true; return true; });
            check(false);
        } catch (RuntimeException thrown) {
            check(thrown == browser && !posted[0]);
        }
        // A main Looper that is already quitting takes nothing: reported to the caller.
        check(!com.gesher.app.webview.WebViewProcessFailureFixture.endProcess(browser, false, r -> false));

        Zygote.fail = true;
        AppCrash.report(npe); // a failed notice must not replace the app's failure
        check(npe.getMessage().endsWith("on a null object reference"));

        java.io.File report = new java.io.File("logs/events.crash.log");
        String first = com.gesher.app.CrashReport.append(report, "test.pkg", 1,
                new IllegalStateException("FIRST-EVENT"));
        String second = com.gesher.app.CrashReport.append(report, "test.pkg", 2,
                new IllegalStateException("SECOND-EVENT"));
        String evidence = java.nio.file.Files.readString(report.toPath());
        check(!first.equals(second));
        check(evidence.contains(first) && evidence.contains("FIRST-EVENT"));
        check(evidence.contains(second) && evidence.contains("SECOND-EVENT"));
        String longMessage = "x".repeat(200_000);
        com.gesher.app.CrashReport.append(report, "test.pkg", 3, new Exception(longMessage));
        evidence = java.nio.file.Files.readString(report.toPath());
        check(evidence.length() < 140_000 && evidence.contains("[stack trace truncated]"));
        // Exception messages reach the persisted report without their credentials.
        com.gesher.app.CrashReport.append(report, "test.pkg", 4, new IllegalStateException(
                "HTTP 401 for Authorization: Bearer ya29.a0CrashSecret\nCAUSE-TOKEN auth_token=987654"));
        evidence = java.nio.file.Files.readString(report.toPath());
        check(!evidence.contains("CrashSecret") && !evidence.contains("987654")
                && evidence.contains("Authorization: <redacted>")
                && evidence.contains("CAUSE-TOKEN auth_token=<redacted>"));
        System.out.println("PASS: " + checks + " crash diagnosis/reporting host checks");
    }
}
