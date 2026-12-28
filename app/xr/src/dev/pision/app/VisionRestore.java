// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

/**
 * Pision: visionOS starts with its Home View alone. SurfBoard writes the open apps down in one file and opens them
 * again some 20 s into the next start, when memory is lowest: one window of Safari was enough for the start to run
 * out (docs/vision/memory.md). So that file goes before each start. What an app remembers itself, such as
 * Safari's windows and tabs, is not in it and is there when the app is opened.
 */
final class VisionRestore {
    private VisionRestore() {}

    /** A file of this name beside the root: the apps come back after a proper end. */
    private static final String KEEP = "vision-keep-apps";
    /** Beside the root from each start until the app ends visionOS itself: whatever leaves it is no proper end. */
    private static final String MARK = "vision-running";
    static final String APPS =
            "root/private/var/mobile/Library/Application Support/com.apple.SurfBoard/WindowRestorationArchive.bin";

    /** visionOS is about to start, and none runs. */
    static void starting(File home) {
        try {
            if (prepare(home)) Log.i("iDroid", "visionOS opens no app of its last run again");
        } catch (IOException e) {
            Log.w("iDroid", "visionOS may open the apps of its last run again", e);
        }
    }

    /** Marks the start. Whether there was a list of apps, and it went. */
    static boolean prepare(File home) throws IOException {
        File mark = new File(home, MARK);
        boolean proper = mark.createNewFile();  // false: the last visionOS left it
        if (proper && new File(home, KEEP).isFile()) return false;
        return Files.deleteIfExists(new File(home, APPS).toPath());
    }

    /** The app ends visionOS itself. */
    static void ended(File home) {
        if (home != null) new File(home, MARK).delete();
    }
}
