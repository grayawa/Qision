// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.util.List;

/** The shared logs take from Android's log the lines of Pision's own tags, and of no other. */
public final class LogShareTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    public static void main(String[] args) {
        List<String> command = LogShare.logcatCommand();
        int only = command.indexOf("-s");
        check(command.get(0).equals("logcat") && command.contains("-d"), "it ends by itself: " + command);
        check(only > 0, "every tag that is not named is left out: " + command);
        List<String> named = command.subList(only + 1, command.size());
        for (String tag : new String[] {"PisionXR", "iDroid", "AndroidRuntime", "libc", "DEBUG"})
            check(named.contains(tag + ":V"), tag + " is there");
        check(named.size() == LogShare.TAGS.length, "nothing beside the list: " + named);
        for (String one : named)
            check(one.matches("[A-Za-z.]+:V"), "a tag by its name, no pattern that lets others in: " + one);
        System.out.println("LogShareTest: ok");
    }
}
