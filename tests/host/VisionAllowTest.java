// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.Arrays;

/** What the page before visionOS says when the hands or the eyes were refused, and that it is not there otherwise. */
public final class VisionAllowTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        check(VisionAllowActivity.says(false, false).length == 0, "both allowed: no page");
        check(Arrays.equals(VisionAllowActivity.says(true, false), new int[] {R.string.allow_hands}), "no hands");
        check(Arrays.equals(VisionAllowActivity.says(false, true), new int[] {R.string.allow_eyes}), "no eyes");
        check(VisionAllowActivity.says(true, true).length == 2, "neither");
        check(!VisionAllowActivity.goesOn(), "nobody has pressed Go on");
        System.out.println("VisionAllowTest: ok");
    }
}
