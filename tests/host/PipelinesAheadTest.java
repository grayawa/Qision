// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;
import java.util.concurrent.TimeUnit;

/** What PipelinesAhead reads of gpu-host's progress (reims-vgpu's graphics/precompile.rs). */
public final class PipelinesAheadTest {
    private static void check(String text, int... want) {
        int[] got = PipelinesAhead.progress(text);
        if (!Arrays.equals(got, want)) throw new AssertionError(text + ": " + Arrays.toString(got));
    }

    /** Exits on the given wait, or never. A completed progress file alone says nothing about exit. */
    private static void stop(int exits) throws InterruptedException {
        class Helper extends Process {
            int waits;
            boolean asked, forced;

            public void destroy() { asked = true; }
            public Process destroyForcibly() { forced = true; return this; }
            public boolean waitFor(long time, TimeUnit unit) {
                if (!asked || unit != TimeUnit.SECONDS || time != (forced ? 3 : 10)) throw new AssertionError();
                return ++waits == exits;
            }

            public int waitFor() { throw new AssertionError(); }
            public int exitValue() { throw new AssertionError(); }
            public InputStream getInputStream() { throw new AssertionError(); }
            public InputStream getErrorStream() { throw new AssertionError(); }
            public OutputStream getOutputStream() { throw new AssertionError(); }
        }
        Helper p = new Helper();
        if (PipelinesAhead.stop(p) != (exits != 0) || p.forced != (exits != 1)
                || p.waits != (exits == 1 ? 1 : 2)) throw new AssertionError("wait " + exits);
    }

    public static void main(String[] args) throws InterruptedException {
        stop(1);
        stop(2);
        stop(0);
        check("", (int[]) null);
        check("idle 0 0 0\n", (int[]) null);
        check("running 3 804 1\n", 3, 804, 0);
        check("stopped 5 804 0\n", 5, 804, 0);
        check("done 804 804 2\n", 804, 804, 1);
        check("done 0 0 0\n", 0, 0, 1);
        check("running 3 804", (int[]) null);
        check("running x 804 1", (int[]) null);
        System.out.println("PipelinesAheadTest: ok");
    }
}
