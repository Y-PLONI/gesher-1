// Copyright (C) 2026 The Gesher Authors; All rights reserved.
package com.gesher.app.webview;

import java.io.File;
import java.nio.file.Files;

/** The upload copy's name keeps its Windows path under MAX_PATH; pure Java, no Android. */
public final class UploadNamesTest {
    static int checks;
    static void check(boolean value, String message) { checks++; if (!value) throw new AssertionError(message); }
    public static void main(String[] args) throws Exception {
        // The reported failure: a protected private root (222 chars up to the copy's directory)
        // plus the old name, the whole guest path of the document with '/' replaced by '_'.
        String dir = "C:\\ProgramData\\Gesher Protected Android\\" + "S".repeat(45) + "\\desktop-" + "0".repeat(64)
                + "\\data\\data\\com.pcentra.ravkavonlinemobile\\cache\\webview-uploads\\";
        check(dir.length() == 222, "fixture length " + dir.length());
        String last = "/mnt/c/Users/user/Desktop/\u05EA\u05E2\u05D5\u05D3\u05EA \u05D6\u05D4\u05D5\u05EA.pdf";
        String old = last.replaceAll("[\\\\/:*?\"<>|]", "_");
        check((dir + old).length() >= 260, "the old name overflowed MAX_PATH: " + (dir + old).length());

        String shown = UploadNames.display(null, last);
        check(shown.equals("\u05EA\u05E2\u05D5\u05D3\u05EA \u05D6\u05D4\u05D5\u05EA.pdf"), "name without the guest path");
        check(UploadNames.display("a.pdf", last).equals("a.pdf"), "display name wins");
        String fitted = UploadNames.fit(shown, UploadNames.MAX_PATH_CHARS - dir.length() - 1);
        check(fitted.equals(shown) && (dir + "9\\" + fitted).length() < UploadNames.MAX_PATH_CHARS, "fits as it is");

        String longName = "\u05D0".repeat(300) + ".pdf";
        String cut = UploadNames.fit(longName, 27);
        check(cut.length() == 27 && cut.endsWith(".pdf"), "a long name is cut before its extension");
        String emoji = "\uD83D\uDE00".repeat(40) + ".pdf";
        String cutEmoji = UploadNames.fit(emoji, 11);
        check(cutEmoji.endsWith(".pdf") && !Character.isHighSurrogate(cutEmoji.charAt(cutEmoji.length() - 5)),
                "no split surrogate pair");
        check(UploadNames.fit("a:b*c?.txt", 50).equals("a_b_c_.txt"), "invalid characters");
        check(UploadNames.fit("..", 50).equals("upload") && UploadNames.fit(null, 50).equals("upload"), "empty names");
        check(UploadNames.fit("x".repeat(100), 3).length() == 8, "the minimum budget");

        String p = "C:\\" + "d\\".repeat(130) + "f.pdf";
        check(UploadNames.longPath(p).equals("\\\\?\\" + p), "long drive path");
        check(UploadNames.longPath("C:\\a\\b.pdf").equals("C:\\a\\b.pdf"), "short path as it is");
        check(UploadNames.longPath("\\\\srv\\sh\\" + "d\\".repeat(130)).startsWith("\\\\?\\UNC\\srv\\sh\\"), "long UNC path");

        File root = Files.createTempDirectory("uploads").toFile();
        File fresh = new File(root, "1"), stale = new File(root, "2");
        fresh.mkdir(); stale.mkdir();
        new File(fresh, "a.pdf").createNewFile(); new File(stale, "b.pdf").createNewFile();
        stale.setLastModified(1000);
        UploadNames.prune(root, 3_600_000L, System.currentTimeMillis());
        check(fresh.isDirectory() && !stale.exists(), "only stale copies are pruned");
        new File(fresh, "a.pdf").delete(); fresh.delete(); root.delete();
        System.out.println("UploadNamesTest: " + checks + " checks passed");
    }
}
