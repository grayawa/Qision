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
 * The headset it was made on: PICO Space Pro, model B3110, device "swan", PICO OS 6.3.3, 15400 MiB for Android
 * (docs/pico/headset.md).
 */
final class HeadsetCheck {
    enum Problem {
        /** Nothing here shows a picture all around the wearer: a phone, or a build without the host. */
        NO_OPENXR(true),
        /** Another maker's: the tracking, the permissions and the boundary are PICO's. */
        OTHER_MAKER(true),
        /** visionOS and its GPU host leave a headset of 12 GB nothing. */
        LITTLE_MEMORY(true),
        /** PICO's, but not the Space Pro. */
        OTHER_PICO(false),
        /** A PICO OS before the one Pision was made on, or one that does not say its version. */
        OLD_SYSTEM(false);

        final boolean stops;

        Problem(boolean stops) {
            this.stops = stops;
        }
    }

    static final String DEVICE = "swan";
    static final int[] SYSTEM = {6, 3, 3};
    /** Of what Android has in all: a headset sold with 16 GB has 15400 MiB of it, one with 12 GB less than 12288. */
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
        boolean known = !problems.contains(Problem.OTHER_MAKER) && !problems.contains(Problem.OTHER_PICO);
        return new HeadsetCheck(problems, known ? "PICO Space Pro" : Build.MANUFACTURER + " " + Build.MODEL, Build.DISPLAY, memory);
    }

    boolean stops() {
        for (Problem p : problems) if (p.stops) return true;
        return false;
    }

    /** openxr: XrActivity.available. The rest is what Android's Build and memory say. */
    static Set<Problem> problems(boolean openxr, String maker, String device, String system, long memory) {
        Set<Problem> found = EnumSet.noneOf(Problem.class);
        if (!openxr) found.add(Problem.NO_OPENXR);
        if (memory < MEMORY) found.add(Problem.LITTLE_MEMORY);
        if (maker == null || !maker.toLowerCase(Locale.ROOT).contains("pico")) {
            found.add(Problem.OTHER_MAKER);  // its system's version says nothing here
            return found;
        }
        if (!DEVICE.equals(device)) found.add(Problem.OTHER_PICO);
        if (older(system, SYSTEM)) found.add(Problem.OLD_SYSTEM);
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
