// Copyright (C) 2026 The Gesher Authors
// SPDX-License-Identifier: Apache-2.0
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

/** Isolated APK fixture: crashes only its own WebView through the real CDP host. */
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
                require(starts <= (replacement ? 2 : 1), "unexpected automatic navigation");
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
                            require(gone == 1 && starts == 2, "wrong event or navigation count");
                            System.out.println("PASS WebView process fixture: " + getClassName()
                                    + " handled=true new-view-js cookie-service no-auto-navigation");
                            web.destroy();
                            web = null;
                            runOnUiThread(() -> finish());
                            if (worker != null) worker.quitSafely();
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
                gone++;
                require(gone == 1, "duplicate process failure callback");
                System.out.println("WebView process fixture: onRenderProcessGone handled=" + handled()
                        + " background=" + background());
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
