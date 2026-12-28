// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.TimeZone;
import java.util.zip.GZIPOutputStream;

/**
 * Pision: the logs of visionOS's last five starts, for a fault that shows once in many starts and is
 * looked at only later: the next start writes over ikernel.log and gpu-host.log. They go to
 * starts/ beside them, one directory a start, named by when that start's log was last written (UTC,
 * as in home-net.log).
 */
final class StartLogs {
    private StartLogs() {}

    static final int KEPT = 5;
    /** Of each log its begin, where a start that went wrong says so, and its end. */
    static final int BEGIN = 1 << 20, END = 1 << 20;
    private static final String[] LOGS = {"ikernel.log", "gpu-host.log"};

    /** Before anything of a new start writes a log. */
    static void keep(File home) throws IOException {
        long at = 0;
        for (String log : LOGS) at = Math.max(at, new File(home, log).lastModified());
        if (at == 0) return;  // the first start
        SimpleDateFormat utc = new SimpleDateFormat("yyyyMMdd'T'HHmmss'Z'", Locale.ROOT);
        utc.setTimeZone(TimeZone.getTimeZone("UTC"));
        File starts = new File(home, "starts"), to = new File(starts, utc.format(new Date(at)));
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException("no " + to);
        try {
            for (String log : LOGS) {
                File from = new File(home, log);
                if (from.length() > 0) copy(from, new File(to, log + ".gz"));
            }
        } finally {
            forget(starts);
        }
    }

    private static void copy(File from, File to) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(from, "r");
                OutputStream out = new GZIPOutputStream(new FileOutputStream(to))) {
            long length = in.length();
            if (length <= BEGIN + END) {
                part(in, out, length);
                return;
            }
            part(in, out, BEGIN);
            out.write(("\n[" + (length - BEGIN - END) + " bytes are left out]\n").getBytes(StandardCharsets.UTF_8));
            in.seek(length - END);
            part(in, out, END);
        }
    }

    private static void part(RandomAccessFile in, OutputStream out, long bytes) throws IOException {
        byte[] buffer = new byte[64 << 10];
        while (bytes > 0) {
            int n = in.read(buffer, 0, (int) Math.min(buffer.length, bytes));
            if (n < 0) return;
            out.write(buffer, 0, n);
            bytes -= n;
        }
    }

    /** All but the newest: the names sort by time. */
    private static void forget(File starts) {
        File[] all = starts.listFiles(File::isDirectory);
        if (all == null) return;
        Arrays.sort(all);
        for (int i = 0; i < all.length - KEPT; i++) {
            File[] files = all[i].listFiles();
            if (files != null) for (File file : files) file.delete();
            all[i].delete();
        }
    }
}
