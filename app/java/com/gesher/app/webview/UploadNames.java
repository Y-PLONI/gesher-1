// Copyright (C) 2026 The Gesher Authors; All rights reserved.
package com.gesher.app.webview;

import java.io.File;
import java.util.regex.Pattern;

/**
 * Names for the copies GesherWebViewProvider makes of content: uploads. WebView2 reads a path of
 * MAX_PATH (260) characters or more, without the \\?\ prefix, as a missing file: DOM.setFileInputFiles
 * succeeds and the page sees File.size == 0.
 */
final class UploadNames {
    /** The longest Windows path (UTF-16 units) a copy is given without the \\?\ prefix. */
    static final int MAX_PATH_CHARS = 250;
    private static final Pattern INVALID = Pattern.compile("[\\\\/:*?\"<>|\\u0000-\\u001f]");
    private UploadNames() {}

    /** The file's own name: the provider's display name, else the last segment of the Uri's path. */
    static String display(String displayName, String lastPathSegment) {
        String name = displayName != null && !displayName.isEmpty() ? displayName : lastPathSegment;
        if (name == null) return "";
        // Uri.getLastPathSegment() decodes %2F: a Gesher document ID is a whole guest path.
        return name.substring(Math.max(name.lastIndexOf('/'), name.lastIndexOf('\\')) + 1);
    }

    /** A Windows file name of at most {@code budget} UTF-16 units (8 at least), extension kept. */
    static String fit(String name, int budget) {
        budget = Math.max(budget, 8);
        String n = name == null ? "" : INVALID.matcher(name).replaceAll("_");
        int end = n.length();
        while (end > 0 && (n.charAt(end - 1) == '.' || n.charAt(end - 1) == ' ')) end--;
        n = n.substring(0, end);
        if (n.isEmpty() || n.equals(".") || n.equals("..")) n = "upload";
        if (n.length() <= budget) return n;
        int dot = n.lastIndexOf('.');
        String ext = dot > 0 && n.length() - dot <= 12 ? n.substring(dot) : "";
        int stem = Math.max(1, budget - ext.length());
        if (stem < n.length() && Character.isHighSurrogate(n.charAt(stem - 1))) stem--;
        return n.substring(0, Math.max(stem, 1)) + ext;
    }

    /** The path in the form every Windows API (and Chromium) opens, whatever its length. */
    static String longPath(String windowsPath) {
        if (windowsPath.length() < MAX_PATH_CHARS || windowsPath.startsWith("\\\\?\\")) return windowsPath;
        if (windowsPath.startsWith("\\\\")) return "\\\\?\\UNC\\" + windowsPath.substring(2);
        if (windowsPath.length() > 2 && windowsPath.charAt(1) == ':') return "\\\\?\\" + windowsPath;
        return windowsPath;
    }

    /** Deletes the copies (one directory each) not touched for {@code maxAgeMs}. */
    static void prune(File root, long maxAgeMs, long now) {
        File[] copies = root.listFiles();
        if (copies == null) return;
        for (File copy : copies) {
            if (now - copy.lastModified() < maxAgeMs) continue;
            File[] files = copy.listFiles();
            if (files != null) for (File f : files) f.delete();
            copy.delete();
        }
    }
}
