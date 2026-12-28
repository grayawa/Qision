// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.concurrent.TimeUnit;

/**
 * Pision: visionOS's GPU pipelines, made before it starts wherever the driver has none of them: after an
 * installation and after an update of the GPU's part. Made while visionOS runs, a single one can hold the
 * picture up for many seconds, and wakeboardd takes a picture that long away for a fault.
 *
 * What to make: after an update what gpu-host kept of earlier starts (ShaderPrecompile); after an
 * installation what the list in this package names, whose shaders fwprep takes out of the user's own
 * root (tools/fwprep/pipelines.go). Who makes them: a gpu-host of its own that no guest uses, on all
 * CPUs but one. Once it exits, visionOS gets its own host
 * and makes at first use what is missing.
 */
final class PipelinesAhead {
    private static final String TAG = "PisionXR", LIST = "pipelines/vision.txt";
    /** In gpu-host's directory: the pipelines are still to be made. It outlives an app that ends meanwhile. */
    private static final String DUE = "ahead-due";
    /** Restart a fallen host. A pipeline interrupted twice is left out until the GPU cache key changes. */
    static final int HOSTS = 4;
    static final long LIMIT_MS = 15 * 60_000, STILL_MS = 3 * 60_000;

    interface Host {
        Process start() throws IOException;
    }

    private PipelinesAhead() {}

    /** False if the helper is still running and Gpu.start must not launch another host. */
    static boolean make(Context c, File home, File gpu, Host host) throws InterruptedException {
        File dir = ShaderPrecompile.dir(gpu), due = new File(gpu, DUE), force = new File(dir, "force");
        try {
            if (force.exists()) due.createNewFile();  // the driver's cache was emptied (Gpu.updateCaches)
            if (!due.exists()) return true;
            long begun = System.nanoTime();
            fill(c, home, gpu, dir);
            boolean made = false;
            for (int i = 0; i < HOSTS && !made; ++i) {
                long left = LIMIT_MS - TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - begun);
                if (left <= 0) break;
                Files.deleteIfExists(new File(dir, "progress").toPath());
                Files.write(force.toPath(), "alone".getBytes(StandardCharsets.US_ASCII));
                Process p = host.start();
                boolean stopped;
                try {
                    made = await(p, dir, left);
                } finally {
                    stopped = stop(p);
                }
                if (!stopped) return false;  // keep ahead-due even if the last progress said done
                if (!made && p.exitValue() == 0) break;  // it did not fall: time was up
            }
            Log.i(TAG, "pipelines made ahead: " + (made ? "all" : "not all") + ", in "
                    + TimeUnit.NANOSECONDS.toSeconds(System.nanoTime() - begun) + " s");
            // What is left is made beside visionOS, one at a time, as Gpu.updateCaches asked.
            if (made) Files.deleteIfExists(force.toPath());
            else ShaderPrecompile.start(dir);
            Files.deleteIfExists(due.toPath());
        } catch (IOException e) {
            Log.w(TAG, "the pipelines are not made ahead", e);
        }
        return true;
    }

    static boolean stop(Process p) throws InterruptedException {
        // SIGTERM first: gpu-host then writes the driver's cache once more.
        p.destroy();
        return p.waitFor(10, TimeUnit.SECONDS) || p.destroyForcibly().waitFor(3, TimeUnit.SECONDS);
    }

    /** Adds what the package's list names to what gpu-host kept. */
    private static void fill(Context c, File home, File gpu, File dir) throws InterruptedException {
        File list = new File(gpu, "pipelines.txt");
        try (InputStream in = c.getAssets().open(LIST)) {
            Files.copy(in, list.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            return;  // a package without a list
        }
        try {
            Process p = new ProcessBuilder(c.getApplicationInfo().nativeLibraryDir + "/libfwprep.so", "pipelines",
                    "-root", new File(home, "root").getPath(), "-list", list.getPath(), "-out", dir.getPath())
                    .directory(home).redirectErrorStream(true)
                    .redirectOutput(new File(gpu, "pipelines.log")).start();
            if (!p.waitFor(2, TimeUnit.MINUTES)) p.destroyForcibly();
            else if (p.exitValue() != 0) Log.w(TAG, "the list of pipelines was not taken (gpu/pipelines.log)");
        } catch (IOException e) {
            Log.w(TAG, "the list of pipelines was not taken", e);
        }
    }

    /** Whether the host made them all, within `left` ms and with no longer standstill than STILL_MS. */
    private static boolean await(Process p, File dir, long left) throws InterruptedException {
        long now = System.nanoTime(), end = now + TimeUnit.MILLISECONDS.toNanos(left), moved = now;
        int last = -1;
        while (!p.waitFor(500, TimeUnit.MILLISECONDS)) {
            now = System.nanoTime();
            int[] at = progress(read(new File(dir, "progress")));
            if (at != null && at[0] != last) {
                last = at[0];
                moved = now;
            }
            if (at != null && at[2] != 0) return true;
            if (now > end || now - moved > TimeUnit.MILLISECONDS.toNanos(STILL_MS)) return false;
        }
        return false;
    }

    private static String read(File f) {
        try {
            return new String(Files.readAllBytes(f.toPath()), StandardCharsets.US_ASCII);
        } catch (IOException e) {
            return "";
        }
    }

    /** {done, total, 1 if that is all} of gpu-host's "STATE DONE TOTAL SKIPPED", or null before it began. */
    static int[] progress(String text) {
        String[] w = text.trim().split(" ");
        if (w.length != 4 || w[0].equals("idle")) return null;
        try {
            int done = Integer.parseInt(w[1]), total = Integer.parseInt(w[2]);
            return new int[] {done, total, w[0].equals("done") ? 1 : 0};
        } catch (NumberFormatException e) {
            return null;
        }
    }
}
