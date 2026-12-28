// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * Pision: the apps from outside in a visionOS root, and the work left there for the installer in it
 * (guest/vision/installer/pision-installd.m). Files only, so that it is tested on a computer; VisionInstall has
 * the part that needs Android.
 *
 * The apps are read from the disk each time, not remembered: one that was removed in the Home View is gone here too.
 */
final class VisionApps {
    private static final String CONTAINERS = "root/private/var/containers/Bundle/Application";
    /** fwprep's (firmware_apps.go): the containers of visionOS's own apps, which lie beside the others. */
    private static final String FIRMWARE_APPS = "root/System/Library/Caches/idroid/firmware-apps";
    private static final String BEGUN = "root/private/var/mobile/Library/iDroidInstallTransactions";
    private static final String PACKED = "app.ipa", REMOVE = "Remove";
    /** Pision's own app on the Home View (guest/vision/apps): it opens the page, so it is not in the page's list. */
    private static final String ENTRY = "dev.pision.apps";
    /** In the root, so that a new visionOS gets the entry anew: what is remembered of it (entryLeft). */
    private static final String ENTRY_LEFT = "root/private/var/idroid/apps-entry";
    /** So many times one version of the entry is left: once at a start, and at one that first puts an interrupted one back. */
    static final int MOST_ENTRY_TRIES = 5;
    /** What the installer keeps free (install_check.h, kKeepFree). */
    static final long KEEP_FREE = 300L << 20;
    /** How long the page shows how a job ended: done, or not. */
    static final long DONE_MS = 10 * 60_000L, FAILED_MS = 24 * 3_600_000L;
    private static final int MOST_INFO = 4 << 20;

    static final class App {
        final String ident, name, version;

        App(String ident, String name, String version) {
            this.ident = ident;
            this.name = name;
            this.version = version;
        }
    }

    /** What is left of a file that does not fit. */
    static final class NoRoom extends IOException {
        final long needed, free;

        NoRoom(long needed, long free) {
            super("needs " + needed + " bytes, " + free + " are free");
            this.needed = needed;
            this.free = free;
        }
    }

    interface Progress {
        void copied(long bytes);
    }

    final File home;
    final InstallJobs jobs;

    VisionApps(File home) {
        this.home = home;
        jobs = new InstallJobs(home);
    }

    /** Nothing may make a root again that was deleted. */
    boolean hasRoot() {
        return new File(home, "root/sbin/launchd").exists();
    }

    // ---- what is there ----

    /** The apps that are not visionOS's own, by name. None while it is not known which are its own. */
    List<App> installed() {
        List<App> out = all();
        out.removeIf(a -> a.ident.equals(ENTRY));
        return out;
    }

    private List<App> all() {
        List<App> out = new ArrayList<>();
        Set<String> own = new HashSet<>();
        try {
            own.addAll(Arrays.asList(new String(Files.readAllBytes(new File(home, FIRMWARE_APPS).toPath()),
                    StandardCharsets.UTF_8).split("\\s+")));
        } catch (IOException e) {
            return out;
        }
        File[] containers = new File(home, CONTAINERS).listFiles();
        if (containers != null) for (File c : containers) {
            File[] inside = own.contains(c.getName()) ? null : c.listFiles();
            if (inside != null) for (File bundle : inside) {
                App app = bundle.getName().endsWith(".app") ? app(bundle) : null;
                if (app != null) out.add(app);
            }
        }
        out.sort((a, b) -> {
            int by = a.name.compareToIgnoreCase(b.name);
            return by != 0 ? by : a.ident.compareTo(b.ident);
        });
        return out;
    }

    private static App app(File bundle) {
        File info = new File(bundle, "Info.plist");
        if (!Files.isRegularFile(info.toPath(), LinkOption.NOFOLLOW_LINKS) || info.length() > MOST_INFO) return null;
        Map<String, String> values;
        try {
            values = IpaPayload.read(Files.readAllBytes(info.toPath()));
        } catch (IOException e) {
            return null;  // removed at this moment
        }
        String ident = values == null ? null : values.get("CFBundleIdentifier");
        if (ident == null || ident.isEmpty()) return null;
        String name = bundle.getName().substring(0, bundle.getName().length() - 4);
        for (String key : new String[] {"CFBundleName", "CFBundleDisplayName"}) {
            String v = values.get(key);
            if (v != null && !v.trim().isEmpty()) name = v.trim();
        }
        String version = values.get("CFBundleShortVersionString");
        return new App(ident, name, version == null ? "" : version);
    }

    // ---- leaving work ----

    /** Copies the file, as it is, into a job of the installer's, which checks and unpacks it. */
    void leave(InstallJobs.Job job, InputStream in, long size, Progress progress) throws IOException {
        File part = part(job);
        long free = part.getUsableSpace();
        if (size > 0 && free < size + KEEP_FREE) throw new NoRoom(size + KEEP_FREE, free);
        try (OutputStream out = new FileOutputStream(new File(part, PACKED))) {
            byte[] buf = new byte[1 << 18];
            for (int n; (n = in.read(buf)) > 0; ) {
                out.write(buf, 0, n);
                job.bytes += n;
                progress.copied(job.bytes);
            }
        }
        if (size > 0 && job.bytes != size) throw new IOException("the file ended after " + job.bytes + " of " + size + " bytes");
        publish(job, part);
    }

    void leaveRemoval(InstallJobs.Job job, String ident) throws IOException {
        File part = part(job);
        Files.write(new File(part, REMOVE).toPath(), ident.getBytes(StandardCharsets.UTF_8), StandardOpenOption.CREATE_NEW);
        publish(job, part);
    }

    /**
     * What is remembered of the entry: the version that was left last, its job, how many times that version was left, and
     * whether any was ever in visionOS. Earlier builds wrote the first two only.
     */
    private String[] entryLeft() throws IOException {
        File f = new File(home, ENTRY_LEFT);
        String[] was = f.exists() ? text(f).split("\n") : new String[0];
        return new String[] {was.length > 0 ? was[0] : "", was.length > 1 ? was[1] : "",
                was.length > 2 ? was[2] : was.length > 0 ? "1" : "0", was.length > 3 ? was[3] : ""};
    }

    private void entryLeft(String... now) throws IOException {
        File f = new File(home, ENTRY_LEFT), part = new File(home, ENTRY_LEFT + ".part");
        Files.createDirectories(f.getParentFile().toPath());
        Files.write(part.toPath(), String.join("\n", now).getBytes(StandardCharsets.UTF_8));
        Files.move(part.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    private static int tries(String[] left) {
        try {
            return Integer.parseInt(left[2]);
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    private boolean entryThere() {
        for (App a : all()) if (a.ident.equals(ENTRY)) return true;
        return false;
    }

    /** Whether the installer has the entry's last job, or gets it. */
    boolean entryUnderWay() {
        try {
            String job = entryLeft()[1];
            return !job.isEmpty() && (new File(jobs.inbox, job).isDirectory() || new File(new File(home, BEGUN), job).isDirectory());
        } catch (IOException e) {
            return true;  // not known: hands off
        }
    }

    /**
     * Whether this version of the entry is to be left now: a new one, or one that did not get in, as Pision may be closed in the
     * middle of it, though not for ever. One that was there and is gone, as the wearer removed it, comes back: it is the way to
     * the settings while visionOS works.
     */
    boolean wantsEntry(String version) throws IOException {
        String[] left = entryLeft();
        if (left[0].isEmpty()) return true;
        if (entryUnderWay() || !new File(home, FIRMWARE_APPS).isFile()) return false;  // or not known what is there
        File f = new File(jobs.inbox, ".results/" + left[1]);
        String result = f.isFile() ? text(f).split("\n", 2)[0] : "";
        boolean there = entryThere(), got = result.equals("installed");
        if (left[3].isEmpty() && (there || got || result.equals("restored"))) {
            left[3] = "was there";
            entryLeft(left);
        }
        if (!there && !left[3].isEmpty()) {  // removed: with all its tries again
            entryLeft(left[0], left[1], "0", "");
            return true;
        }
        if (!left[0].equals(version)) return true;
        return !got && tries(left) < MOST_ENTRY_TRIES;
    }

    /** A job as any other, but the page does not show it. */
    void leaveEntry(String version, InputStream in) throws IOException {
        InstallJobs.Job job = new InstallJobs.Job(InstallJobs.newId(), ENTRY);
        String[] left = entryLeft();
        File part = part(job);
        try {
            if (part.getUsableSpace() < 2 * KEEP_FREE) throw new IOException("too little room");
            Files.copy(in, new File(part, PACKED).toPath());
            // First: one that is left and not remembered would be left again at every start.
            entryLeft(version, job.id, Integer.toString(left[0].equals(version) ? tries(left) + 1 : 1), left[3]);
            if (!part.renameTo(new File(jobs.inbox, job.id))) throw new IOException("the job could not be left");
        } catch (IOException e) {
            InstallJobs.deletePart(part);
            throw e;
        }
    }

    private static String text(File f) throws IOException {
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
    }

    private File part(InstallJobs.Job job) throws IOException {
        File part = new File(jobs.inbox, job.id + ".part");
        Files.createDirectories(jobs.inbox.toPath());
        Files.createDirectory(part.toPath());
        return part;
    }

    /** "waiting" is written first: the installer's answer must not be written over. */
    private void publish(InstallJobs.Job job, File part) throws IOException {
        jobs.save(job, "waiting", "");
        if (!part.renameTo(new File(jobs.inbox, job.id))) throw new IOException("the job could not be left");
    }

    void failed(InstallJobs.Job job, String why) throws IOException {
        jobs.fail(job, new File(jobs.inbox, job.id + ".part"), why);
    }

    /** Whether a job lies in the inbox that the installer has not taken. */
    boolean left() {
        String[] names = jobs.inbox.list();
        if (names != null) for (String n : names)
            if (!n.startsWith(".") && !n.endsWith(".part") && new File(jobs.inbox, n).isDirectory()) return true;
        return false;
    }

    /** The same, or one that it took and has not finished: visionOS ended meanwhile. */
    boolean unfinished() {
        String[] begun = new File(home, BEGUN).list();
        return begun != null && begun.length > 0 || left();
    }

    // ---- how it goes ----

    /** The identifiers of the apps that a job in work removes, each with the job's id. */
    Map<String, String> removals() {
        Map<String, String> out = new HashMap<>();
        File begun = new File(home, BEGUN);
        for (File dir : new File[] {jobs.inbox, begun}) {
            String[] names = dir.list();
            if (names != null) for (String n : names) {
                if (n.startsWith(".") || n.endsWith(".part")) continue;
                File f = new File(dir, dir == begun ? n + "/input/" + REMOVE : n + "/" + REMOVE);
                try {
                    if (f.length() > 0 && f.length() < 1024)
                        out.put(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).trim(), n);
                } catch (IOException taken) {
                    // The installer took or finished it at this moment.
                }
            }
        }
        return out;
    }

    /**
     * The jobs the page shows, newest first: those under way, and for a while how the others ended. A removal under way is
     * shown at its app instead.
     */
    List<InstallJobs.Job> shown(Collection<String> removals, long now) {
        List<InstallJobs.Job> out = new ArrayList<>();
        for (InstallJobs.Job j : jobs.list()) {
            if (j.finished()) {
                long since = now - ended(j.id);
                boolean done = j.stage.equals("installed") || j.stage.equals("removed");
                if (since > (done ? DONE_MS : FAILED_MS)) continue;
            } else if (removals.contains(j.id)) {
                continue;
            }
            out.add(j);
        }
        return out;
    }

    private long ended(String id) {
        return Math.max(new File(jobs.inbox, ".results/" + id).lastModified(),
                new File(home, "root/private/var/idroid/install-jobs/" + id).lastModified());
    }
}
