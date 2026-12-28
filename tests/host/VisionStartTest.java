// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * One start of visionOS (app/xr, VisionStart) as its two programs get it: the size gpu-host's buffers
 * have (Gpu.guestPanel, its --mode) is the size ikernel is told (--panel), also with ikernel.args.
 * scripts/build-apk.sh runs it on the app's own classes.
 */
public final class VisionStartTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    /** Starts it as Kernel.boot does; the size both programs have, "" where they differ. */
    private static String start(File home, String eyes, int recommended, String... extra)
            throws Exception {
        List<String> args = Arrays.asList(extra);
        VisionMode.begin(home, new VisionStart(eyes, recommended, args));
        int[] mode = Gpu.guestPanel(Device.VISION, home);  // gpu-host is first
        List<String> ikernel = new ArrayList<>(Arrays.asList("--root", "r"));
        VisionMode.arguments(home, ikernel);
        ikernel.addAll(args);
        String panel = BootStats.resolvePanelSpec("2560x1440@264", ikernel).split("@")[0];
        String written = new String(Files.readAllBytes(new File(home, "vision-panel").toPath()), StandardCharsets.US_ASCII);
        check(panel.equals(written), "written down: " + written + ", ikernel has " + panel);
        String host = mode[0] + "x" + mode[1];
        check(panel.equals(host), "visionOS draws " + panel + ", gpu-host's buffers are " + host);
        check(XrEyes.started(ikernel) == null ? !new File(home, "vision-started").exists()
                : new File(home, "vision-started").exists(), "the eyes are written down");
        check(VisionStart.wrong(VisionStart.size(written), mode[0], mode[1]) == null, "no error");
        return panel;
    }

    public static void main(String[] a) throws Exception {
        File home = Files.createTempDirectory("vision-start").toFile();
        File identity = new File(home, "root/System/Library/Caches/idroid/identity");
        check(identity.getParentFile().mkdirs(), "no directory");
        Files.write(identity.toPath(), "panel_width=2560\npanel_height=1440\n".getBytes(StandardCharsets.US_ASCII));
        String eyes = XrEyes.DEFAULT;
        VisionMode.begin(home, new VisionStart(XrEyes.NOMINAL, 2592, Collections.emptyList()));
        List<String> window = new ArrayList<>();
        VisionMode.hostOptions(home, window);
        check(window.equals(Arrays.asList("--window-images", "3", "--env", "M2V_IDLE_LONG_MIB=64",
                "--env", "M2V_PIPELINE_FILES=1", "--env", "REIMS_VGPU_LATE_PIPELINES=1",
                "--env", "M2V_WATCH_PASSES=1", "--direct")),
                "three pictures of the window, little kept idle, no pipeline data in memory, no picture held for a pipeline, a command buffer that does not retire named, drawn into the runtime's images in a start for the eyes");
        // The runtime watches wherever the name is set, so "=0" in gpu-host.args is the name not set at all.
        window = new ArrayList<>(Arrays.asList("-v", "--env", "M2V_WATCH_PASSES=0", "--trace-frames"));
        VisionMode.hostOptions(home, window);
        check(window.subList(0, 2).equals(Arrays.asList("-v", "--trace-frames"))
                && !String.join(" ", window).contains("M2V_WATCH_PASSES")
                && java.util.Collections.frequency(window, "--env") == 3, "gpu-host.args switches the watch off: " + window);
        window = new ArrayList<>(Arrays.asList("--env", "M2V_WATCH_PASSES=1"));
        VisionMode.hostOptions(home, window);
        check(java.util.Collections.frequency(window, "M2V_WATCH_PASSES=1") == 1, "the watch asked for in gpu-host.args, once");
        window = new ArrayList<>(Arrays.asList("--env", "M2V_IDLE_LONG_MIB=256",
                "--env", "M2V_PIPELINE_FILES=0", "--env", "REIMS_VGPU_LATE_PIPELINES=0"));
        VisionMode.hostOptions(home, window);
        check(window.contains("M2V_IDLE_LONG_MIB=256") && !window.contains("M2V_IDLE_LONG_MIB=64")
                && !window.contains("M2V_PIPELINE_FILES=1") && !window.contains("REIMS_VGPU_LATE_PIPELINES=1"),
                "gpu-host.args says how much, whether in files, and whether a draw waits");
        window = new ArrayList<>(Arrays.asList("--window-images", "8", "--direct"));
        VisionMode.hostOptions(home, window);
        check(window.subList(0, 3).equals(Arrays.asList("--window-images", "8", "--direct"))
                && window.indexOf("--direct") == window.lastIndexOf("--direct"), "gpu-host.args has the last word, and --direct once");
        File fast = new File(home, "vision-90hz"), old = new File(home, "vision-60hz");
        for (boolean left : new boolean[] {false, true}) { // the file of older builds says nothing any more
            check(!left || old.createNewFile(), "a file left over");
            for (boolean asked : new boolean[] {false, true, false}) {
                check(asked ? fast.createNewFile() : !fast.exists() || fast.delete(), "the developer's file");
                List<String> job = new ArrayList<>(Arrays.asList("fwprep", "job"));
                VisionMode.jobOptions(home, job);
                check(job.subList(2, job.size()).equals(asked ? Arrays.asList("-vision-90hz") : Collections.emptyList()),
                        "60 pictures a second, and 90 with the file: " + job);
            }
        }
        check(old.delete(), "the file left over");
        // The wearer's switch for it, in the settings: off by default, and on or off again as often as somebody likes.
        check(!VisionMode.fastClock(home), "60 pictures a second unless asked");
        for (boolean on : new boolean[] {false, true, true, false, false, true}) {
            check(VisionMode.setFastClock(home, on) && VisionMode.fastClock(home) == on && fast.exists() == on, "the switch: " + on);
            List<String> job = new ArrayList<>();
            VisionMode.jobOptions(home, job);
            check(job.equals(on ? Arrays.asList("-vision-90hz") : Collections.emptyList()), "the next start: " + job);
        }
        File nowhere = new File(home, "nowhere");
        check(!VisionMode.setFastClock(nowhere, true) && !VisionMode.fastClock(nowhere), "a file that cannot be made is not on");
        check("4032x1712".equals(start(home, XrEyes.NOMINAL, 2592)), "a PICO's eyes: no rows for nothing");
        check("4032x2016".equals(start(home, eyes, 0)), "square eyes, and a runtime that recommends nothing");
        check("2880x1440".equals(start(home, eyes, 1440)), "a runtime that recommends less");
        check("2880x1232".equals(start(home, eyes, 2592, "--panel", "2880x1232@264")), "ikernel.args");
        check("5184x2208".equals(start(home, eyes, 2592, "--panel", "5184x2208@264")), "more than 4096 across, for a measurement");
        check("2880x1232".equals(start(home, eyes, 2592, "--no-memory-notes", "--panel", "2880x1232@264")), "--no-memory-notes takes no value");
        check("4032x2016".equals(start(home, eyes, 0, "--panel", "junk")), "ikernel does not take junk");
        check("4032x2016".equals(start(home, eyes, 0, "--panel", "8193x1440")), "nor more than it can");
        check("4032x2016".equals(start(home, eyes, 0, "/sbin/launchd", "--panel", "1920x1080")), "the program's own");

        // What a start with the wrong size had, and what the log now says of it.
        String wrong = VisionStart.wrong(new int[] {3360, 1680}, 2560, 1440);
        check(wrong != null && wrong.contains("3360x1680") && wrong.contains("2560x1440"), "" + wrong);
        check(VisionStart.wrong(null, 1, 1) == null && VisionStart.wrong(new int[] {1, 1}, 0, 0) == null, "not known");
        for (String bad : new String[] {null, "", "x", "1x", "0x5", "1x2x3", "axb"})
            check(VisionStart.size(bad) == null, "no size: " + bad);
        // The next visionOS after a deletion has its long first start again (VisionEnded.bootLine).
        File begun = new File(home, "vision-started");
        check(begun.exists() && VisionMode.fastClock(home), "a start is written down, and the switch stays over it");
        VisionMode.deleted(home);
        check(!begun.exists(), "a deleted visionOS has never started");
        check(!VisionMode.fastClock(home), "the next one draws 60 pictures a second");
        VisionMode.deleted(home);
        System.out.println("VisionStartTest: ok");
    }
}
