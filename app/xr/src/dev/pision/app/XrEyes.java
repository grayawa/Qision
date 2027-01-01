// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.List;
import java.util.Locale;

/**
 * The wearer's two eyes as the OpenXR runtime says them, for visionOS's start: ikernel's
 * --vision-eyes (kernel/vision_eyes.h). Eleven numbers an eye, the left one first: the tangents of
 * the field of view to the left, right, up and down, then the eye's place from the head in metres and
 * its direction, a quaternion x, y, z, w. The native host's xroom_eyes_read has the same limits.
 *
 * Nothing of Android in it: tests/host/XrEyesTest.java checks it on any computer.
 */
final class XrEyes {
    static final String OPTION = "--vision-eyes", PANEL = "--panel";
    /** ikernel's own word: 90 degrees each way and 63 mm apart. */
    static final String DEFAULT = "default";
    /** The same distance with a PICO Space Pro's own view, for a start before the headset has said the wearer's. */
    static final String NOMINAL = "1.0913,1.0913,0.9325,0.9325,-0.0315,0,0,0,0.0436,0,0.99905;"
            + "1.0913,1.0913,0.9325,0.9325,0.0315,0,0,0,-0.0436,0,0.99905";
    private static final int EYE = 11, ALL = 2 * EYE;

    /** What the option takes, or null if this is no pair of eyes. */
    static String format(float[] f) {
        if (!usable(f)) return null;
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < ALL; ++i) {
            if (i > 0) s.append(i == EYE ? ';' : ',');
            s.append(String.format(Locale.ROOT, "%.6f", f[i]));  // a point, whatever the language
        }
        return s.toString();
    }

    /**
     * The eyes visionOS is started with before the runtime has given the wearer's own: the Space Pro's are its own
     * view; another headset (the Quest 3) starts with ikernel's neutral 90 degrees each way and 63 mm apart, and takes
     * the runtime's eyes from the next start on.
     */
    static String nominal(Headset headset) {
        return headset.nominalEyes();
    }

    /** The numbers of an option's text, or null if ikernel would not take it. */
    static float[] parse(String text) {
        if (text == null) return null;
        if (DEFAULT.equals(text))
            return new float[] {1, 1, 1, 1, -0.0315f, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0.0315f, 0, 0, 0, 0, 0, 1};
        String[] eyes = text.split(";", -1);
        if (eyes.length != 2) return null;
        float[] f = new float[ALL];
        for (int e = 0; e < 2; ++e) {
            String[] n = eyes[e].split(",", -1);
            if (n.length != EYE) return null;
            for (int i = 0; i < EYE; ++i) {
                try {
                    f[e * EYE + i] = Float.parseFloat(n[i]);
                } catch (NumberFormatException x) {
                    return null;
                }
            }
        }
        return usable(f) ? f : null;
    }

    /**
     * --panel for these eyes' two pictures side by side, each of this many pixels across but no more than
     * the runtime recommends (0: not known), and as many down as give a degree there the same number.
     * The density changes nothing visionOS shows.
     */
    static String panel(String eyes, int pixels, int recommended) {
        int across = recommended >= 720 ? Math.min(pixels, recommended) & ~15 : pixels;
        float[] f = parse(eyes);
        float shape = 0;  // the taller of the two eyes' fields of view, down over across
        for (int e = 0; f != null && e < ALL; e += EYE) shape = Math.max(shape, (f[e + 2] + f[e + 3]) / (f[e] + f[e + 1]));
        // No reported eyes come near these limits; a picture of a few rows is no picture.
        int down = Math.round(across * (f == null ? 1 : Math.max(0.5f, Math.min(shape, 1.5f)))) & ~15;
        return 2 * across + "x" + down + "@264";
    }

    /** The distance between the two eyes in millimetres, 0 if this is no pair of eyes. */
    static float apart(float[] f) {
        if (!usable(f)) return 0;
        double d = 0;
        for (int i = 4; i < 7; ++i) d += (f[EYE + i] - f[i]) * (f[EYE + i] - f[i]);
        return (float) (Math.sqrt(d) * 1000);
    }

    /** Whether two pairs are one wearer's, by xroom_eyes_same's measure. */
    static boolean same(float[] a, float[] b) {
        if (!usable(a) || !usable(b)) return false;
        for (int i = 0; i < ALL; ++i) if (Math.abs(a[i] - b[i]) > (i % EYE >= 4 && i % EYE < 7 ? 0.00025f : 0.005f)) return false;
        return true;
    }

    private static boolean usable(float[] f) {
        if (f == null || f.length != ALL) return false;
        for (float v : f) if (Float.isNaN(v) || Float.isInfinite(v)) return false;
        for (int e = 0; e < ALL; e += EYE) {
            for (int i = 0; i < 4; ++i) if (f[e + i] < 0.1f || f[e + i] > 11.5f) return false;
            for (int i = 4; i < 7; ++i) if (Math.abs(f[e + i]) > 0.1f) return false;
            float n = 0;
            for (int i = 7; i < 11; ++i) n += f[e + i] * f[e + i];
            if (n < 0.98f || n > 1.02f) return false;
        }
        return f[4] < f[EYE + 4];
    }

    /**
     * What visionOS draws for when it is started with these arguments, of which ikernel takes the last:
     * the option's text, or null where none asks for two eyes.
     */
    static String started(List<String> arguments) {
        String eyes = null;
        for (int i = 0; i + 1 < arguments.size() && arguments.get(i).startsWith("-"); ) {
            if (OPTION.equals(arguments.get(i))) eyes = arguments.get(i + 1);
            i += BootStats.optionWidth(arguments.get(i));
        }
        return eyes;
    }

    private XrEyes() {}
}
