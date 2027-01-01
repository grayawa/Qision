// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.os.Build;

import java.util.Locale;

/**
 * Pision: the headsets that this build knows how to run visionOS on.
 *
 * The app was written on a PICO Space Pro, whose runtime, permissions, boundary and display are PICO's. A Meta Quest 3
 * (Horizon OS) offers the same pieces under other names, and lacks eye tracking: this enum is the one place that says
 * which headset is here and what differs (docs/quest3/headset.md).
 *
 * Nothing of Android in the choice itself: of(maker, device) is checked on any computer. current() reads android.os.Build.
 */
enum Headset {
    /** PICO Space Pro (model B3110, device "swan"), the headset Pision was made on. */
    PICO_SPACE_PRO("PICO Space Pro", true),
    /** Meta Quest 3 (device "eureka", 8 GB), through Horizon OS's OpenXR runtime. */
    META_QUEST_3("Meta Quest 3", false),
    /** Another PICO: it runs, with PICO's rules; not the headset these numbers were measured on. */
    OTHER_PICO("PICO", true),
    /** Another Meta headset (Quest 2, Quest 3S, Quest Pro): untried. */
    OTHER_META("Meta Quest", false),
    /** Another maker's headset, a phone or an emulator. */
    OTHER("another device", false);

    /** What the guide calls the headset in the log: the name is the one Pision knows, not Android's. */
    final String label;
    /** Whether a gaze ray comes from the runtime's eye tracking (the Quest 3 has none; the head points instead). */
    final boolean eyeTracking;

    Headset(String label, boolean eyeTracking) {
        this.label = label;
        this.eyeTracking = eyeTracking;
    }

    /** What android.os.Build says, on the headset itself. */
    static Headset current() {
        return of(Build.MANUFACTURER, Build.DEVICE);
    }

    /**
     * The headset named by its maker and device: "Pico"/"swan" is the Space Pro, "Oculus" or "Meta"/"eureka" is the
     * Quest 3. A Meta Quest 3 reports manufacturer "Oculus" on Horizon OS, and "Meta" on some builds; both count.
     */
    static Headset of(String maker, String device) {
        String m = maker == null ? "" : maker.toLowerCase(Locale.ROOT);
        String d = device == null ? "" : device;
        if (m.contains("pico")) return "swan".equals(d) ? PICO_SPACE_PRO : OTHER_PICO;
        if (m.contains("oculus") || m.contains("meta")) return "eureka".equalsIgnoreCase(d) ? META_QUEST_3 : OTHER_META;
        return OTHER;
    }

    boolean pico() {
        return this == PICO_SPACE_PRO || this == OTHER_PICO;
    }

    boolean meta() {
        return this == META_QUEST_3 || this == OTHER_META;
    }

    /** Whether this is a headset the adaptation was made for. */
    boolean supported() {
        return this == PICO_SPACE_PRO || this == META_QUEST_3;
    }

    /** The Android permission the runtime checks before it gives hand tracking. */
    String handPermission() {
        return meta() ? "com.oculus.permission.HAND_TRACKING" : "com.picovr.permission.HAND_TRACKING";
    }

    /** The Android permission for eye tracking. A headset without eye tracking is never asked for it. */
    String eyePermission() {
        return meta() ? "com.oculus.permission.EYE_TRACKING" : "com.picovr.permission.EYE_TRACKING";
    }

    /**
     * MemTotal below which visionOS and its GPU host leave the headset too little: 13 GiB of the Space Pro's 16 GB.
     * The Quest 3 has 8 GB in all, so 6 GiB is its floor. docs/vision/memory.md and docs/quest3/headset.md.
     */
    long memoryMinimum() {
        return meta() ? 6L << 30 : 13L << 30;
    }

    /**
     * The most pixels across for one eye that VisionStart lets visionOS draw by default. 2016 on the Space Pro is what
     * keeps its pace (docs/vision/picture.md). The Quest 3's Adreno 740 and its 8 GB are smaller: 1600 is a
     * conservative starting point, not a measurement; ikernel.args' --panel or an update here changes it.
     */
    int across() {
        return this == META_QUEST_3 ? 1600 : VisionStart.ACROSS;
    }

    /** The eyes visionOS is started with before the runtime has given the wearer's own (XrEyes). */
    String nominalEyes() {
        return pico() ? XrEyes.NOMINAL : XrEyes.DEFAULT;
    }

    /** The words for what keeps the wearer inside the play area, for the log. */
    String boundaryWords() {
        if (pico()) return "PICO's VR boundary";
        if (meta()) return "Quest's guardian boundary";
        return "the headset's boundary";
    }
}
