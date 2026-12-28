// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/**
 * When visionOS's sound begins to be heard ({@link AudioLink}). While it starts, its audio comes slower than it is
 * played and breaks off several times a second: that is a noise, not a sound. So a link is silent until visionOS's
 * picture has shown and its audio has had no gap for a second, and then comes up softly. A picture that shows for
 * long without that brings the sound all the same. Once heard, a link stays so.
 */
final class AudioQuietStart {
    /** So long without a gap, and the audio runs. */
    static final int STEADY_MS = 1000;
    /** So long after the picture came the sound is heard, gaps or not. */
    static final int LATEST_MS = 5000;
    /** From silence to full, with no click. */
    static final int FADE_MS = 200;

    private static final long NEVER = -1;
    private boolean picture;
    private long pictureAt = NEVER, gapAt = NEVER, heardAt = NEVER;

    /** A link begins: another start of visionOS, or the same one after the display was off. */
    synchronized void onLink(long nowMs) {
        pictureAt = gapAt = heardAt = NEVER;
    }

    synchronized void onPicture(boolean shows) {
        picture = shows;
        if (!shows) pictureAt = NEVER;
    }

    /** The audio had broken off, and goes on now. */
    synchronized void onGap(long nowMs) {
        gapAt = nowMs;
    }

    /** How loud it is now, 0 to 1. */
    synchronized float gain(long nowMs) {
        if (heardAt == NEVER) {
            if (!picture) return 0f;
            if (pictureAt == NEVER) pictureAt = nowMs;
            boolean steady = gapAt == NEVER || nowMs - gapAt >= STEADY_MS;
            if (!steady && nowMs - pictureAt < LATEST_MS) return 0f;
            heardAt = nowMs;
        }
        return Math.min(1f, (nowMs - heardAt) / (float) FADE_MS);
    }
}
