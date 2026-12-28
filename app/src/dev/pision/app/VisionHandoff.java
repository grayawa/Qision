// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

import android.os.Handler;
import android.os.Looper;

/**
 * Pision: PICO takes the front from visionOS, for its menu, its home or a sleeping display. gpu-host then holds
 * visionOS's work for the GPU for a moment, in which PICO's own starts (docs/vision/gpu.md). gpu-host ends
 * the hold by itself too, so that losing this activity or the display link cannot strand the guest. Main thread.
 */
final class VisionHandoff {
    private static final int HOLD_MS = 450;
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static final Runnable over = VisionHandoff::back;
    private static boolean held;

    static void away() {
        if (held || !DisplayLink.LOADED || !DisplayLink.handoff(HOLD_MS)) return;
        held = true;
        main.postDelayed(over, HOLD_MS);
    }

    private static void back() {
        if (!held) return;
        held = false;
        main.removeCallbacks(over);
        DisplayLink.handoff(0);
    }

    /** The session's display goes on or off. Any thread. */
    static void spaceFrame(boolean shown) {
        main.post(shown ? VisionHandoff::back : VisionHandoff::away);
    }

    private VisionHandoff() {}
}
