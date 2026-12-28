// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

/**
 * Pision: what a page of our own knows of the front, for the pace of visionOS's pictures while the session is
 * without the focus (app/xr/jni/xr_slow.h; docs/vision/gpu.md, "A slow pace without the focus"). The session
 * hears only that it lost the focus. That our page opened the file picker, came back from it or closed is a change of
 * the front too, and only the page knows of it.
 *
 * The page says what it is at each of its own resumes and pauses; the same thing said twice is one change, and the
 * host is told only while it runs, so that a page opened without visionOS loads nothing of the host's.
 */
final class VisionFront {
    private VisionFront() {}

    /** As kXfront* in xr_slow.h. */
    static final int NONE = 0, PAGE = 1, CHILD = 2, CLOSED = 3;

    private static int front = NONE;
    private static boolean host;

    /** The page is in front. */
    static void resumed() {
        say(PAGE);
    }

    /**
     * The page is not in front any more. began: it has started an activity itself since it was in front (the file
     * picker, another page of ours), which is what covers it. Else it closes itself, or something that is not ours
     * has the front.
     */
    static void paused(boolean began, boolean finishing) {
        say(after(began, finishing));
    }

    static int after(boolean began, boolean finishing) {
        return finishing ? CLOSED : began ? CHILD : NONE;
    }

    /** XrHost's: the session's thread runs, or does not any more. It hears what was said before it ran. */
    static synchronized void host(boolean runs) {
        host = runs;
        if (runs) XrHost.front(front);
    }

    private static synchronized void say(int now) {
        if (front == now) return;
        front = now;
        if (host) XrHost.front(now);
    }
}
