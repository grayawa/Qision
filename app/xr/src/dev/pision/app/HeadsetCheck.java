// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.os.Build;

import java.util.EnumSet;
import java.util.Locale;
import java.util.Set;

/**
 * Pision: whether this is a headset that visionOS can start on, asked before the 12.5 GB of its firmware are fetched
 * (SetupActivity). What is sure to fail stops the guide. What nobody has tried is said, and goes on.
 *
 * The headsets it was made on: PICO Space Pro (B3110, device "swan", PICO OS 6.3.3 or later, 15400 MiB for Android) and
 * Meta Quest 3 (device "eureka", 8 GB in all). docs/pico/headset.md and docs/quest3/headset.md.
 */
final class HeadsetCheck {
    enum Problem {
        /** Nothing here shows a picture all around the wearer: a phone, or a build without the host. */
        NO_OPENXR(true),
        /** Another maker's: the tracking, the permissions and the boundary belong to PICO or Meta. */
        OTHER_MAKER(true),
        /** visionOS and its GPU host leave a headset of 12 GB nothing; the Quest 3's 8 GB are allowed for. */
        LITTLE_MEMORY(true),
        /** PICO's, but not the Space Pro. */
        OTHER_PICO(false),
        /** Meta's, but not the Quest 3 (Quest 2, Quest 3S, Quest Pro): untried. */
        OTHER_META(false),
        /** A PICO OS before the one Pision was made on, or one that does not say its version. */
        OLD_SYSTEM(false);

        final boolean stops;

        Problem(boolean stops) {
            this.stops = stops;
        }
    }

    static final String DEVICE = "swan";
    static final int[] SYSTEM = {6, 3, 3};
    /** Of what Android has in all: a Space Pro with 16 GB has 15400 MiB of it, one with 12 GB less than 12288. */
    static final long MEMORY = 13L << 30;

    final Set<Problem> problems;
    final String name, system;
    final long memory;

    private HeadsetCheck(Set<Problem> problems, String name, String system, long memory) {
        this.problems = problems;
        this.name = name;
        this.system = system;
        this.memory = memory;
    }

    static HeadsetCheck of(Context c) {
        long memory = Setup.totalMemory(c);
        Set<Problem> problems = problems(XrActivity.available(c), Build.MANUFACTURER, Build.DEVICE, Build.DISPLAY, memory);
        Headset headset = Headset.of(Build.MANUFACTURER, Build.DEVICE);
        boolean known = headset == Headset.PICO_SPACE_PRO || headset == Headset.META_QUEST_3;
        return new HeadsetCheck(problems, known ? headset.label : Build.MANUFACTURER + " " + Build.MODEL, Build.DISPLAY, memory);
    }

    boolean stops() {
        for (Problem p : problems) if (p.stops) return true;
        return false;
    }

    /** openxr: XrActivity.available. The rest is what Android's Build and memory say. */
    static Set<Problem> problems(boolean openxr, String maker, String device, String system, long memory) {
        Set<Problem> found = EnumSet.noneOf(Problem.class);
        Headset headset = Headset.of(maker, device);
        if (!openxr) found.add(Problem.NO_OPENXR);
        if (memory < headset.memoryMinimum()) found.add(Problem.LITTLE_MEMORY);
        if (maker == null || !(maker.toLowerCase(Locale.ROOT).contains("pico") || headset.meta())) {
            found.add(Problem.OTHER_MAKER);
            return found;
        }
        if (headset == Headset.OTHER_PICO) found.add(Problem.OTHER_PICO);
        if (headset == Headset.OTHER_META) found.add(Problem.OTHER_META);
        // Horizon OS does not put its version in Build.DISPLAY the way PICO OS does (it is an AOSP build id): only a
        // PICO's version is compared here.
        if (headset.pico() && older(system, SYSTEM)) found.add(Problem.OLD_SYSTEM);
        return found;
    }

    /** Whether "6.3.3" is before `than`. A text that is no version counts as one. */
    static boolean older(String version, int[] than) {
        String[] parts = version == null ? new String[0] : version.trim().split("[^0-9]+");
        if (parts.length == 0 || parts[0].isEmpty()) return true;
        for (int i = 0; i < than.length; i++) {
            int n;
            try {
                n = i < parts.length ? Integer.parseInt(parts[i]) : 0;
            } catch (NumberFormatException e) {
                return true;
            }
            if (n != than[i]) return n < than[i];
        }
        return false;
    }
}
