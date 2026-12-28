// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;

import java.nio.ByteBuffer;

/**
 * The pictures of the host's own buttons (app/xr/jni/xr_buttons.h), drawn here for the fonts and the
 * languages. One picture: Home, Immersion and Leave side by side, in xr_buttons.h's order, as they are
 * above and looked at below. The third row has Home while a recentre waits for the head to come up, and Leave after a
 * press that was too short; the fourth, Leave filled, of which as much is shown as it has been held. Premultiplied RGBA.
 */
final class XrButtons {
    /** One button's pixels, in the proportions of XBTN_WIDTH and XBTN_HEIGHT; xr_host.c has the same, and the rows. */
    private static final int WIDTH = 500, HEIGHT = 200, LOOKS = 4;

    private static final int HOME = 0, IMMERSION = 1, LEAVE = 2;

    private static final int CALM = 0xCC30343C, CALM_LINE = 0x66FFFFFF, CALM_INK = 0xFFD8DCE2, DARK = 0xFF20242C;
    private static final int LIT = 0xF27C8798, WHITE = 0xFFFFFFFF;

    static ByteBuffer draw(Context c) {
        String[] words = {c.getString(R.string.vision_home), c.getString(R.string.xr_immersion), c.getString(R.string.xr_leave)};
        Bitmap all = Bitmap.createBitmap(words.length * WIDTH, LOOKS * HEIGHT, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(all);
        for (int i = 0; i < words.length; ++i) {
            final String below = i == HOME ? c.getString(R.string.xr_home_hold) : i == LEAVE ? c.getString(R.string.xr_leave_hold) : null;
            button(canvas, i * WIDTH, 0, words[i], below, i == IMMERSION, CALM, CALM_LINE, CALM_INK);
            button(canvas, i * WIDTH, HEIGHT, words[i], below, i == IMMERSION, LIT, WHITE, WHITE);
        }
        button(canvas, HOME * WIDTH, 2 * HEIGHT, c.getString(R.string.xr_home_ahead), null, false, WHITE, WHITE, DARK);
        button(canvas, LEAVE * WIDTH, 2 * HEIGHT, c.getString(R.string.xr_leave_hold), null, false, LIT, WHITE, WHITE);
        button(canvas, LEAVE * WIDTH, 3 * HEIGHT, words[LEAVE], c.getString(R.string.xr_leave_hold), false, WHITE, WHITE, DARK);
        ByteBuffer pixels = ByteBuffer.allocateDirect(all.getByteCount());
        all.copyPixelsToBuffer(pixels);
        all.recycle();
        return pixels;
    }

    /** below: a few smaller words under the others, or null. dial: the one that is held and moved, not pressed. */
    private static void button(Canvas canvas, int x, int y, String words, String below, boolean dial,
            int fill, int line, int ink) {
        final float inset = 5, radius = HEIGHT / 2f - inset;
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setColor(fill);
        canvas.drawRoundRect(x + inset, y + inset, x + WIDTH - inset, y + HEIGHT - inset, radius, radius, p);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(4);
        p.setColor(line);
        canvas.drawRoundRect(x + inset, y + inset, x + WIDTH - inset, y + HEIGHT - inset, radius, radius, p);
        p.setStyle(Paint.Style.FILL);
        p.setColor(ink);
        p.setTypeface(Typeface.DEFAULT_BOLD);
        p.setTextAlign(Paint.Align.CENTER);
        final float middle = y + HEIGHT / 2f;
        if (dial) {
            final float mark = 158;  // from the left edge to where the words begin
            words(canvas, p, words, x + (mark + WIDTH - 40) / 2, middle, 68, WIDTH - 40 - mark);
            dial(canvas, p, x + 88, middle + 8);
        } else if (below == null) {
            words(canvas, p, words, x + WIDTH / 2f, middle, 68, WIDTH - HEIGHT * 0.6f);
        } else {
            words(canvas, p, words, x + WIDTH / 2f, middle - 22, 64, WIDTH - HEIGHT * 0.6f);
            words(canvas, p, below, x + WIDTH / 2f, middle + 42, 36, WIDTH - HEIGHT * 0.8f);
        }
    }

    private static void words(Canvas canvas, Paint p, String words, float x, float middle, float size, float room) {
        p.setTextSize(size);
        final float needs = p.measureText(words);
        if (needs > room) p.setTextSize(size * room / needs);
        canvas.drawText(words, x, middle - (p.ascent() + p.descent()) / 2, p);
    }

    /** A round dial with its notch, and over it an arrow the way that is more: clockwise. */
    private static void dial(Canvas canvas, Paint p, float x, float y) {
        final float knob = 25, arc = 46;
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(7);
        p.setStrokeCap(Paint.Cap.ROUND);
        canvas.drawCircle(x, y, knob, p);
        canvas.drawLine(x, y - knob + 8, x, y - 6, p);
        canvas.drawArc(new RectF(x - arc, y - arc, x + arc, y + arc), 200, 125, false, p);
        // The head, at the arc's end and along it there.
        final double end = Math.toRadians(325);
        final float ex = x + arc * (float) Math.cos(end), ey = y + arc * (float) Math.sin(end);
        final float ax = -(float) Math.sin(end), ay = (float) Math.cos(end);
        final float tip = 16, back = 7, half = 14;
        Path head = new Path();
        head.moveTo(ex + ax * tip, ey + ay * tip);
        head.lineTo(ex - ax * back - ay * half, ey - ay * back + ax * half);
        head.lineTo(ex - ax * back + ay * half, ey - ay * back - ax * half);
        head.close();
        p.setStyle(Paint.Style.FILL);
        canvas.drawPath(head, p);
    }

    private XrButtons() {}
}
