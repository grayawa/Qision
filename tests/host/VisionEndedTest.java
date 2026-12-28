// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/** When VisionEnded says that the headset ran out of memory: for that reason only, and not for long. */
public final class VisionEndedTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        final int lowMemory = 3, crash = 4, userRequested = 10;  // ApplicationExitInfo's
        final long now = 1_800_000_000_000L;
        check(VisionEnded.recent(lowMemory, now - 1500, now), "just ended");
        check(VisionEnded.recent(lowMemory, now - VisionEnded.RECENT_MS, now), "an hour ago");
        check(!VisionEnded.recent(lowMemory, now - VisionEnded.RECENT_MS - 1, now), "too long ago");
        check(!VisionEnded.recent(lowMemory, now + 5000, now), "the clock was set back");
        check(!VisionEnded.recent(crash, now - 1500, now), "a crash");
        check(!VisionEnded.recent(userRequested, now - 1500, now), "ended by the user");
        System.out.println("VisionEndedTest: ok");
    }
}
