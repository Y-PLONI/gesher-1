/* Copyright (C) 2026 The Gesher Authors; SPDX-License-Identifier: Apache-2.0 */
package com.gesher.app.webview;

/** Host-test access to the production factory, which is package-private. */
public final class WebViewProcessFailureFixture {
    private WebViewProcessFailureFixture() {}

    public static RuntimeException unhandled(int kind, String detail) {
        return WebViewProcessFailure.unhandled(kind, detail);
    }
}
