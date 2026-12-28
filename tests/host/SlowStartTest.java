// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/** When a start of visionOS that never shows its Home View is given up. */
public final class SlowStartTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    /** Looks four times a second for so long; when it was over, in milliseconds, or -1. */
    private static long run(SlowStart s, long from, long ms, boolean front) {
        for (long t = 0; t <= ms; t += 250) if (s.over(from + t, front, false)) return t;
        return -1;
    }

    public static void main(String[] args) {
        final long most = SlowStart.MOST_MS;
        check(most > 2 * 229_000, "the slowest first start seen took 229 s");
        check(run(new SlowStart(), 5000, 2 * most, true) == most, "over after its time");
        check(run(new SlowStart(), 5000, 5 * most, false) == -1, "not while Pision is not in front");

        SlowStart s = new SlowStart();
        check(run(s, 0, most - 1000, true) == -1, "not yet");
        check(!s.over(most + 3_600_000, true, false), "an hour of sleep is no hour of waiting");
        check(!s.over(most + 3_601_000, true, true), "the Home View has come");
        check(run(s, most + 3_601_250, most - 1000, true) == -1, "a restart has its own time");
        check(run(s, 3 * most + 3_601_250, 2000, true) >= 0, "and an end");
        check(run(s, 5 * most + 3_601_250, 2000, true) == -1, "said once");

        // How long a first start has run, over an activity that was closed and another opened.
        long t = 1000;
        for (long end = t + 90_000; t < end; t += 250) SlowStart.minutes(1, t, true);
        check(SlowStart.minutes(1, t, true) == 1, "a minute and a half");
        t += 3_600_000;
        check(SlowStart.minutes(1, t, true) == 1, "an hour in which nobody looked");
        for (long end = t + 40_000; t < end; t += 250) SlowStart.minutes(1, t, true);
        check(SlowStart.minutes(1, t, true) == 2, "the same start goes on");
        for (long end = t + 90_000; t < end; t += 250) SlowStart.minutes(1, t, false);
        check(SlowStart.minutes(1, t, true) == 2, "not while Pision is not in front");
        check(SlowStart.minutes(2, t, true) == 0, "another start");
        System.out.println("SlowStartTest: ok");
    }
}
