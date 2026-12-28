// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

/** VisionHang ends a hung visionOS never twice within five minutes. */
public final class VisionHangTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        final long now = 3_600_000;
        check(VisionHang.may(-1, now), "never before");
        check(!VisionHang.may(now, now), "just now");
        check(!VisionHang.may(now - VisionHang.APART_MS + 1, now), "less than five minutes ago");
        check(VisionHang.may(now - VisionHang.APART_MS, now), "five minutes ago");
        check(VisionHang.may(now + 1, now), "before the headset was restarted");
        System.out.println("VisionHangTest: ok");
    }
}
