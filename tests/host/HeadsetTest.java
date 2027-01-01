// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.Collections;

/** What the headset in hand changes: names, permissions, eye tracking and the starting picture. */
public final class HeadsetTest {
    private static void check(String what, boolean ok) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        check("PICO by maker", Headset.of("PICO", "swan") == Headset.PICO_SPACE_PRO);
        check("Quest 3 by Oculus/eureka", Headset.of("Oculus", "eureka") == Headset.META_QUEST_3);
        check("Quest 3 by Meta/EUREKA", Headset.of("Meta", "EUREKA") == Headset.META_QUEST_3);
        check("another PICO", Headset.of("Pico", "other") == Headset.OTHER_PICO);
        check("Quest 3S is not a Quest 3", Headset.of("Oculus", "panther") == Headset.OTHER_META);
        check("a phone", Headset.of("Google", "phone") == Headset.OTHER);
        check("no maker", Headset.of(null, null) == Headset.OTHER);

        check("PICO's hand permission", Headset.PICO_SPACE_PRO.handPermission().equals("com.picovr.permission.HAND_TRACKING"));
        check("Quest's hand permission", Headset.META_QUEST_3.handPermission().equals("com.oculus.permission.HAND_TRACKING"));
        check("PICO's eye permission", Headset.PICO_SPACE_PRO.eyePermission().equals("com.picovr.permission.EYE_TRACKING"));
        check("Quest's eye permission", Headset.META_QUEST_3.eyePermission().equals("com.oculus.permission.EYE_TRACKING"));
        check("the Space Pro has eye tracking", Headset.PICO_SPACE_PRO.eyeTracking);
        check("the Quest 3 has no eye tracking", !Headset.META_QUEST_3.eyeTracking);

        check("PICO's memory floor", Headset.PICO_SPACE_PRO.memoryMinimum() == 13L << 30);
        check("the Quest 3's memory floor", Headset.META_QUEST_3.memoryMinimum() == 6L << 30);
        check("PICO's starting eyes", XrEyes.nominal(Headset.PICO_SPACE_PRO).equals(XrEyes.NOMINAL));
        check("the Quest 3's starting eyes", XrEyes.nominal(Headset.META_QUEST_3).equals(XrEyes.DEFAULT));
        check("PICO's starting width", Headset.PICO_SPACE_PRO.across() == VisionStart.ACROSS);
        check("the Quest 3's starting width", Headset.META_QUEST_3.across() == 1600);
        check("the Quest 3's neutral picture",
                "3200x1600@264".equals(XrEyes.panel(XrEyes.DEFAULT, Headset.META_QUEST_3.across(), 2064)));
        VisionStart quest = new VisionStart(XrEyes.DEFAULT, 2064, Collections.<String>emptyList(), Headset.META_QUEST_3.across());
        check("the Quest 3's start options", quest.options.contains("3200x1600@264") && quest.options.contains(XrEyes.DEFAULT));
        VisionStart pico = new VisionStart(XrEyes.NOMINAL, 2592, Collections.<String>emptyList());
        check("PICO's start options unchanged", pico.options.contains("4032x1712@264"));
        System.out.println("HeadsetTest: ok");
    }
}
