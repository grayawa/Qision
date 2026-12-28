// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.File;
import java.nio.file.Files;

/** When visionOS opens its apps again, and what that does to the files beside its root. */
public final class VisionRestoreTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    /** One start with a list of open apps there: whether visionOS still finds it. */
    private static boolean kept(File home, File apps) throws Exception {
        if (!apps.exists()) check(apps.createNewFile(), "the list");
        boolean went = VisionRestore.prepare(home);
        check(went != apps.exists(), "it says whether the list went");
        return !went;
    }

    public static void main(String[] args) throws Exception {
        File home = Files.createTempDirectory("vision-restore").toFile();
        File apps = new File(home, VisionRestore.APPS), keep = new File(home, "vision-keep-apps");
        File beside = new File(apps.getParentFile(), "SoftwareInstallIdentifier.bin");
        check(!VisionRestore.prepare(home), "no list");  // the first start: no list, and not even its folder
        VisionRestore.ended(home);
        check(apps.getParentFile().mkdirs() && beside.createNewFile(), "the root");

        check(!kept(home, apps), "the Home View alone after a proper end");
        check(!kept(home, apps), "and after any other");
        VisionRestore.ended(home);
        check(keep.createNewFile(), "the switch");
        check(kept(home, apps), "with the switch the apps come back after a proper end");
        check(!kept(home, apps), "and not after any other");
        check(!kept(home, apps), "nor after a second one");
        VisionRestore.ended(home);
        check(kept(home, apps), "a proper end again");
        VisionRestore.ended(null);
        VisionRestore.ended(home);
        VisionRestore.ended(home);

        check(beside.isFile() && apps.delete() && keep.delete(), "nothing else goes");
        for (File f = beside; !f.equals(home.getParentFile()); f = f.getParentFile()) check(f.delete(), "tidy " + f);
        System.out.println("VisionRestoreTest: ok");
    }
}
