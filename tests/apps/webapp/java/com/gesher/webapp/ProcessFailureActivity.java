// Copyright (C) 2026 The Gesher Authors; All rights reserved.
package com.gesher.webapp;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.webkit.CookieManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.TextView;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Isolated APK fixture: crashes only its own WebView through the real CDP host.
 *
 * <p>What it proves: the app's own onRenderProcessGone callback, the typed
 * whole-app failure when it is not handled, and (handled) a new WebView that runs
 * JavaScript and whose cookie operations work after the view was destroyed, i.e.
 * through the hidden cookie service. It does not prove that Gesher never reloads a
 * failed WebView: the view is destroyed inside the callback. That observation is
 * the native probe's bounded window (tests/native/webview_process_failure_test.cc).
 */
public abstract class ProcessFailureActivity extends Activity {
    private static final String ORIGIN = "https://process-failure.gesher.invalid/";
    private Handler owner;
    private HandlerThread worker;
    private WebView web;
    private int gone;
    private int starts;
    private boolean sent;
    private boolean replacementChecked;

    protected abstract boolean handled();
    protected boolean browser() { return false; }
    protected boolean background() { return false; }

    public static final class RendererHandled extends ProcessFailureActivity {
        protected boolean handled() { return true; }
    }
    public static final class BrowserHandled extends ProcessFailureActivity {
        protected boolean handled() { return true; }
        protected boolean browser() { return true; }
    }
    public static final class RendererUnhandled extends ProcessFailureActivity {
        protected boolean handled() { return false; }
    }
    public static final class BrowserUnhandled extends ProcessFailureActivity {
        protected boolean handled() { return false; }
        protected boolean browser() { return true; }
    }
    public static final class BackgroundUnhandled extends ProcessFailureActivity {
        protected boolean handled() { return false; }
        protected boolean background() { return true; }
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        TextView text = new TextView(this);
        text.setText("Isolated WebView process failure test");
        setContentView(text);
        if (background()) {
            worker = new HandlerThread("webview-failure-fixture");
            worker.start();
            owner = new Handler(worker.getLooper());
        } else {
            owner = new Handler(Looper.getMainLooper());
        }
        owner.post(() -> create(false));
    }

    private void create(boolean replacement) {
        web = new WebView(this);
        web.getSettings().setJavaScriptEnabled(true);
        web.setWebViewClient(new WebViewClient() {
            @Override public void onPageStarted(WebView view, String url, android.graphics.Bitmap icon) {
                if ("about:blank".equals(url)) return;
                require(ORIGIN.equals(url), "unexpected document navigation");
                starts++;
                // Only this fixture's own navigations; see the class comment.
                require(starts <= (replacement ? 2 : 1), "unexpected navigation");
            }
            @Override public void onPageFinished(WebView view, String url) {
                if (!ORIGIN.equals(url)) return;
                view.evaluateJavascript("'real-provider-ready'", value -> {
                    require("\"real-provider-ready\"".equals(value), "new WebView cannot execute JS");
                    if (replacement) {
                        if (replacementChecked) return;
                        replacementChecked = true;
                        CookieManager.getInstance().setCookie(ORIGIN, "after=2; Path=/", accepted -> {
                            require(Boolean.TRUE.equals(accepted), "cookie service did not recover");
                            String cookies = CookieManager.getInstance().getCookie(ORIGIN);
                            require(cookies != null && cookies.contains("after=2"), "cookie read failed");
                            require(gone >= 1 && gone <= maxCallbacks() && starts == 2,
                                    "wrong callback or navigation count");
                            // Destroy the replacement first: its Destroy is queued on the
                            // WebView thread before the cookie operation below, so no
                            // visible WebView is left and only the hidden cookie service
                            // host can answer it.
                            web.destroy();
                            web = null;
                            CookieManager.getInstance().setCookie(ORIGIN, "hidden=3; Path=/", hiddenAccepted -> {
                                require(Boolean.TRUE.equals(hiddenAccepted), "hidden cookie service did not accept");
                                String hidden = CookieManager.getInstance().getCookie(ORIGIN);
                                require(hidden != null && hidden.contains("hidden=3"),
                                        "hidden cookie service read failed");
                                System.out.println("PASS WebView process fixture: " + getClassName()
                                        + " handled=true new-view-js hidden-cookie-service callbacks=" + gone);
                                runOnUiThread(() -> finish());
                                if (worker != null) worker.quitSafely();
                            });
                        });
                    } else if (!sent) {
                        sent = true;
                        System.out.println("WebView process fixture: crashing "
                                + (browser() ? "browser" : "renderer") + " background=" + background());
                        crashOwnView(view, browser() ? "Browser.crash" : "Page.crash");
                    }
                });
            }
            @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                require(!replacement, "process failure callback of the replacement WebView");
                gone++;
                System.out.println("WebView process fixture: onRenderProcessGone handled=" + handled()
                        + " background=" + background() + " callback=" + gone);
                // A handled failure is bounded: one callback for a renderer; a browser
                // exit may report its renderer too, before the view is destroyed. An
                // unhandled one ends the process, so its callbacks are not counted.
                if (handled()) require(gone <= maxCallbacks(), "too many process failure callbacks");
                if (handled()) {
                    view.destroy();
                    web = null;
                    // This is the application's explicit recovery, after returning true.
                    owner.post(() -> create(true));
                }
                return handled();
            }
        });
        Runnable load = () -> web.loadDataWithBaseURL(ORIGIN,
                "<html><body>local fixture</body></html>", "text/html", "UTF-8", null);
        if (replacement) {
            load.run();
        } else {
            // The constructor configured this app's private profile. Prime the real
            // hidden cookie service before navigating and killing that browser.
            CookieManager.getInstance().setCookie(ORIGIN, "before=1; Path=/", accepted -> {
                require(Boolean.TRUE.equals(accepted), "cookie service did not initialize");
                load.run();
            });
        }
    }

    private int maxCallbacks() { return browser() ? 2 : 1; }

    private String getClassName() { return getClass().getSimpleName(); }

    private static void require(boolean condition, String message) {
        if (!condition) {
            System.err.println("FAIL WebView process fixture: " + message);
            throw new AssertionError(message);
        }
    }

    private static void crashOwnView(WebView view, String command) {
        try {
            // Test-only reflection into the existing production host. No fixture switch
            // or new capability is exposed to ordinary applications.
            Field providerField = WebView.class.getDeclaredField("mProvider");
            providerField.setAccessible(true);
            Object provider = providerField.get(view);
            Field hostField = provider.getClass().getDeclaredField("mHost");
            hostField.setAccessible(true);
            Object host = hostField.get(provider);
            Method call = host.getClass().getDeclaredMethod("callDevTools",
                    String.class, String.class, long.class);
            call.setAccessible(true);
            call.invoke(host, command, "{}", 0L);
        } catch (ReflectiveOperationException failure) {
            throw new AssertionError("could not issue CDP crash to the fixture's own host", failure);
        }
    }
}
