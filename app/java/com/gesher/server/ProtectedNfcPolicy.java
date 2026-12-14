/*
 * Copyright (C) 2026 The Gesher Authors
 * SPDX-License-Identifier: Apache-2.0
 */
package com.gesher.server;

import android.Manifest;
import android.content.pm.PackageManager;

import java.util.HashMap;
import java.util.Map;
import java.util.UUID;

/**
 * Admission of a broker-authenticated NFC reader-mode session
 * (docs/decisions/0099-nfc-reader-mode-over-pcsc.md). binderd supplies the uid and the
 * installation of the authenticated app process; the session may start, and continues,
 * only while that installation is current, holds android.permission.NFC and owns the top
 * resumed activity in the foreground Windows process, as Android's NFC service polls only
 * for the resumed activity that enabled reader mode. A refused check ends the session; the
 * desktop host then releases the card.
 */
final class ProtectedNfcPolicy {
    private final PackageManagerService mPm;
    private final ActivityTaskManagerService mAtm;
    // Only the private capture server thread reads and writes these sessions.
    private final Map<Long, ApkPackage> mSessions = new HashMap<>();

    ProtectedNfcPolicy(PackageManagerService pm, ActivityTaskManagerService atm) {
        mPm = pm;
        mAtm = atm;
    }

    /** Whether {@code kind} is one of the NFC policy questions. */
    static boolean handles(int kind) {
        return kind == Zygote.CapturePolicy.NFC_START || kind == Zygote.CapturePolicy.NFC_CHECK
                || kind == Zygote.CapturePolicy.NFC_FINISH;
    }

    boolean allowed(int uid, int kind, long high, long low, long session) {
        if (kind == Zygote.CapturePolicy.NFC_START) {
            if (session == 0 || mSessions.containsKey(session)) return false;
            String installation = new UUID(high, low).toString();
            for (ApkPackage pkg : mPm.packages()) {
                if (pkg.uid() != uid || !installation.equals(pkg.enabledStateOwner())) continue;
                if (!current(pkg, uid)) return false;
                mSessions.put(session, pkg);
                return true;
            }
            return false;
        }
        ApkPackage pkg = mSessions.get(session);
        if (pkg == null || pkg.uid() != uid) return false;
        if (kind == Zygote.CapturePolicy.NFC_CHECK && current(pkg, uid)) return true;
        mSessions.remove(session);
        return kind == Zygote.CapturePolicy.NFC_FINISH;
    }

    /** The capture policy channel closed: every session ends. */
    void reset() {
        mSessions.clear();
    }

    private boolean current(ApkPackage pkg, int uid) {
        return mPm.get(pkg.packageName) == pkg && !mPm.isRemovalPending(pkg.packageName)
                && mPm.checkUidPermission(Manifest.permission.NFC, uid)
                        == PackageManager.PERMISSION_GRANTED
                && mAtm.topResumedUid() == uid
                && mAtm.ownsForegroundProcess(uid, WindowsHost.foregroundProcess());
    }
}
