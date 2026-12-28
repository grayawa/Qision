// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/** AudioQuietStart keeps a starting visionOS silent, and lets it be heard once it runs. */
public final class AudioQuietStartTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        // A start as it was logged: gaps for six seconds, then steady audio, then the picture.
        AudioQuietStart q = new AudioQuietStart();
        q.onLink(0);
        for (long t = 10_000; t < 16_300; t += 10) {
            if (t % 240 == 0) q.onGap(t);
            check(q.gain(t) == 0, "silent while it starts");
        }
        for (long t = 17_700; t < 19_200; t += 10) check(q.gain(t) == 0, "silent before the picture");
        q.onPicture(true);
        float was = 0;
        for (long t = 19_200; t <= 19_200 + AudioQuietStart.FADE_MS; t += 10) {
            float gain = q.gain(t);
            check(gain >= was && gain - was < 0.06f, "comes up softly");
            was = gain;
        }
        check(was == 1, "in full after the fade");
        // Heard is heard: a gap or a hidden picture later changes nothing.
        q.onGap(30_000);
        q.onPicture(false);
        check(q.gain(30_000) == 1, "stays");

        // Gaps go on under the picture: a second after the last one.
        q = new AudioQuietStart();
        q.onLink(0);
        q.onPicture(true);
        q.onGap(100);
        check(q.gain(110) == 0, "a gap just now");
        q.onGap(900);
        check(q.gain(900 + AudioQuietStart.STEADY_MS - 1) == 0, "not yet steady");
        q.gain(900 + AudioQuietStart.STEADY_MS);
        check(q.gain(900 + AudioQuietStart.STEADY_MS + AudioQuietStart.FADE_MS) == 1, "steady");

        // They never end: heard all the same.
        q = new AudioQuietStart();
        q.onLink(0);
        q.onPicture(true);
        for (long t = 1000; t < 1000 + AudioQuietStart.LATEST_MS; t += 10) {
            q.onGap(t);
            check(q.gain(t) == 0, "gaps");
        }
        q.onGap(1000 + AudioQuietStart.LATEST_MS);
        q.gain(1000 + AudioQuietStart.LATEST_MS);
        check(q.gain(1000 + AudioQuietStart.LATEST_MS + AudioQuietStart.FADE_MS) == 1, "at the latest");

        // visionOS starts again: another link, silent again until the new picture.
        q.onPicture(false);
        q.onLink(60_000);
        check(q.gain(70_000) == 0, "the next start");
        // The display was off: the picture is there before the link.
        q.onPicture(true);
        q.onLink(80_000);
        check(q.gain(80_000) == 0 && q.gain(80_000 + AudioQuietStart.FADE_MS) == 1, "after a wake");
        System.out.println("AudioQuietStartTest: ok");
    }
}
