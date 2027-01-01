// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import dev.pision.app.HeadsetCheck.Problem;

import java.util.EnumSet;
import java.util.Set;

/** What keeps a device from the download, and that the headset Pision was made on has none of it. */
public final class HeadsetCheckTest {
    private static final long SPACE_PRO = 15_770_196L << 10;  // MemTotal, docs/pico/headset.md
    /** A Quest 3 has 8 GB in all; MemTotal is below that (docs/quest3/headset.md). */
    private static final long QUEST_3 = 7_500L << 20;

    private static void check(String what, Set<Problem> got, Problem... wanted) {
        Set<Problem> want = EnumSet.noneOf(Problem.class);
        for (Problem p : wanted) want.add(p);
        if (!got.equals(want)) throw new AssertionError(what + ": " + got + ", not " + want);
    }

    private static void older(String version, boolean wanted) {
        if (HeadsetCheck.older(version, HeadsetCheck.SYSTEM) != wanted) throw new AssertionError(version);
    }

    public static void main(String[] args) {
        check("a PICO Space Pro", HeadsetCheck.problems(true, "Pico", "swan", "6.3.3", SPACE_PRO));
        check("a newer system", HeadsetCheck.problems(true, "PICO", "swan", "7.0", SPACE_PRO));
        check("an older system", HeadsetCheck.problems(true, "Pico", "swan", "6.2.9", SPACE_PRO), Problem.OLD_SYSTEM);
        check("another PICO", HeadsetCheck.problems(true, "Pico", "other", "5.13.0", 11_500L << 20),
                Problem.OTHER_PICO, Problem.OLD_SYSTEM, Problem.LITTLE_MEMORY);
        check("a phone", HeadsetCheck.problems(false, "Google", "phone", "BP4A.1", SPACE_PRO),
                Problem.NO_OPENXR, Problem.OTHER_MAKER);
        check("no maker", HeadsetCheck.problems(true, null, null, null, SPACE_PRO), Problem.OTHER_MAKER);
        check("a Meta Quest 3", HeadsetCheck.problems(true, "Oculus", "eureka", "UP1A.231005.007.A1", QUEST_3));
        check("a Quest 3 that calls its maker Meta", HeadsetCheck.problems(true, "Meta", "eureka", "SQ3A.220605.009.A1", QUEST_3));
        check("a Quest 3 with too little memory", HeadsetCheck.problems(true, "Oculus", "eureka", "UP1A", 5L << 30),
                Problem.LITTLE_MEMORY);
        check("a Quest 3 without OpenXR", HeadsetCheck.problems(false, "Oculus", "eureka", "UP1A", QUEST_3),
                Problem.NO_OPENXR);
        check("a Quest 3S", HeadsetCheck.problems(true, "Oculus", "panther", "UP1A", QUEST_3), Problem.OTHER_META);
        check("a Quest 2", HeadsetCheck.problems(true, "Oculus", "hollywood", "SQ3A", QUEST_3), Problem.OTHER_META);
        older("6.3.3", false);
        older("6.3.10", false);
        older("6.4", false);
        older("6.3", true);
        older("5.14.4", true);
        older("6.3.3.B12", false);
        older("", true);
        older(null, true);
        older("user", true);
        older("99999999999", true);
        if (!Problem.LITTLE_MEMORY.stops || Problem.OLD_SYSTEM.stops || Problem.OTHER_PICO.stops || Problem.OTHER_META.stops)
            throw new AssertionError("what stops");
        System.out.println("HeadsetCheckTest: ok");
    }
}
