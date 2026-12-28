// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/**
 * Pision: a start of visionOS that hangs while every one of its processes lives. Nothing else ends it, and its wearer would
 * see the start picture for ever, with no way to the logs. Only the time counts in which Pision is in front: visionOS shows
 * no Home View to a headset that nobody wears. The slowest start, the first, took about 4 minutes.
 */
final class SlowStart {
    static final long MOST_MS = 10 * 60_000;
    /** Between two looks no more than this counts: the headset slept. */
    private static final long LOOK_MS = 1000;
    private long waited, last;  // last: 0, no look yet

    private static int boot;  // the start that so far is of
    private static long soFar, looked;

    /**
     * For how many whole minutes start `of` (Kernel.generation) has run in front of its wearer, for the words of a first
     * start. Unlike the time of `over` it goes on where another activity left it: Pision closed and opened again goes on
     * with the same start. Main thread.
     */
    static int minutes(int of, long now, boolean front) {
        if (of != boot) soFar = looked = 0;
        boot = of;
        if (front && looked != 0) soFar += Math.min(now - looked, LOOK_MS);
        looked = now;
        return (int) (soFar / 60_000);
    }

    /** At each look, now in milliseconds of uptime. Whether the start has had its time; said once, then it begins anew. */
    boolean over(long now, boolean front, boolean up) {
        if (up) waited = 0;
        else if (front && last != 0) waited += Math.min(now - last, LOOK_MS);
        last = now;
        if (waited < MOST_MS) return false;
        waited = 0;
        return true;
    }
}
