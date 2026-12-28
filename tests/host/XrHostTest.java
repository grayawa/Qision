// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.lang.reflect.Proxy;

/**
 * Whose session it is when Pision is left and opened again at once: Android may begin the new activity before it ends
 * the old one. With tests/host/xrhoststub.c in place of the native host (scripts/build-apk.sh).
 */
public final class XrHostTest {
    /** The session that runs, counted from 1; 0: none. */
    private static native int session();

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static XrHost.Listener activity() {
        return (XrHost.Listener) Proxy.newProxyInstance(XrHostTest.class.getClassLoader(),
                new Class<?>[] {XrHost.Listener.class}, (proxy, method, args) -> null);
    }

    private static boolean start(XrHost.Listener l) {
        return XrHost.start(null, l, true, null, null, false);
    }

    public static void main(String[] args) {
        check(XrHost.LOADED, "the stub is there");
        XrHost.Listener first = activity(), second = activity();
        check(start(first) && session() == 1, "the first has a session");
        check(start(second) && session() == 2, "the second has one of its own, not the first's");
        check(!XrHost.stop(first) && session() == 2, "the first ends, and the second's runs on");
        check(XrHost.stop(second) && session() == 0, "the second ends its own");
        check(!XrHost.stop(second), "once");
        check(start(first) && session() == 3 && XrHost.stop(first), "and it starts again");
        System.out.println("XrHostTest: ok");
    }
}
