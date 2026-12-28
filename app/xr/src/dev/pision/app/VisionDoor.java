// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.app.Activity;
import android.content.Intent;
import android.os.FileObserver;
import android.util.Log;

import java.io.File;

/**
 * Pision: "Pision Apps" on visionOS's Home View (guest/vision/apps) asks for the page of the same name
 * (VisionAppsActivity) by a file in a folder of the root. It is taken away, which is the answer, and the page opens: PICO
 * shows it in front of visionOS.
 * Watched only while visionOS shows its Home View, by XrActivity.
 */
final class VisionDoor {
    private static final String FOLDER = "root/private/var/mobile/Media/PisionApps", ASK = "open";
    private final Activity from;
    private FileObserver watch;

    VisionDoor(Activity from) {
        this.from = from;
    }

    @SuppressWarnings("deprecation")  // FileObserver(File, int) requires API 29
    void open() {
        if (watch != null) return;
        File folder = new File(Device.VISION.home(from), FOLDER), ask = new File(folder, ASK);
        if (!folder.isDirectory() && !folder.mkdirs()) {
            Log.w("PisionApps", "no folder for visionOS's page");
            return;
        }
        ask.delete();  // an earlier visionOS's: nobody waits for it
        watch = new FileObserver(folder.getPath(), FileObserver.MOVED_TO) {
            @Override
            public void onEvent(int event, String name) {
                if (ASK.equals(name) && ask.delete()) from.runOnUiThread(VisionDoor.this::page);
            }
        };
        watch.startWatching();
    }

    void close() {
        if (watch != null) watch.stopWatching();
        watch = null;
    }

    private void page() {
        if (watch == null || from.isFinishing()) return;
        from.startActivity(new Intent(from, VisionAppsActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
    }
}
