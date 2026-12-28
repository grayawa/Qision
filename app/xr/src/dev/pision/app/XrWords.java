// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;

import java.nio.ByteBuffer;

/**
 * What the wearer sees while visionOS does not show (app/xr/jni/xr_scene.h): Pision's sign with a quiet line below
 * it as visionOS starts, and later a board that says what is wrong. Drawn here for the fonts and the languages. One
 * picture: each below the other, in the order of xr_scene.h's words, and for a first start how long it has taken so far, a
 * minute each. Premultiplied RGBA.
 */
final class XrWords {
    /** One text's pixels; xr_host.c has the same (WORDS_PIXELS_WIDE, WORDS_PIXELS_TALL). */
    private static final int WIDTH = 864, HEIGHT = 400;
    private static final int[][] WORDS = {
        null,  // the start
        {R.string.xr_silent, R.string.xr_silent_detail},
        {R.string.xr_lost, R.string.xr_lost_detail},
        null,  // the start after a hang (VisionHang)
    };

    /** After one minute, two, and so on; the last stays. xr_host.c has the same (WORDS_MINUTES). */
    private static final int MINUTES = 5;

    static ByteBuffer draw(Context c, boolean first) {
        final int rows = WORDS.length + (first ? MINUTES : 0);
        Bitmap all = Bitmap.createBitmap(WIDTH, rows * HEIGHT, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(all);
        for (int i = 0; i < WORDS.length; ++i) {
            if (WORDS[i] == null) start(c, canvas, i * HEIGHT, c.getString(i == 0 ? VisionEnded.bootLine(c) : R.string.xr_again));
            else board(canvas, i * HEIGHT, c.getString(WORDS[i][0]), c.getString(WORDS[i][1]));
        }
        for (int minute = 1; WORDS.length + minute <= rows; ++minute)
            start(c, canvas, (WORDS.length + minute - 1) * HEIGHT, minute == MINUTES ? c.getString(R.string.vision_boot_long)
                    : c.getString(R.string.vision_boot_minutes, minute));
        ByteBuffer pixels = ByteBuffer.allocateDirect(all.getByteCount());
        all.copyPixelsToBuffer(pixels);
        all.recycle();
        return pixels;
    }

    /** The sign as it is once its story is told (PisionBoot), and no board behind it. */
    private static void start(Context c, Canvas canvas, int y, String line) {
        final float unit = 3.2f;
        final int top = Math.round((PisionBoot.BOTTOM - PisionBoot.TOP) * unit) + 56, margin = 56;
        new PisionBoot(c).draw(canvas, WIDTH / 2f, y + 16 - PisionBoot.TOP * unit, unit, PisionBoot.INTRO);
        for (float size = 32; ; size -= 2) {
            StaticLayout words = lines(line, size, false, 0xFFC9CED6, WIDTH - 2 * margin);
            if (top + words.getHeight() > HEIGHT - 8 && size > 14) continue;
            canvas.save();
            canvas.translate(margin, y + top);
            words.draw(canvas);
            canvas.restore();
            return;
        }
    }

    private static void board(Canvas canvas, int y, String title, String detail) {
        final float inset = 4;
        final int margin = 56;
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setColor(0xD9202329);
        canvas.drawRoundRect(inset, y + inset, WIDTH - inset, y + HEIGHT - inset, 48, 48, p);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(3);
        p.setColor(0x40FFFFFF);
        canvas.drawRoundRect(inset, y + inset, WIDTH - inset, y + HEIGHT - inset, 48, 48, p);
        // Smaller until it fits: some languages need more room.
        for (float size = 1; ; size -= 0.08f) {
            StaticLayout head = lines(title, 50 * size, true, Color.WHITE, WIDTH - 2 * margin);
            StaticLayout body = lines(detail, 34 * size, false, 0xFFC9CED6, WIDTH - 2 * margin);
            final int gap = Math.round(22 * size), tall = head.getHeight() + gap + body.getHeight();
            if (tall > HEIGHT - 48 && size > 0.4f) continue;
            canvas.save();
            canvas.translate(margin, y + (HEIGHT - tall) / 2f);
            head.draw(canvas);
            canvas.translate(0, head.getHeight() + gap);
            body.draw(canvas);
            canvas.restore();
            return;
        }
    }

    private static StaticLayout lines(String text, float size, boolean bold, int color, int width) {
        TextPaint p = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        p.setTextSize(size);
        p.setColor(color);
        if (bold) p.setTypeface(Typeface.DEFAULT_BOLD);
        return StaticLayout.Builder.obtain(text, 0, text.length(), p, width)
                .setAlignment(Layout.Alignment.ALIGN_CENTER).setLineSpacing(0, 1.12f).build();
    }

    private XrWords() {}
}
