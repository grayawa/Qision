// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.zip.GZIPInputStream;

/** The logs of visionOS's last starts (app/xr's StartLogs): which are kept, and how much of each. */
public class StartLogsTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static byte[] unpacked(File file) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (InputStream in = new GZIPInputStream(new FileInputStream(file))) {
            byte[] buffer = new byte[8192];
            for (int n; (n = in.read(buffer)) > 0; ) out.write(buffer, 0, n);
        }
        return out.toByteArray();
    }

    /** The names in an archive of LogShare's, each with a space behind it. */
    private static String shared(File starts, long room) throws IOException {
        ByteArrayOutputStream zip = new ByteArrayOutputStream();
        try (java.util.zip.ZipOutputStream out = new java.util.zip.ZipOutputStream(zip)) {
            LogShare.starts(out, starts, room);
        }
        StringBuilder names = new StringBuilder();
        try (java.util.zip.ZipInputStream in = new java.util.zip.ZipInputStream(new java.io.ByteArrayInputStream(zip.toByteArray()))) {
            for (java.util.zip.ZipEntry e; (e = in.getNextEntry()) != null; ) names.append(e.getName()).append(' ');
        }
        return names.toString();
    }

    public static void main(String[] args) throws Exception {
        File home = Files.createTempDirectory("starts").toFile(), starts = new File(home, "starts");
        StartLogs.keep(home);
        check(!starts.exists(), "nothing before the first start");

        File kernel = new File(home, "ikernel.log"), gpu = new File(home, "gpu-host.log");
        long second = 1_800_000_000_000L;
        for (int i = 0; i < 7; i++) {
            Files.write(kernel.toPath(), new byte[] {(byte) i});
            check(kernel.setLastModified(second + i * 60_000L), "a time");
            StartLogs.keep(home);
        }
        String[] names = starts.list();
        Arrays.sort(names);
        check(names.length == StartLogs.KEPT, "five are kept, not " + names.length);
        check(names[4].equals("20270115T080600Z"), "named by the time, not " + names[4]);
        File newest = new File(starts, names[4]);
        check(unpacked(new File(newest, "ikernel.log.gz"))[0] == 6, "the newest ones");
        check(!new File(newest, "gpu-host.log.gz").exists(), "a log that is not there is no fault");
        check(kernel.length() == 1, "the log itself stays for LogShare and Gpu");

        byte[] large = new byte[StartLogs.BEGIN + StartLogs.END + 5];
        large[0] = 'a';
        large[large.length - 1] = 'z';
        Files.write(gpu.toPath(), large);
        check(gpu.setLastModified(second + 3_600_000L), "a time");
        StartLogs.keep(home);
        names = starts.list();
        Arrays.sort(names);
        check(names.length == StartLogs.KEPT, "still five");
        byte[] kept = unpacked(new File(new File(starts, names[4]), "gpu-host.log.gz"));
        String said = "\n[5 bytes are left out]\n";
        check(kept.length == StartLogs.BEGIN + StartLogs.END + said.length(), "begin and end alone");
        check(kept[0] == 'a' && kept[kept.length - 1] == 'z', "the begin and the end");
        check(new String(kept, StartLogs.BEGIN, said.length(), "UTF-8").equals(said), "what is left out is said");

        String shared = shared(starts, 8 << 20);
        check(shared.startsWith("starts/" + names[4] + "/gpu-host.log starts/" + names[4] + "/ikernel.log starts/" + names[3])
                && shared.split(" ").length == 6, "all five are shared, the newest first: " + shared);
        long two = new File(starts, names[4] + "/gpu-host.log.gz").length() + new File(starts, names[4] + "/ikernel.log.gz").length();
        shared = shared(starts, two);
        check(shared.contains(names[4] + "/ikernel.log ") && shared.contains(names[3] + "/ikernel.log.left-out.txt"),
                "what has no room is said: " + shared);
        check(shared(new File(home, "none"), 1).isEmpty(), "no starts, nothing");

        for (String name : names) {
            for (File file : new File(starts, name).listFiles()) file.delete();
            new File(starts, name).delete();
        }
        starts.delete();
        kernel.delete();
        gpu.delete();
        home.delete();
        System.out.println("StartLogsTest: ok");
    }
}
