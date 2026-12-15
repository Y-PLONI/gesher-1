/* Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0 */
package com.gesher.app.webview;

/** Host-test access to the production factory and dispatch, which are package-private. */
public final class WebViewProcessFailureFixture {
    private WebViewProcessFailureFixture() {}

    public static RuntimeException unhandled(int kind, String detail) {
        return WebViewProcessFailure.unhandled(kind, detail);
    }

    /** The production {@code endProcess} of a failure from {@link #unhandled}. */
    public static boolean endProcess(RuntimeException failure, boolean onMainThread,
            java.util.function.Predicate<Runnable> mainThreadFirst) {
        return ((WebViewProcessFailure) failure).endProcess(onMainThread, mainThreadFirst);
    }
}
