// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

/**
 * Pision: the crown of this headset as visionOS's Digital Crown. Android has it as a rotary
 * encoder and gives its turns to the window in front, unless the system keeps them for itself;
 * what a notch is to visionOS, ikernel knows (kernel/vision_input.h, Crown). Only the turns are taken:
 * the crown's keys (Home, the volume) stay PICO's own.
 */
final class VisionCrown {
    private static final String TAG = "PisionCrown";

    private VisionCrown() {}

    /** A window's generic motion event. True if it was the crown's. */
    static boolean motion(MotionEvent e, PanelLink link) {
        if (!e.isFromSource(InputDevice.SOURCE_ROTARY_ENCODER) || e.getActionMasked() != MotionEvent.ACTION_SCROLL)
            return false;
        float notches = e.getAxisValue(MotionEvent.AXIS_SCROLL);
        for (int i = 0; i < e.getHistorySize(); ++i)
            notches += e.getHistoricalAxisValue(MotionEvent.AXIS_SCROLL, i);
        Log.i(TAG, "turned" + (link == null ? ", and nobody to tell" : ""));
        if (link != null) link.crown(notches);
        return true;
    }

    /** The log says which of the crown's keys reach a window; nothing is taken. */
    static void key(KeyEvent e) {
        InputDevice from = e.getRepeatCount() == 0 ? e.getDevice() : null;
        if (from != null && from.supportsSource(InputDevice.SOURCE_ROTARY_ENCODER))
            Log.i(TAG, KeyEvent.keyCodeToString(e.getKeyCode())
                    + (e.getAction() == KeyEvent.ACTION_DOWN ? " down" : " up"));
    }
}
