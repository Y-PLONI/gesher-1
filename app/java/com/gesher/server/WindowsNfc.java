/*
 * Copyright (C) 2026 The Gesher Authors
 * SPDX-License-Identifier: Apache-2.0
 */
package com.gesher.server;

import android.nfc.NfcHost;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * The PC's contactless PC/SC readers for Android's NFC reader mode
 * (docs/decisions/0099-nfc-reader-mode-over-pcsc.md); the natives are
 * compat/devices/nfc/nfc_jni.cc.
 *
 * <p>A reader counts as the PC's NFC reader only when the user marked it so
 * ({@code gesher-app nfc-readers}, the {@code nfc-readers} setting) or its PC/SC name
 * says it is contactless; a contact slot, or a laptop interface whose name misleads and
 * is not marked, is not counted, whatever card lies on it. In an AppContainer the
 * process does not call PC/SC: its sessions go through the broker, whose host applies
 * the markings the authority gives it.
 *
 * @hide
 */
public final class WindowsNfc {
    private static final String MARKINGS_ENV = "GESHER_NFC_READERS";
    private static final int MAX_MARKINGS = 4096;  // nfc_session.h's kMaxMarkingsText

    private WindowsNfc() {
    }

    /** The production backend of {@link android.nfc.NfcAdapter}. */
    public static final NfcHost.Backend BACKEND = new NfcHost.Backend() {
        @Override
        public boolean enabled() {
            return WindowsNfc.enabled();
        }

        @Override
        public NfcHost.Session open(int flags, int[] status) {
            return NativeSession.open(flags, status);
        }
    };

    /**
     * The user's reader markings: {@code GESHER_NFC_READERS} (the desktop runtime sets it
     * from the setting), else the protected runtime's desktop resources snapshot. Empty
     * when the user marked none.
     */
    public static String markings() {
        String value = System.getenv(MARKINGS_ENV);
        if (value != null && !value.isEmpty()) return value.length() <= MAX_MARKINGS ? value : "";
        String desktop = System.getenv("GESHER_DESKTOP_RESOURCES");
        if (desktop == null || desktop.isEmpty()) return "";
        try (var input = java.nio.file.Files.newInputStream(
                java.nio.file.Path.of(desktop, "nfc-readers"),
                java.nio.file.LinkOption.NOFOLLOW_LINKS)) {
            byte[] bytes = input.readNBytes(MAX_MARKINGS + 1);
            return bytes.length <= MAX_MARKINGS ? new String(bytes, StandardCharsets.UTF_8) : "";
        } catch (java.io.IOException | RuntimeException unavailable) {
            return "";
        }
    }

    /**
     * The readers counted as the PC's NFC readers now; null when the Smart Card service
     * cannot be asked from this process (stopped, or an AppContainer), empty when it
     * reports none. Never connects to a card.
     */
    public static List<String> readers() {
        try {
            String[] names = nativeReaders(markings());
            if (names == null) return null;
            List<String> list = new ArrayList<>();
            Collections.addAll(list, names);
            return Collections.unmodifiableList(list);
        } catch (UnsatisfiedLinkError e) {
            return null;  // Not Gesher's runtime: no readers.
        }
    }

    /** Whether this process's sessions go through the broker (an AppContainer app). */
    public static boolean brokered() {
        try {
            return nativeBrokered();
        } catch (UnsatisfiedLinkError e) {
            return false;
        }
    }

    /**
     * NfcAdapter.isEnabled: a reader counted as NFC is present now. An AppContainer app
     * cannot ask the Smart Card service; there the adapter's existence (the reader the
     * system server found at the device's start) is all it knows.
     */
    static boolean enabled() {
        if (brokered()) return true;
        List<String> found = readers();
        return found != null && !found.isEmpty();
    }

    /** A reader-mode session over the natives; every call is serialized. */
    static final class NativeSession implements NfcHost.Session {
        private long mHandle;

        private NativeSession(long handle) {
            mHandle = handle;
        }

        static NativeSession open(int flags, int[] status) {
            try {
                long handle = nativeOpen(markings(), flags, status);
                return handle == 0 ? null : new NativeSession(handle);
            } catch (UnsatisfiedLinkError e) {
                if (status != null && status.length > 0) status[0] = NfcHost.BROKER_LOST;
                return null;
            }
        }

        @Override
        public synchronized int next(int timeoutMs, long[] found, Object[] bytes) {
            return mHandle == 0 ? NfcHost.BROKER_LOST : nativeNext(mHandle, timeoutMs, found, bytes);
        }

        @Override
        public synchronized byte[] transceive(long serial, byte[] command, int[] status) {
            if (mHandle == 0) {
                status[0] = NfcHost.REMOVED_CARD;
                return null;
            }
            return nativeTransceive(mHandle, serial, command, status);
        }

        @Override
        public synchronized int present(long serial) {
            return mHandle == 0 ? NfcHost.REMOVED_CARD : nativePresent(mHandle, serial);
        }

        @Override
        public synchronized void release(long serial) {
            if (mHandle != 0) nativeRelease(mHandle, serial);
        }

        @Override
        public synchronized void close() {
            if (mHandle != 0) nativeClose(mHandle);
            mHandle = 0;
        }
    }

    private static native String[] nativeReaders(String markings);
    private static native long nativeOpen(String markings, int flags, int[] status);
    private static native int nativeNext(long session, int timeoutMs, long[] found, Object[] bytes);
    private static native byte[] nativeTransceive(long session, long serial, byte[] command,
            int[] status);
    private static native int nativePresent(long session, long serial);
    private static native void nativeRelease(long session, long serial);
    private static native void nativeClose(long session);
    private static native boolean nativeBrokered();
}
