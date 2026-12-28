// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.Manifest;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;

import java.util.List;

/**
 * Pision: visionOS ended because the headset ran out of memory, and with it this app: it is gone
 * without a word, and whoever wears the headset sees PICO's home. So it is said, in two places:
 * at once by a notification that starts visionOS again (Android starts BackgroundService once more
 * after such an end), and on the next start in place of the usual line.
 */
final class VisionEnded {
    private VisionEnded() {}

    private static final String CHANNEL = "vision-ended";
    private static final int NOTIFICATION = 41;
    /** A start later than this is not about that end any more. */
    static final long RECENT_MS = 60 * 60_000;
    /** In a process older than this visionOS starts again for another reason, such as a new setting. */
    static final long FRESH_MS = 2 * 60_000;

    static boolean recent(int reason, long ended, long now) {
        return reason == ApplicationExitInfo.REASON_LOW_MEMORY && ended <= now && now - ended <= RECENT_MS;
    }

    /** Whether this app's last process ended for lack of memory, a short time ago. */
    private static boolean forMemory(Context c) {
        if (Build.VERSION.SDK_INT < 30) return false;
        try {
            List<ApplicationExitInfo> all = c.getSystemService(ActivityManager.class)
                    .getHistoricalProcessExitReasons(c.getPackageName(), 0, 4);
            for (ApplicationExitInfo x : all)  // the latest first; others are the app's helpers
                if (c.getPackageName().equals(x.getProcessName()))
                    return recent(x.getReason(), x.getTimestamp(), System.currentTimeMillis());
        } catch (RuntimeException e) {
            Log.w("iDroid", "why Android ended the app is not known", e);
        }
        return false;
    }

    /** The line below the sign as visionOS starts. The first start after an installation or an update takes minutes. */
    static int bootLine(Context c) {
        boolean fresh = SystemClock.elapsedRealtime() - Process.getStartElapsedRealtime() < FRESH_MS;
        if (fresh && forMemory(c)) return R.string.vision_boot_after_memory;
        return VisionMode.startedSinceUpdate(c) ? R.string.vision_boot : R.string.vision_boot_detail;
    }

    /** BackgroundService's, started again by Android: this process is new, and no visionOS runs in it. */
    static void tell(Context c) {
        if (!forMemory(c)) return;
        Log.w("iDroid", "Android ended visionOS for lack of memory");
        if (Build.VERSION.SDK_INT >= 33 && c.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) return;
        NotificationManager nm = c.getSystemService(NotificationManager.class);
        nm.createNotificationChannel(new NotificationChannel(CHANNEL, c.getString(R.string.vision_ended_channel),
                NotificationManager.IMPORTANCE_HIGH));
        String detail = c.getString(R.string.vision_ended_detail);
        PendingIntent again = PendingIntent.getActivity(c, NOTIFICATION, new Intent(c, XrActivity.class)
                .setAction(Intent.ACTION_MAIN).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK), PendingIntent.FLAG_IMMUTABLE);
        nm.notify(NOTIFICATION, new Notification.Builder(c, CHANNEL)
                .setSmallIcon(R.drawable.ic_launcher_monochrome)
                .setContentTitle(c.getString(R.string.vision_ended))
                .setContentText(detail)
                .setStyle(new Notification.BigTextStyle().bigText(detail))
                .setAutoCancel(true)
                .setContentIntent(again)
                .build());
    }

    /** visionOS starts: what was said of the last one is over. */
    static void over(Context c) {
        c.getSystemService(NotificationManager.class).cancel(NOTIFICATION);
    }
}
