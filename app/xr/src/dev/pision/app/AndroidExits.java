// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.TimeZone;

/**
 * Pision: why Android ended this app the last times, in android-exits.log: whether it was for memory
 * is said nowhere else once the log buffer has moved on. Beside it memory.log in visionOS's root
 * (kernel/vision_memory.h) has the minutes before.
 */
final class AndroidExits {
    private AndroidExits() {}

    private static final int KEPT = 16;

    static void write(Context c, File home) throws IOException {
        if (Build.VERSION.SDK_INT < 30) return;
        SimpleDateFormat utc = new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", Locale.ROOT);
        utc.setTimeZone(TimeZone.getTimeZone("UTC"));
        StringBuilder text = new StringBuilder();
        for (ApplicationExitInfo x : c.getSystemService(ActivityManager.class)
                .getHistoricalProcessExitReasons(c.getPackageName(), 0, KEPT)) {
            text.append(utc.format(new Date(x.getTimestamp()))).append(' ').append(x.getProcessName())
                    .append(x.getReason() == ApplicationExitInfo.REASON_LOW_MEMORY ? " LOW MEMORY" : "")
                    .append(" reason ").append(x.getReason()).append(", status ").append(x.getStatus())
                    .append(", importance ").append(x.getImportance()).append(", ")
                    .append(x.getRss() / 1024).append(" MiB in memory, ").append(x.getDescription()).append('\n');
        }
        Files.write(new File(home, "android-exits.log").toPath(), text.toString().getBytes(StandardCharsets.UTF_8));
    }
}
