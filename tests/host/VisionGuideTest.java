// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/** Where the guide goes on, whatever happened before. */
public final class VisionGuideTest {
    private static void check(VisionGuide.Open is, VisionGuide.Open should, String what) {
        if (is != should) throw new AssertionError(what + ": " + is + ", not " + should);
    }

    public static void main(String[] args) {
        final VisionGuide.Open limit = VisionGuide.Open.LIMIT, battery = VisionGuide.Open.BATTERY,
                firmware = VisionGuide.Open.FIRMWARE, nothing = VisionGuide.Open.NOTHING;
        // limit, installed, running, begun, batteryAllowed
        check(VisionGuide.first(true, false, false, false, false), limit, "a new headset");
        check(VisionGuide.first(false, false, false, false, false), battery, "the limit lifted, then the headset restarted or Pision installed anew");
        check(VisionGuide.first(false, false, false, true, false), firmware, "gone on without the battery");
        check(VisionGuide.first(false, false, false, false, true), firmware, "both done, then closed");
        check(VisionGuide.first(false, false, false, true, true), firmware, "closed in the middle of the download");
        check(VisionGuide.first(true, false, false, true, true), limit, "the developer options switched off in the middle of the download");
        check(VisionGuide.first(true, false, true, true, true), firmware, "a download that runs is shown");
        check(VisionGuide.first(true, true, false, true, true), limit, "installed, and the limit is on: visionOS does not start");
        check(VisionGuide.first(false, true, false, true, false), nothing, "installed: no page is in the way");
        System.out.println("VisionGuideTest: ok");
    }
}
