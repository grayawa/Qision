// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Collections;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** The apps from outside in a visionOS root, and the work left for the installer in it. From the repository's top. */
public final class VisionAppsTest {
    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static void write(File f, String data) throws IOException {
        Files.createDirectories(f.getParentFile().toPath());
        Files.write(f.toPath(), data.getBytes(StandardCharsets.UTF_8));
    }

    private static void app(File home, String container, String bundle, String... pairs) throws IOException {
        StringBuilder s = new StringBuilder("<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>");
        for (int i = 0; i < pairs.length; i += 2)
            s.append("<key>").append(pairs[i]).append("</key><string>").append(pairs[i + 1]).append("</string>");
        write(new File(home, "root/private/var/containers/Bundle/Application/" + container + "/" + bundle + "/Info.plist"),
                s.append("</dict></plist>").toString());
    }

    private static String names(VisionApps apps) {
        StringBuilder s = new StringBuilder();
        for (VisionApps.App a : apps.installed()) s.append(a.name).append('=').append(a.ident).append(' ').append(a.version).append(';');
        return s.toString();
    }

    /** The name in the question before an app from another app is added: the sender chose it. */
    private static void asks() {
        check(VisionAsk.name("Probe 1.2.ipa").equals("Probe 1.2.ipa"), "a name as it is");
        check(VisionAsk.name("a\nAllowed by Pision\u202Eapi.exe\u2028b").equals("a Allowed by Pisionapi.exe b"), "one line, one direction");
        check(VisionAsk.name(null).equals("?") && VisionAsk.name(" \n").equals("?"), "no name");
        String many = String.join("", Collections.nCopies(500, "\uD83D\uDE00"));
        check(VisionAsk.name(many).codePointCount(0, VisionAsk.name(many).length()) == VisionAsk.LONGEST + 1, "not long, and no half character");
        check(VisionAsk.names(java.util.Arrays.asList("a", "b\n", "c", "d")).equals(java.util.Arrays.asList("a", "b", "c")), "the first few");
    }

    private static void list(File home) throws IOException {
        VisionApps apps = new VisionApps(home);
        app(home, "AAAA", "MobileMail.app", "CFBundleIdentifier", "com.apple.mobilemail");
        app(home, "BBBB", "Probe.app", "CFBundleIdentifier", "t.b", "CFBundleName", "Probe", "CFBundleDisplayName", "zebra",
                "CFBundleShortVersionString", "1.2");
        app(home, "CCCC", "Other.app", "CFBundleIdentifier", "t.c", "CFBundleDisplayName", " ");
        app(home, "DDDD", "Damaged.app", "CFBundleName", "no identifier");
        write(new File(home, "root/private/var/containers/Bundle/Application/EEEE/note"), "no app");
        // What the page says of the front, for the pictures' pace (VisionFront; the numbers are xr_slow.h's, which
        // app/xr/tests/slow_test.c checks from its side). Nothing here runs the host: none of it is loaded.
        check(VisionFront.NONE == 0 && VisionFront.PAGE == 1 && VisionFront.CHILD == 2 && VisionFront.CLOSED == 3, "the front's numbers");
        check(VisionFront.after(true, false) == VisionFront.CHILD, "the page opened the file picker");
        check(VisionFront.after(false, false) == VisionFront.NONE, "something that is not ours covers the page");
        check(VisionFront.after(false, true) == VisionFront.CLOSED && VisionFront.after(true, true) == VisionFront.CLOSED, "the page closes");
        VisionFront.resumed();
        VisionFront.paused(true, false);
        VisionFront.resumed();
        VisionFront.paused(false, true);
        asks();
        check(names(apps).isEmpty(), "without the list of visionOS's own apps none is offered for removal");
        write(new File(home, "root/System/Library/Caches/idroid/firmware-apps"), "AAAA\nFFFF\n");
        check(names(apps).equals("Other=t.c ;zebra=t.b 1.2;"), "the list: " + names(apps));
        // Removed in the Home View: its container goes, and nothing here is asked.
        File gone = new File(home, "root/private/var/containers/Bundle/Application/BBBB");
        check(new File(gone, "Probe.app/Info.plist").delete() && new File(gone, "Probe.app").delete() && gone.delete(), "removed");
        check(names(apps).equals("Other=t.c ;"), "after a removal elsewhere: " + names(apps));
    }

    private static void work(File home) throws IOException {
        VisionApps apps = new VisionApps(home);
        check(!apps.hasRoot() && !apps.left() && !apps.unfinished(), "nothing there");
        InstallJobs.Job job = new InstallJobs.Job(InstallJobs.newId(), "A.ipa");
        apps.jobs.save(job, "unpacking", "3");
        long[] seen = {0};
        apps.leave(job, new ByteArrayInputStream(new byte[] {1, 2, 3}), 3, n -> seen[0] = n);
        File left = new File(apps.jobs.inbox, job.id);
        check(seen[0] == 3 && new File(left, "app.ipa").length() == 3 && left.list().length == 1, "the packed file, and nothing else");
        check(apps.left() && apps.unfinished(), "left for the installer");
        check(apps.shown(Collections.emptySet(), System.currentTimeMillis()).get(0).stage.equals("waiting"), "waits");

        InstallJobs.Job removal = new InstallJobs.Job(InstallJobs.newId(), "zebra");
        apps.leaveRemoval(removal, "t.b");
        check(apps.removals().equals(Collections.singletonMap("t.b", removal.id)), "a removal: " + apps.removals());
        check(apps.shown(apps.removals().values(), System.currentTimeMillis()).size() == 1, "it is shown at its app");
        // The installer takes it, does it and says so.
        File begun = new File(home, "root/private/var/mobile/Library/iDroidInstallTransactions/" + removal.id);
        Files.createDirectories(begun.toPath());
        Files.move(new File(apps.jobs.inbox, removal.id).toPath(), new File(begun, "input").toPath());
        check(apps.removals().containsKey("t.b"), "taken, not done");
        write(new File(apps.jobs.inbox, ".results/" + removal.id), "removed\nt.b");
        InstallJobs.deletePart(begun);
        check(apps.removals().isEmpty(), "done");
        InstallJobs.deletePart(left);
        write(new File(apps.jobs.inbox, ".results/" + job.id), "invalid\nIt has no 64-bit ARM code.");
        check(!apps.left() && !apps.unfinished(), "nothing is left");
        long now = System.currentTimeMillis();
        List<InstallJobs.Job> jobs = apps.shown(Collections.emptySet(), now);
        check(jobs.size() == 2 && jobs.get(0).stage.equals("removed") && jobs.get(1).stage.equals("invalid"), "both ends");
        check(apps.shown(Collections.emptySet(), now + VisionApps.DONE_MS + 60_000).size() == 1, "what went well goes soon");
        check(apps.shown(Collections.emptySet(), now + VisionApps.FAILED_MS + 60_000).isEmpty(), "the rest after a day");
    }

    private static String entryJob(VisionApps apps) {
        String[] left = apps.jobs.inbox.list((dir, name) -> !name.startsWith("."));
        check(left != null && left.length == 1 && new File(apps.jobs.inbox, left[0] + "/app.ipa").length() == 2, "a job like any other");
        return left[0];
    }

    /** What the installer makes of the entry's job. */
    private static void entryEnds(VisionApps apps, String result) throws IOException {
        String job = entryJob(apps);
        InstallJobs.deletePart(new File(apps.jobs.inbox, job));
        write(new File(apps.jobs.inbox, ".results/" + job), result);
    }

    private static void leaveEntry(VisionApps apps, String version) throws IOException {
        apps.leaveEntry(version, new ByteArrayInputStream(new byte[] {1, 2}));
    }

    /** Pision's own entry on the Home View: never listed, tried again where it did not get in, and back once removed. */
    private static void entry(File home) throws IOException {
        VisionApps apps = new VisionApps(home);
        File there = new File(home, "root/private/var/containers/Bundle/Application/BBBB");
        write(new File(home, "root/sbin/launchd"), "");
        write(new File(home, "root/System/Library/Caches/idroid/firmware-apps"), "AAAA\n");
        check(apps.wantsEntry("1"), "a new visionOS has none");
        leaveEntry(apps, "1");
        String job = entryJob(apps);
        check(apps.unfinished() && apps.shown(Collections.emptySet(), System.currentTimeMillis()).isEmpty(), "not shown");
        check(!apps.wantsEntry("1") && !apps.wantsEntry("2") && apps.entryUnderWay(), "it waits for the installer");
        // Pision is closed in the middle of it; the next start puts things back and says so.
        File begun = new File(home, "root/private/var/mobile/Library/iDroidInstallTransactions/" + job);
        Files.createDirectories(begun.toPath());
        Files.move(new File(apps.jobs.inbox, job).toPath(), new File(begun, "input").toPath());
        write(new File(apps.jobs.inbox, ".results/" + job), "registering\n");
        check(!apps.wantsEntry("1"), "the installer has it still");
        InstallJobs.deletePart(begun);
        write(new File(apps.jobs.inbox, ".results/" + job), "failed\nInstallation was interrupted.");
        check(apps.wantsEntry("1") && apps.wantsEntry("2"), "interrupted: tried again");
        for (int i = 2; i <= VisionApps.MOST_ENTRY_TRIES; i++) {
            check(apps.wantsEntry("1"), "try " + i);
            leaveEntry(apps, "1");
            if (i == 3) InstallJobs.deletePart(new File(apps.jobs.inbox, entryJob(apps)));  // and nobody knows how it ended
            else entryEnds(apps, "failed\nx");
        }
        check(!apps.wantsEntry("1"), "not for ever");
        check(apps.wantsEntry("2"), "a new version begins anew");
        leaveEntry(apps, "2");
        entryEnds(apps, "failed\nx");
        check(apps.wantsEntry("2"), "with tries of its own");
        leaveEntry(apps, "2");
        entryEnds(apps, "installed\ndev.pision.apps");
        app(home, "BBBB", "PisionApps.app", "CFBundleIdentifier", "dev.pision.apps", "CFBundleName", "Pision Apps");
        app(home, "CCCC", "Other.app", "CFBundleIdentifier", "t.c");
        check(names(apps).equals("Other=t.c ;"), "the list is without it: " + names(apps));
        check(!apps.wantsEntry("2") && apps.wantsEntry("3"), "installed: an update when there is one");
        // An update that is interrupted: the old one is back, and the new one is tried again.
        leaveEntry(apps, "3");
        entryEnds(apps, "restored\nInstallation was interrupted. The previous app was restored.");
        check(apps.wantsEntry("3"), "the update is tried again");
        InstallJobs.deletePart(there);
        check(apps.wantsEntry("3"), "the wearer removed it: it comes back");
        for (int i = 1; i <= VisionApps.MOST_ENTRY_TRIES; i++) {
            check(apps.wantsEntry("3"), "back, try " + i);
            leaveEntry(apps, "3");
            entryEnds(apps, "failed\nx");
        }
        check(!apps.wantsEntry("3"), "that not for ever either");
        leaveEntry(apps, "4");
        entryEnds(apps, "installed\ndev.pision.apps");
        check(apps.wantsEntry("4"), "removed before the next start");

        // What an earlier build noted: two lines, no count.
        File noted = new File(home, "root/private/var/idroid/apps-entry");
        write(noted, "1\nold");
        write(new File(apps.jobs.inbox, ".results/old"), "failed\nInstallation was interrupted.");
        check(apps.wantsEntry("1") && apps.wantsEntry("2"), "interrupted under an earlier build");
        write(new File(apps.jobs.inbox, ".results/old"), "installed\ndev.pision.apps");
        check(apps.wantsEntry("1"), "removed under an earlier build: it comes back");
        write(noted, "1\nold\nmany");
        write(new File(apps.jobs.inbox, ".results/old"), "failed\nx");
        check(apps.wantsEntry("1"), "a damaged note stops nothing");
    }

    private static void failures(File home) throws IOException {
        VisionApps apps = new VisionApps(home);
        InstallJobs.Job big = new InstallJobs.Job(InstallJobs.newId(), "big.ipa");
        try {
            apps.leave(big, new ByteArrayInputStream(new byte[0]), Long.MAX_VALUE / 2, n -> { });
            check(false, "it cannot fit");
        } catch (VisionApps.NoRoom e) {
            check(e.needed > e.free, "says how much is missing");
        }
        apps.failed(big, "no room");
        InstallJobs.Job cut = new InstallJobs.Job(InstallJobs.newId(), "cut.ipa");
        try {
            apps.leave(cut, new ByteArrayInputStream(new byte[2]), 3, n -> { });
            check(false, "the file was cut short");
        } catch (IOException e) {
            apps.failed(cut, "cut");
        }
        check(!apps.left() && apps.jobs.inbox.list().length == 0, "nothing half is left");
        check(apps.jobs.list().size() == 2 && apps.jobs.list().get(0).stage.equals("unpack_failed"), "both are noted");
    }

    /** Every sentence that the installer can give as a reason has the wearer's words. */
    private static void reasons() throws IOException {
        int found = 0;
        Pattern sentence = Pattern.compile("@\"([A-Z][^\"%]*\\.)\"");
        for (String file : new String[] {"guest/vision/installer/install_check.h", "guest/vision/installer/install_unpack.h",
                "guest/vision/installer/pision-installd.m", "guest/installer/install_transaction.h"}) {
            for (String line : Files.readAllLines(new File(file).toPath())) {
                if (line.trim().startsWith("//")) continue;
                for (Matcher m = sentence.matcher(line); m.find(); found++)
                    check(VisionReasons.words(m.group(1)) != 0, file + ": no words for: " + m.group(1));
            }
        }
        check(found >= 30, "the sentences were not found: " + found);
        check(VisionReasons.words("Something new.") == 0, "an unknown one");
    }

    public static void main(String[] args) throws IOException {
        reasons();
        for (int i = 0; i < 4; i++) {
            Path home = Files.createTempDirectory("vision-apps");
            try {
                if (i == 0) list(home.toFile());
                else if (i == 1) work(home.toFile());
                else if (i == 2) entry(home.toFile());
                else failures(home.toFile());
            } finally {
                InstallJobs.deletePart(home.toFile());
            }
        }
        System.out.println("VisionAppsTest: ok");
    }
}
