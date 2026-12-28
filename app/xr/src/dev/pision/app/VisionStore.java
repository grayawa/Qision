// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

/**
 * Pision: which version of the app put visionOS into its root, and which one started it last. It lies in the root, so
 * that it goes with it. The other marks there say what is done, each for itself; this one lets a later version
 * recognise what an earlier one left that has no mark (docs/vision/what-stays.md).
 *
 * Lines of a word and its values: "installed CODE NAME BUILD" and "started CODE NAME". A root without the first is
 * from before 0.1.0. Lines with other words are a later version's, and stay.
 */
final class VisionStore {
    private static final String FILE = "System/Library/Caches/idroid/pision-versions";
    static final String INSTALLED = "installed", STARTED = "started";

    private VisionStore() {}

    /** What the line says, or null: there is none. */
    static String read(File root, String word) {
        for (String line : lines(root)) if (line.startsWith(word + " ")) return line.substring(word.length() + 1);
        return null;
    }

    /** Whether it was another value; then it is written, with the other lines as they are. */
    static boolean write(File root, String word, String value) throws IOException {
        if (value.equals(read(root, word))) return false;
        List<String> lines = lines(root);
        lines.removeIf(line -> line.startsWith(word + " "));
        lines.add(word + " " + value);
        File f = new File(root, FILE), part = new File(root, FILE + ".part");
        Files.createDirectories(f.getParentFile().toPath());
        Files.write(part.toPath(), (String.join("\n", lines) + "\n").getBytes(StandardCharsets.UTF_8));
        Files.move(part.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        return true;
    }

    private static List<String> lines(File root) {
        List<String> lines = new ArrayList<>();
        try {
            for (String line : new String(Files.readAllBytes(new File(root, FILE).toPath()), StandardCharsets.UTF_8).split("\n"))
                if (!line.isEmpty()) lines.add(line);
        } catch (IOException e) {
            // A root from before 0.1.0.
        }
        return lines;
    }

    /** FirmwareInstall's: a new root is in its place. */
    static void installed(Context c, File root, String build) {
        note(c, root, INSTALLED, " " + build);
    }

    /** Kernel.boot's: the root is prepared, and visionOS is about to start. */
    static void starting(Context c, File root) {
        String was = read(root, STARTED);
        if (note(c, root, STARTED, "") && was != null) Log.i("iDroid", "visionOS was last started by Pision " + was);
    }

    @SuppressWarnings("deprecation")  // getLongVersionCode requires API 28
    private static boolean note(Context c, File root, String word, String more) {
        try {
            PackageInfo us = c.getPackageManager().getPackageInfo(c.getPackageName(), 0);
            return write(root, word, us.versionCode + " " + us.versionName + more);
        } catch (IOException | PackageManager.NameNotFoundException e) {
            Log.w("iDroid", "the version of Pision is not noted in visionOS's root", e);
            return false;
        }
    }
}
