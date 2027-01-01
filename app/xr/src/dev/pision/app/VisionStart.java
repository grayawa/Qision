// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * Pision: how one start of visionOS is, decided once and before anything runs. Two programs have to
 * draw the same size: ikernel, whose --panel visionOS draws for, and gpu-host, whose --mode is the size
 * of the buffers the pictures arrive in. gpu-host starts seconds before ikernel, so what
 * changes in between must not reach only one of them; where the two differ, gpu-host scales every
 * picture into its own size and nothing says so but a blurred picture.
 *
 * Nothing of Android in it: tests/host/VisionStartTest.java checks it on any computer.
 */
final class VisionStart {
    /** ikernel's options for this start. ikernel.args come after them and win. */
    final List<String> options;
    private final List<String> extra;

    /**
     * The pixels across of each eye's picture on the PICO Space Pro: the one place that says how large visionOS draws.
     * It is the most that keeps its pace on the headset (docs/vision/picture.md); 2592 is what PICO recommends.
     * Headset.across() gives another headset's default (the Quest 3's is in Headset.java). A developer's --panel in
     * ikernel.args wins.
     */
    static final int ACROSS = 2016;

    /**
     * eyes: XrEyes's text. recommended: the runtime's pixels across for an eye, the most there are (0: not known).
     * extra: ikernel.args.
     */
    VisionStart(String eyes, int recommended, List<String> extra) {
        this(eyes, recommended, extra, ACROSS);
    }

    /**
     * across: the most pixels across for one eye on this headset (Headset.across()). recommended: the runtime's, which
     * still caps it.
     */
    VisionStart(String eyes, int recommended, List<String> extra, int across) {
        this.extra = new ArrayList<>(extra);
        options = Collections.unmodifiableList(Arrays.asList(
                XrEyes.PANEL, XrEyes.panel(eyes, across, recommended), XrEyes.OPTION, eyes));
    }

    /** What visionOS draws for: the eyes' text, or null for one picture. */
    String eyes() {
        String last = XrEyes.started(extra);
        return last != null ? last : XrEyes.started(options);
    }

    /** The size of visionOS's picture, for identity's panel {width, height} where no option says another. */
    int[] panel(int[] identity) {
        if (identity == null) return null;
        String spec = BootStats.resolvePanelSpec(identity[0] + "x" + identity[1] + "@264", options);
        return size(BootStats.resolvePanelSpec(spec, extra));
    }

    /** {width, height} of "WxH" or "WxH@PPI", or null. */
    static int[] size(String spec) {
        if (spec == null) return null;
        String[] n = spec.trim().split("@", 2)[0].split("x", -1);
        if (n.length != 2) return null;
        try {
            int w = Integer.parseInt(n[0]), h = Integer.parseInt(n[1]);
            return w > 0 && h > 0 ? new int[] {w, h} : null;
        } catch (NumberFormatException e) {
            return null;
        }
    }

    /** What is wrong with pictures of this size where visionOS draws `panel` (null: not known), or null. */
    static String wrong(int[] panel, int width, int height) {
        if (panel == null || width <= 0 || height <= 0 || panel[0] == width && panel[1] == height) return null;
        return "visionOS draws " + panel[0] + "x" + panel[1] + " but its pictures arrive in buffers of " + width + "x"
                + height + ": gpu-host scales every one (its --mode is not ikernel's --panel)";
    }
}
