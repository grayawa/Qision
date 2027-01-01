// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

/**
 * Pision: with what visionOS starts, and what of it the app keeps. It has one way to show, all around the wearer:
 * a picture for each eye (ikernel's --vision-eyes), of the size Headset.across() gives on the headset in hand.
 *
 * What the visionOS that runs was started with is in a file beside its root, for it may outlive this app process.
 */
final class VisionMode {
    private static final String TAG = "PisionXR";
    private static final String PREFS = "xr", EYES = "eyes", ROOM = "room", ROOM_OFFERED = "room_offered",
            EYE_LIMIT = "eye_across";
    private static final String STARTED = "vision-started", PANEL = "vision-panel", HOME = "vision-home-seen";
    /** Beside the root, for `fwprep job`: the distance of the wearer's eyes in millimetres. */
    private static final String APART = "vision-eye-distance";

    private static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    // ---- the room behind visionOS ----

    /**
     * The wearer's switch: the room, not black, where visionOS draws nothing, and while it starts or does not answer.
     * On unless they have switched it off; nothing else writes it.
     */
    static boolean room(Context c) {
        return prefs(c).getBoolean(ROOM, true);
    }

    static void setRoom(Context c, boolean on) {
        prefs(c).edit().putBoolean(ROOM, on).apply();
    }

    /** False once the runtime has said that it cannot show the room. */
    static boolean roomPossible(Context c) {
        return prefs(c).getBoolean(ROOM_OFFERED, true);
    }

    // ---- the eyes ----

    static boolean knowsEyes(Context c) {
        return XrEyes.parse(prefs(c).getString(EYES, null)) != null;
    }

    /** What the runtime says, once a session: for visionOS's next start. */
    static void learned(Context c, float[] eyes, int width, int height, boolean roomOffered) {
        String text = XrEyes.format(eyes);
        SharedPreferences.Editor e = prefs(c).edit().putBoolean(ROOM_OFFERED, roomOffered)
                .putInt(EYE_LIMIT, width);
        if (text != null) e.putString(EYES, text);
        e.apply();
        if (text == null) Log.w(TAG, "the eyes the runtime gave are not usable");
    }

    // ---- visionOS's start ----

    /** The start under way (Kernel.boot's thread), and the root's home it is of, for pictureSize. */
    private static VisionStart start;
    private static volatile File running;

    /** gpu-host's window holds three pictures at once, not eight: each is 26 MiB, and Android makes two more.
     * Nearly every picture is drawn into the runtime's own images, and of the window's no more than three were
     * out at once, in a running session two; three is also the fewest that flow when every picture is copied.
     * And the Metal runtime keeps 64 MiB idle for reuse, not 256, as windows open when memory is shortest
     * (docs/vision/memory.md, for both). And it keeps the driver's pipeline data in small files, read as
     * a pipeline is made, instead of whole in memory (docs/vision/memory.md). And a draw for both eyes
     * whose pipeline the driver has not made yet is left out of its picture, and made beside it, where it would
     * otherwise hold every picture of visionOS for the driver's compiler: an object is missing for a moment, and
     * the pictures go on following the head (docs/vision/gpu.md). And a command
     * buffer that the GPU does not finish is named in gpu-host.log with the pass it is in, so that a hang at a
     * user's says where it stands in the log they share (docs/vision/gpu.md, "Hangs"). What
     * gpu-host.args says, which `command` has already, stays. */
    static void hostOptions(File home, List<String> command) {
        if (!command.contains("--window-images")) java.util.Collections.addAll(command, "--window-images", "3");
        environment(command, IDLE, "64");
        environment(command, PIPELINE_FILES, "1");
        environment(command, LATE_PIPELINES, "1");
        environment(command, WATCH_PASSES, "1");
        unset(command, WATCH_PASSES + "0");
        if (direct(home) && !command.contains("--direct")) command.add("--direct");
    }

    private static final String IDLE = "M2V_IDLE_LONG_MIB=";
    private static final String PIPELINE_FILES = "M2V_PIPELINE_FILES=";
    private static final String LATE_PIPELINES = "REIMS_VGPU_LATE_PIPELINES=";
    private static final String WATCH_PASSES = "M2V_WATCH_PASSES=";

    /** A word of gpu-host's environment, where `command` has none of the name. */
    private static void environment(List<String> command, String name, String value) {
        for (String word : command) if (word.startsWith(name)) return;
        java.util.Collections.addAll(command, "--env", name + value);
    }

    /** For a switch that the Metal runtime reads by its name alone, whatever its value: `--env word`, as
     * gpu-host.args says it to switch it off, is not passed on. */
    private static void unset(List<String> command, String word) {
        for (int i = command.indexOf(word); i >= 0; i = command.indexOf(word)) {
            command.remove(i);
            if (i > 0 && command.get(i - 1).equals("--env")) command.remove(i - 1);
        }
    }

    /** An empty file beside the root, the wearer's switch: visionOS's compositor draws 90 pictures a second. */
    private static final String FAST_CLOCK = "vision-90hz";

    static boolean fastClock(File home) {
        return new File(home, FAST_CLOCK).exists();
    }

    /** For the next start of visionOS. False if the file could not be made or deleted: then all is as before. */
    static boolean setFastClock(File home, boolean on) {
        File f = new File(home, FAST_CLOCK);
        try {
            if (on) f.createNewFile();
            else f.delete();
        } catch (IOException e) {
            return false;
        }
        return f.exists() == on;
    }

    /** What `fwprep job` is told of a start. 60 pictures a second are its own default (docs/vision/frames.md,
     * "What sets the pace"). */
    static void jobOptions(File home, List<String> command) {
        if (fastClock(home)) command.add("-vision-90hz");
    }

    /** Whether gpu-host draws visionOS's pictures into the runtime's own images, so that the app copies none
     * (docs/vision/frames.md, "Drawn into PICO's images"). gpu-host and the app fall back to the copy by themselves where
     * the images cannot be shared. */
    static boolean direct(File home) {
        return home.equals(running) && start != null && start.eyes() != null;
    }

    /** The eyes the native host submits visionOS's frames with, while it does. */
    private static volatile String shown;

    /**
     * XrActivity's: the host now shows a visionOS that draws for these eyes, or null: it shows none. A
     * visionOS that starts itself again meanwhile gets the same ones, for the host takes them once.
     */
    static void showing(float[] eyes) {
        shown = XrEyes.format(eyes);
    }

    /** Kernel.boot's, as it begins and before gpu-host starts: decides how visionOS starts. extra: ikernel.args. */
    static void prepare(Context c, Device device, File home, List<String> extra) {
        running = null;
        if (device != Device.VISION) return;
        // Now, not once the guest runs: with the headset not worn the app counts as asleep, and then Android
        // lets it start a foreground service only in the first 10 s of its activity, and without one it takes
        // the network from it (procstate TOP_SLEEPING, since Android 15). The first start after an install
        // makes the pipelines for a minute before the guest runs, and visionOS then found no server at all.
        BackgroundService.start(c);
        VisionEnded.over(c);
        try {
            AndroidExits.write(c, home);
        } catch (IOException | RuntimeException x) {
            Log.w(TAG, "why Android ended the app is not written down", x);
        }
        VisionRestore.starting(home);
        String known = knowsEyes(c) ? prefs(c).getString(EYES, null) : null, held = shown;
        Headset headset = Headset.current();
        String eyes = held != null ? held : known != null ? known : XrEyes.nominal(headset);
        // Without the file visionOS's calibration keeps its own distance.
        if (known != null) write(home, APART, String.format(java.util.Locale.ROOT, "%.2f", XrEyes.apart(XrEyes.parse(eyes))));
        Log.i(TAG, "visionOS starts with " + (held != null ? "the eyes on show" : known != null
                ? "the eyes the headset's runtime said" : "the usual eyes: the headset has not said any"));
        begin(home, new VisionStart(eyes, prefs(c).getInt(EYE_LIMIT, 0), extra, headset.across()));
    }

    static void begin(File home, VisionStart s) {
        new File(home, STARTED).delete();  // what is written down is of the last start
        new File(home, PANEL).delete();
        start = s;
        running = home;
        try {
            StartLogs.keep(home);
        } catch (IOException | RuntimeException x) {
            Log.w(TAG, "the last start's logs are not kept", x);
        }
    }

    /** Kernel.boot's, for a visionOS that an earlier app process started. */
    static void attached(File home) {
        running = home;
        start = null;
    }

    /** Kernel's, as the app itself ends the system that runs. */
    static void ended() {
        VisionRestore.ended(running);
    }

    /** Gpu.start's: the size gpu-host's buffers have to have. identity: the panel of the identity file. */
    static int[] panel(int[] identity) {
        return start == null ? identity : start.panel(identity);
    }

    /**
     * Kernel.boot's: adds what this start needs to ikernel's arguments, and writes down with what
     * visionOS is started. And it is told its volume, once.
     */
    static void bootArguments(Context c, File home, List<String> cmd) {
        VisionStore.starting(c, new File(home, "root"));
        VisionVolume.starting(home);
        arguments(home, cmd);
    }

    static void arguments(File home, List<String> cmd) {
        cmd.addAll(start.options);
        int[] panel = start.panel(Gpu.panel(home));
        if (panel != null) write(home, PANEL, panel[0] + "x" + panel[1]);
        if (start.eyes() != null) write(home, STARTED, start.eyes());
    }

    private static void write(File home, String name, String text) {
        try {
            Files.write(new File(home, name).toPath(), text.getBytes(StandardCharsets.US_ASCII));
        } catch (IOException e) {
            Log.e(TAG, "cannot write down with what visionOS starts (" + name + ")", e);
        }
    }

    /** DisplayLink's, for a host's first picture and each new size: an error in the log if visionOS draws another. */
    static void pictureSize(int width, int height) {
        File home = running;
        if (home == null) return;
        String panel = null;
        try {
            panel = new String(Files.readAllBytes(new File(home, PANEL).toPath()), StandardCharsets.US_ASCII);
        } catch (IOException e) {
            // Started by an app that did not write it down.
        }
        String wrong = VisionStart.wrong(VisionStart.size(panel), width, height);
        if (wrong != null) Log.e(TAG, wrong);
        else Log.i(TAG, "visionOS's pictures are " + width + "x" + height + (panel == null ? "" : ", as it draws them"));
    }

    /** The eyes the visionOS that runs, or ran last, was started with; null: not for eyes (a developer's ikernel.args). */
    static float[] started(Context c) {
        File f = new File(Device.VISION.home(c), STARTED);
        if (!f.exists()) return null;
        try {
            return XrEyes.parse(new String(Files.readAllBytes(f.toPath()), StandardCharsets.US_ASCII).trim());
        } catch (IOException e) {
            return null;
        }
    }

    /** Kernel.deleteSystem's: the next visionOS is a new one, whose first start takes minutes again and is said to, at 60
     * pictures a second. */
    static void deleted(File home) {
        new File(home, STARTED).delete();
        new File(home, HOME).delete();
        new File(home, FAST_CLOCK).delete();
    }

    /** The Home View is up: the next start is no first one. */
    static void homeIsUp(Context c) {
        write(Device.VISION.home(c), HOME, "");
    }

    /**
     * Whether visionOS has shown its Home View since this version of the app was installed: then a start takes seconds.
     * That it began to start says nothing: a first start that its wearer left and came back to is still the first.
     */
    static boolean startedSinceUpdate(Context c) {
        try {
            return new File(Device.VISION.home(c), HOME).lastModified()
                    > c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            return true;
        }
    }

    private VisionMode() {}
}
