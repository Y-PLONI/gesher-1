package com.gesher.app.webview;

/** WebViewRecovery's policy: which failures are recovered from, duplicates and the limit. */
public final class WebViewRecoveryTest {
    static int checks;

    static void check(boolean condition, String label) {
        if (!condition) throw new AssertionError(label);
        checks++;
    }

    public static void main(String[] args) {
        WebViewRecovery policy = new WebViewRecovery();
        long t = 1_000_000;
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t) == WebViewRecovery.Action.RELOAD,
                "a renderer exit reloads the page");
        check(policy.next(WebViewRecovery.BROWSER_PROCESS_EXITED, t + 5_000) == WebViewRecovery.Action.RECREATE,
                "a browser exit replaces the WebView2");
        check(policy.next(WebViewRecovery.BROWSER_PROCESS_EXITED, t + 5_500) == WebViewRecovery.Action.DUPLICATE,
                "the same browser exit reported again is not a second recovery");
        check(policy.recent() == 2, "a duplicate is not counted");
        check(policy.next(2, t + 6_000) == WebViewRecovery.Action.UNSUPPORTED,
                "an unresponsive renderer is not recovered from here");
        check(policy.next(3, t + 6_000) == WebViewRecovery.Action.UNSUPPORTED, "a frame's renderer is not");
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t + 10_000) == WebViewRecovery.Action.RELOAD,
                "third recovery this minute");
        check(policy.recent() == WebViewRecovery.MAX_PER_MINUTE, "three counted");
        check(policy.next(WebViewRecovery.BROWSER_PROCESS_EXITED, t + 20_000) == WebViewRecovery.Action.LIMITED,
                "a fourth failure within the minute is not recovered from");
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t + 59_999) == WebViewRecovery.Action.LIMITED,
                "still within the minute of the first");
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t + 60_000) == WebViewRecovery.Action.RELOAD,
                "the first recovery left the window");
        check(policy.recent() == WebViewRecovery.MAX_PER_MINUTE, "the window slides");
        WebViewRecovery fresh = new WebViewRecovery();
        check(fresh.next(WebViewRecovery.BROWSER_PROCESS_EXITED, 0) == WebViewRecovery.Action.RECREATE
                && fresh.next(WebViewRecovery.BROWSER_PROCESS_EXITED, WebViewRecovery.DUPLICATE_MS)
                        == WebViewRecovery.Action.RECREATE,
                "a browser exit after the duplicate window is a new failure");
        System.out.println("WebViewRecoveryTest all passed: " + checks);
    }
}
