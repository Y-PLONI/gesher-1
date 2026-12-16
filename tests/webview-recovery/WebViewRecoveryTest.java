package com.gesher.app.webview;

/** WebViewRecovery's policy: which failures are recovered from, a repeated browser failure and the limit. */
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
        check(policy.next(WebViewRecovery.BROWSER_PROCESS_EXITED, t + 5_500) == WebViewRecovery.Action.RECREATE,
                "a browser exit right after a recovery is a new failure of the new WebView2: recovered from again");
        check(policy.recent() == WebViewRecovery.MAX_PER_MINUTE, "each of those recoveries is counted");
        check(policy.next(2, t + 6_000) == WebViewRecovery.Action.UNSUPPORTED,
                "an unresponsive renderer is not recovered from here");
        check(policy.next(3, t + 6_000) == WebViewRecovery.Action.UNSUPPORTED, "a frame's renderer is not");
        check(policy.recent() == WebViewRecovery.MAX_PER_MINUTE, "an unsupported failure is not counted");
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t + 10_000) == WebViewRecovery.Action.LIMITED,
                "a fourth failure within the minute is not recovered from");
        check(policy.next(WebViewRecovery.BROWSER_PROCESS_EXITED, t + 20_000) == WebViewRecovery.Action.LIMITED,
                "a browser exit within the minute is limited too");
        check(policy.recent() == WebViewRecovery.MAX_PER_MINUTE, "a limited failure is not counted");
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t + 59_999) == WebViewRecovery.Action.LIMITED,
                "still within the minute of the first");
        check(policy.next(WebViewRecovery.RENDER_PROCESS_EXITED, t + 60_000) == WebViewRecovery.Action.RELOAD,
                "the first recovery left the window");
        check(policy.recent() == WebViewRecovery.MAX_PER_MINUTE, "the window slides");
        check(policy.next(WebViewRecovery.BROWSER_PROCESS_EXITED, t + 60_000) == WebViewRecovery.Action.LIMITED,
                "and is full again");
        // No browser failure is dropped as a duplicate: even at the same instant, one counts as
        // a new failure of the (new) WebView2, until the per-minute limit.
        check(WebViewRecovery.DUPLICATE_MS == 0, "no repeat window: a retired host's reports never arrive");
        WebViewRecovery fresh = new WebViewRecovery();
        for (int i = 0; i < WebViewRecovery.MAX_PER_MINUTE; i++) {
            check(fresh.next(WebViewRecovery.BROWSER_PROCESS_EXITED, i) == WebViewRecovery.Action.RECREATE,
                    "browser exit " + (i + 1) + " in a row is recovered from, never a duplicate");
        }
        check(fresh.next(WebViewRecovery.BROWSER_PROCESS_EXITED, WebViewRecovery.MAX_PER_MINUTE)
                == WebViewRecovery.Action.LIMITED, "then the limit, not a duplicate, stops it");
        System.out.println("WebViewRecoveryTest all passed: " + checks);
    }
}
