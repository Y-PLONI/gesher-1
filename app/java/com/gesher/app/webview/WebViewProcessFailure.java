/* Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0 */
package com.gesher.app.webview;

/**
 * WebView2's browser or renderer process exited and the app's
 * {@code WebViewClient.onRenderProcessGone} did not handle it (returned false). Android
 * then ends the app's process; Gesher throws this on the WebView's Looper, so the process
 * ends through its ordinary uncaught-failure path ({@code GesherAppProcess.main}, exit 1,
 * {@code AppCrash}). The desktop crash notice recognizes this type, never a message
 * text, and may offer to start the whole app again, only after the user explicitly
 * agrees (docs/app-crash-notices.md). Nothing here reloads or recreates a WebView.
 */
public final class WebViewProcessFailure extends RuntimeException {
    private static final long serialVersionUID = 1L;

    /** COREWEBVIEW2_PROCESS_FAILED_KIND values (WebView2.h). */
    static final int BROWSER_PROCESS_EXITED = 0;
    static final int RENDER_PROCESS_EXITED = 1;

    private final int mKind;

    private WebViewProcessFailure(int kind, String detail) {
        super((kind == BROWSER_PROCESS_EXITED ? "WebView2's browser process" : "WebView2's renderer process")
                + " exited (kind " + kind + ")"
                + (detail != null && !detail.isEmpty() ? " [" + detail + "]" : "")
                + " and WebViewClient.onRenderProcessGone did not handle it");
        mKind = kind;
    }

    /**
     * The failure that ends the app for an unhandled failure of {@code kind}, or null for
     * kinds that are not a browser or renderer exit (an unresponsive renderer, a frame's,
     * a utility, GPU or plugin process): those are only logged, as before.
     * {@code detail} is the native side's reason/exit code/process description.
     */
    static WebViewProcessFailure unhandled(int kind, String detail) {
        if (kind != BROWSER_PROCESS_EXITED && kind != RENDER_PROCESS_EXITED) return null;
        return new WebViewProcessFailure(kind, detail);
    }

    /** The COREWEBVIEW2_PROCESS_FAILED_KIND: 0 browser, 1 renderer. */
    public int kind() {
        return mKind;
    }

    /**
     * Ends the app's process with this failure, through its ordinary uncaught-failure
     * path: out of the main Looper into {@code GesherAppProcess.main} (or
     * {@code Main.main}), which reports it ({@code AppCrash}) and exits with 1.
     *
     * <p>On the main thread it is thrown here. On another Looper's thread (a WebView
     * created on a HandlerThread) a throw would end only that thread: Gesher's default
     * uncaught-exception handler logs, where Android's kills the process, and it stays
     * so for unrelated failures. So it is thrown on the main thread instead, ahead of
     * the messages queued there ({@code mainThreadFirst}: the main Looper's
     * {@code postAtFrontOfQueue}), and this thread returns normally until the process
     * ends. Returns false when the main thread could not take it (its Looper is
     * already quitting, so the process is ending anyway).
     */
    boolean endProcess(boolean onMainThread, java.util.function.Predicate<Runnable> mainThreadFirst) {
        if (onMainThread) throw this;
        return mainThreadFirst.test(() -> {
            throw this;
        });
    }
}
