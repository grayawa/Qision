// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import dev.pision.app.VisionFailure.Reason;

/** Which cause of a failed start is told where several hold. */
public final class VisionFailureTest {
    private static final long MUCH = 40_000_000_000L;

    private static void check(Reason got, Reason wanted) {
        if (got != wanted) throw new AssertionError(got + ", not " + wanted);
    }

    public static void main(String[] args) {
        check(VisionFailure.reason(true, true, 0, true, true, true, true), Reason.NO_PICTURE);
        check(VisionFailure.reason(false, true, 0, true, true, true, true), Reason.PROCESS_LIMIT);
        check(VisionFailure.reason(false, false, VisionFailure.ROOM - 1, true, true, true, true), Reason.NO_ROOM);
        check(VisionFailure.reason(false, false, MUCH, true, true, true, false), Reason.UNPREPARED);
        check(VisionFailure.reason(false, false, MUCH, true, false, true, false), Reason.GPU);
        check(VisionFailure.reason(false, false, MUCH, true, false, false, true), Reason.LITTLE_MEMORY);
        check(VisionFailure.reason(false, false, MUCH, false, false, false, true), Reason.ENDED);
        check(VisionFailure.reason(false, false, MUCH, false, false, false, false), Reason.NOT_STARTED);
        System.out.println("VisionFailureTest: ok");
    }
}
