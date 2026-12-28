// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.net.Uri;
import android.os.SystemClock;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.List;

/**
 * Pision: takes the files the wearer picks to the installer in visionOS, and calls it. Copying is done by upstream's one
 * worker (Installer), so that visionOS is not deleted meanwhile.
 *
 * The installer is called only while visionOS shows its Home View: whatever was left for it, its start is not slower for
 * it and cannot fail because of it. XrActivity calls it when the Home View comes, the page when something new was left.
 */
final class VisionInstall {
    private static final String TAG = "PisionApps";
    private static final String SOCKET = "root/private/var/run/pision-installd.sock";
    /** The Home View has been up for this long: what comes with it has had its turn. */
    static final long SETTLED_MS = 5000;
    private static boolean recovered;

    private VisionInstall() { }

    static VisionApps apps(Context c) {
        return new VisionApps(Device.VISION.home(c));
    }

    /** Once in the app's process, before anything new: what an earlier one did not finish copying is cleared away. */
    static synchronized void recover(VisionApps apps) {
        if (recovered) return;
        recovered = true;
        try {
            if (apps.hasRoot()) apps.jobs.recover();
        } catch (IOException e) {
            Log.w(TAG, "cannot clear up earlier jobs", e);
        }
    }

    /** Off the main thread, as everything below. The permission to read the files may end with the page: all are opened first. */
    static void add(Context app, List<Uri> files) {
        VisionApps apps = apps(app);
        if (!apps.hasRoot()) return;
        recover(apps);
        for (Uri u : files) {
            String name = Installer.displayName(app, u);
            InstallJobs.Job job = new InstallJobs.Job(InstallJobs.newId(), name != null ? name : String.valueOf(u.getLastPathSegment()));
            try {
                apps.jobs.save(job, "queued", "");
                if (name != null && !InstallJobs.packageName(name)) {
                    apps.failed(job, app.getString(R.string.apps_not_ipa, name));
                    continue;
                }
                AssetFileDescriptor file = open(app, u);
                if (file == null) apps.failed(job, app.getString(R.string.apps_unreadable));
                else Installer.enqueue(() -> copy(app, apps, job, file));
            } catch (IOException e) {
                Log.e(TAG, "cannot note a job", e);
            }
        }
    }

    private static AssetFileDescriptor open(Context app, Uri u) {
        try {
            return app.getContentResolver().openAssetFileDescriptor(u, "r");
        } catch (IOException | RuntimeException e) {  // a provider may throw anything
            Log.w(TAG, "cannot open the file", e);
            return null;
        }
    }

    private static void copy(Context app, VisionApps apps, InstallJobs.Job job, AssetFileDescriptor file) {
        try (AssetFileDescriptor open = file) {
            if (!apps.hasRoot()) return;
            long size = open.getLength();  // or unknown, -1
            String total = size > 0 ? Long.toString(size) : "";
            apps.jobs.save(job, "unpacking", total);
            long[] last = {SystemClock.elapsedRealtime()};
            String why;
            try (InputStream in = open.createInputStream()) {
                apps.leave(job, in, size, bytes -> {
                    long now = SystemClock.elapsedRealtime();
                    if (now - last[0] < 350) return;
                    last[0] = now;
                    try {
                        apps.jobs.save(job, "unpacking", total);
                    } catch (IOException e) {
                        Log.w(TAG, "cannot note the progress", e);
                    }
                });
                call(app);
                return;
            } catch (VisionApps.NoRoom e) {
                why = app.getString(R.string.apps_no_room, Setup.bytes(e.needed), Setup.bytes(e.free));
            } catch (IOException | RuntimeException e) {
                Log.w(TAG, "cannot copy the file", e);
                why = app.getString(R.string.apps_unreadable);
            }
            apps.failed(job, why);
        } catch (IOException e) {
            Log.e(TAG, "cannot note a job", e);
        }
    }

    static void remove(Context app, VisionApps.App which) {
        VisionApps apps = apps(app);
        if (!apps.hasRoot()) return;
        recover(apps);
        InstallJobs.Job job = new InstallJobs.Job(InstallJobs.newId(), which.name);
        try {
            apps.leaveRemoval(job, which.ident);
            call(app);
        } catch (IOException e) {
            Log.e(TAG, "cannot leave the removal", e);
            try {
                apps.failed(job, app.getString(R.string.apps_why_left_over));
            } catch (IOException again) {
                Log.e(TAG, "cannot note a job", again);
            }
        }
    }

    /** Pision's own entry on the Home View, where this APK has one (scripts/build-vision-apps.sh). */
    private static synchronized void leaveEntry(Context app) {
        VisionApps apps = apps(app);
        if (!apps.hasRoot()) return;
        try (InputStream version = app.getAssets().open("apps-xros/version")) {
            byte[] name = new byte[64];
            int n = version.read(name);
            String wanted = n <= 0 ? "" : new String(name, 0, n, java.nio.charset.StandardCharsets.UTF_8).trim();
            if (wanted.isEmpty() || !apps.wantsEntry(wanted)) return;
            try (InputStream in = app.getAssets().open("apps-xros/PisionApps.ipa")) {
                apps.leaveEntry(wanted, in);
            }
            Log.i(TAG, "the Home View gets Pision's own entry, " + wanted);
        } catch (IOException e) {
            Log.w(TAG, "no entry for the Home View: " + e.getMessage());
        }
    }

    /** Has launchd start the installer, or the one that runs look again. Without a visionOS that shows, nothing. */
    static void call(Context app) {
        if (!HomeReady.isSince(app, SETTLED_MS)) return;
        String path = new File(Device.VISION.home(app), SOCKET).getPath();
        try (LocalSocket s = new LocalSocket()) {
            s.connect(new LocalSocketAddress(path, LocalSocketAddress.Namespace.FILESYSTEM));
            Log.i(TAG, "the installer is called");
        } catch (IOException e) {
            Log.i(TAG, "no installer listens: " + e.getMessage());  // visionOS has ended
        }
    }

    /** How long the installer may take to put an interrupted entry back, before the next try is left for the next start. */
    private static final long CLEARED_MS = 60_000;

    /** XrActivity's: the Home View has been up for a while. */
    static void homeIsUp(Context app) {
        new Thread(() -> {
            VisionApps apps = apps(app);
            boolean interrupted = apps.hasRoot() && apps.entryUnderWay();
            leaveEntry(app);
            if (!apps.unfinished()) return;
            call(app);
            // Pision was closed while its entry was installed: that is put back first, and then the entry is tried again.
            for (long end = SystemClock.elapsedRealtime() + CLEARED_MS; interrupted && SystemClock.elapsedRealtime() < end; ) {
                SystemClock.sleep(2000);
                if (apps.entryUnderWay()) continue;
                leaveEntry(app);
                if (apps.left()) call(app);
                return;
            }
        }, "apps-left").start();
    }
}
