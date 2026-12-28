// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;

/**
 * Pision's boot picture, what the panel shows while the guest is not there yet: the mark of the
 * app's icon (ic_launcher_foreground.xml, its only drawing), without the icon's ground. It rises
 * into place as it fades in, and stays.
 *
 * It takes the place of iDroid's BootAnimation, whose picture is that project's sign
 * (TRADEMARKS.md), with the same interface (PanelView). The picture is a function of the time
 * alone and is drawn in the units of the icon's canvas: its middle at the origin, y growing
 * downwards.
 */
final class PisionBoot {
    /** Seconds after which the story has been told; from then on the picture holds still. */
    static final float INTRO = 1.2f;
    /** The width the panel fits to its splash, and how far the picture reaches above and below. */
    static final float WIDTH = 66, TOP = -26, BOTTOM = 27;

    private static final int CANVAS = 108;     // the icon's, the mark in its middle
    private static final float IN = 0.6f;      // seconds until the mark is in its place
    private static final float RISE = 10;

    private final Drawable mark;

    PisionBoot(Context c) {
        mark = c.getDrawable(R.drawable.ic_launcher_foreground).mutate();  // its alpha is its own
        mark.setBounds(0, 0, CANVAS, CANVAS);
    }

    /** Draws the picture at `t` seconds, its origin at (cx, cy), `unit` pixels to a unit. */
    void draw(Canvas c, float cx, float cy, float unit, float t) {
        float left = 1 - Math.max(0, Math.min(1, t / IN));
        float in = 1 - left * left * left;
        c.save();
        c.translate(cx, cy);
        c.scale(unit, unit);
        c.translate(-CANVAS / 2f, -CANVAS / 2f + RISE * (1 - in));
        mark.setAlpha(Math.round(255 * in));
        mark.draw(c);
        c.restore();
    }
}
