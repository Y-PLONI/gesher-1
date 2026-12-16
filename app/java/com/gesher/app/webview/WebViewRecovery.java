/*
 * Copyright (C) 2026 The Gesher Authors
 * SPDX-License-Identifier: Apache-2.0
 */
package com.gesher.app.webview;

import java.util.ArrayDeque;

/**
 * When a WebView recovers from a failed WebView2 process that the app's
 * WebViewClient.onRenderProcessGone did not handle (GesherWebViewProvider). A renderer exit
 * reloads the page in a new renderer; a browser exit gives the WebView a new WebView2 and
 * loads its last URL again. At most {@link #MAX_PER_MINUTE} recoveries in any minute, so a
 * process that keeps failing does not loop. A browser exit right after a recovery is a new
 * failure of the new WebView2 (the retired host's reports no longer arrive), so it is
 * recovered from too, within that limit; {@link #DUPLICATE_MS} is 0. Times are a monotonic clock in milliseconds. Not thread-safe: the WebView's
 * Looper only.
 */
final class WebViewRecovery {
    // COREWEBVIEW2_PROCESS_FAILED_KIND values (WebView2.h).
    static final int BROWSER_PROCESS_EXITED = 0;
    static final int RENDER_PROCESS_EXITED = 1;

    static final int MAX_PER_MINUTE = 3;
    static final long WINDOW_MS = 60_000;
    // A failure of the new WebView2 right after a recovery is a new crash, not a repeat: the
    // retired host's reports never arrive (WebView2Host.onEvent), so none is dropped as one.
    static final long DUPLICATE_MS = 0;

    enum Action {
        /** Reload the page: a new renderer. */
        RELOAD,
        /** Replace the WebView2 and load the last URL again. */
        RECREATE,
        /** Another report of the failure being recovered from: nothing to do. */
        DUPLICATE,
        /** Too many recoveries in the last minute: the WebView stays as it is. */
        LIMITED,
        /** A kind of failure that is not recovered from (unresponsive, a frame, a utility). */
        UNSUPPORTED,
    }

    private final ArrayDeque<Long> mRecent = new ArrayDeque<>();

    /** What to do about a failure of {@code kind} at {@code now}; a recovery is counted. */
    Action next(int kind, long now) {
        if (kind != BROWSER_PROCESS_EXITED && kind != RENDER_PROCESS_EXITED) return Action.UNSUPPORTED;
        Long last = mRecent.peekLast();
        if (kind == BROWSER_PROCESS_EXITED && last != null && now - last < DUPLICATE_MS) {
            return Action.DUPLICATE;
        }
        while (!mRecent.isEmpty() && now - mRecent.peekFirst() >= WINDOW_MS) mRecent.pollFirst();
        if (mRecent.size() >= MAX_PER_MINUTE) return Action.LIMITED;
        mRecent.addLast(now);
        return kind == RENDER_PROCESS_EXITED ? Action.RELOAD : Action.RECREATE;
    }

    /** Recoveries counted in the last minute (after {@link #next}): for the log. */
    int recent() {
        return mRecent.size();
    }
}
