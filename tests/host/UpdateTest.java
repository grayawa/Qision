// SPDX-License-Identifier: GPL-3.0-or-later

package dev.pision.app;

import android.content.Context;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.RandomAccessFile;
import java.lang.reflect.Field;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeSet;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * An update of Pision over what an earlier version left (docs/vision/what-stays.md): this version writes a store, under
 * the names that headsets have since 0.1.0, and a version with a higher code reads it: nothing is asked anew, and nothing is
 * prepared twice. A failure at NAMES says that users would lose what the old name held: read both, or keep the old one.
 */
public final class UpdateTest {
    private static final int CODE = 2600;
    private static final String NAME = "0.1.0";
    /** Preferences, FILE/KEY. */
    private static final List<String> NAMES = Arrays.asList(
            "panel/language", "xr/apps_warned", "xr/eye_across", "xr/eyes", "xr/hang_ended", "xr/room", "xr/room_offered");
    /** Below files/. */
    private static final List<String> FILES = Arrays.asList(
            "vision/firmware/141-78498-077.dmg.aea.part",
            "vision/firmware/141-78498-077.dmg.aea.part.chunks",
            "vision/firmware/DeviceTree.n301ap.im4p",
            "vision/gpu/.cache-version",
            "vision/root/System/Library/Caches/idroid/pision-versions",
            "vision/root/private/var/idroid/apps-entry",
            "vision/vision-90hz",
            "vision/vision-running",
            "vision/vision-started");

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static void put(File f, String text) throws Exception {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), text.getBytes(StandardCharsets.UTF_8));
    }

    private static String constant(Class<?> of, String name) throws Exception {
        Field f = of.getDeclaredField(name);
        f.setAccessible(true);
        return (String) f.get(null);
    }

    private static File apk(File at, String bundle) throws Exception {
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(at))) {
            out.putNextEntry(new ZipEntry("assets/part/Part"));
            out.write(bundle.getBytes(StandardCharsets.UTF_8));
        }
        return at;
    }

    private static List<String> below(File files) throws Exception {
        List<String> out = new ArrayList<>();
        try (Stream<Path> all = Files.walk(files.toPath())) {
            all.filter(Files::isRegularFile).forEach(p -> out.add(files.toPath().relativize(p).toString()));
        }
        return out;
    }

    public static void main(String[] args) throws Exception {
        Path dir = Files.createTempDirectory("pision-update");
        try {
            run(dir.toFile());
        } finally {
            try (Stream<Path> all = Files.walk(dir)) {
                all.sorted(Comparator.reverseOrder()).forEach(p -> p.toFile().delete());
            }
        }
        System.out.println("UpdateTest: ok");
    }

    private static void run(File dir) throws Exception {
        File files = new File(dir, "files"), home = new File(files, "vision"), root = new File(home, "root");
        Map<String, Map<String, Object>> prefs = new HashMap<>();
        Context first = new Context(files, prefs, CODE, NAME, 1000);
        check(Device.current(first).home(first).equals(home), "visionOS's directory is files/vision");
        check(Setup.needed(first), "nothing is installed yet");

        // A local install interrupted after patching may leave just the saved originals.
        List<File> originals = new ArrayList<>();
        for (String address : Arrays.asList("1ba9991a0", "1ba9991cc", "1ba99933c")) {
            File original = new File(home, "firmware/.pision-original-247b083496ef34c9b4c5cb74995cad9f-" + address);
            put(original, address);
            originals.add(original);
        }
        check(FirmwareDownload.have(first) == 0 && !FirmwareDownload.downloaded(first), "originals offered as a download");
        check(Setup.storageNeeded(first) == Setup.storageNeededWhole(first), "originals counted as downloaded bytes");
        check(Setup.needed(first) && !Kernel.hasFirmware(first), "originals mistaken for an installation");
        put(new File(FirmwareStaging.dir(home), "partial"), "unfinished");
        FirmwareStaging.clear(home);

        // ---- the first version, used ----
        AppLanguage.save(first, "zh-CN");
        VisionMode.setRoom(first, false);
        check(VisionMode.setFastClock(home, true), "90 pictures a second");
        float[] eyes = XrEyes.parse(XrEyes.NOMINAL);
        VisionMode.learned(first, eyes, 2016, 1712, true);
        String xr = constant(VisionAppsActivity.class, "PREFS");
        first.getSharedPreferences(xr, 0).edit().putBoolean(constant(VisionAppsActivity.class, "WARNED"), true).apply();
        first.getSharedPreferences(xr, 0).edit().putLong(constant(VisionHang.class, "LAST"), 5000).commit();
        put(new File(root, "sbin/launchd"), "program");
        VisionStore.installed(first, root, Device.VISION.build);
        VisionMode.begin(home, new VisionStart(XrEyes.NOMINAL, 0, Collections.<String>emptyList()));
        VisionMode.arguments(home, new ArrayList<>());
        VisionStore.starting(first, root);
        VisionRestore.starting(home);
        // The firmware's download, closed in its middle: the first member whole, a chunk of the second.
        String[] members = Device.VISION.members;
        File tree = FirmwareDownload.file(first, members[0]), image = FirmwareDownload.file(first, members[1]);
        put(tree, "tree");
        try (RandomAccessFile part = new RandomAccessFile(image.getPath() + ".part", "rw")) {
            part.setLength(64L << 20);
        }
        put(new File(image.getPath() + ".part.chunks"), "0\n");
        long have = FirmwareDownload.have(first);
        check(have == Device.VISION.sizes[0] + (32L << 20), "a download half done: " + have);
        // A part of the package in the root, the driver's pipelines, the entry on the Home View.
        File part = new File(root, "Library/Part"), stamps = new File(files, "bundle-stamps");
        File oldApk = apk(new File(dir, "old.apk"), "the same");
        BundleAssets.install(oldApk, "assets/part/", part, true, (f, mode) -> {}, BundleAssets.stampFile(stamps, "assets/part/", part));
        check(new File(part, "Part").setLastModified(1_000_000_000_000L), "an old date");
        File gpu = new File(home, "gpu"), marker = new File(gpu, ".cache-version"), pipeline = new File(gpu, ".cache/reims-vgpu-rt/made");
        String key = new String(new char[43]).replace('\0', 'a') + "=";
        Gpu.updateCaches(gpu, marker, Collections.<String>emptyList(), "v2|old.apk|1|2|3|system", key);
        Files.delete(new File(ShaderPrecompile.dir(gpu), "force").toPath());  // gpu-host's, once they are made
        put(pipeline, "made");
        put(new File(root, "System/Library/Caches/idroid/firmware-apps"), "own\n");
        VisionApps apps = new VisionApps(home);
        check(apps.wantsEntry("7"), "the entry was never left");
        apps.leaveEntry("7", new ByteArrayInputStream(new byte[] {1}));
        String job = new String(Files.readAllBytes(new File(root, "private/var/idroid/apps-entry").toPath()), StandardCharsets.UTF_8).split("\n")[1];
        check(new File(apps.jobs.inbox, job + "/app.ipa").delete() && new File(apps.jobs.inbox, job).delete(), "the installer took it");
        put(new File(apps.jobs.inbox, ".results/" + job), "installed\n");
        put(new File(root, "private/var/containers/Bundle/Application/A/PisionApps.app/Info.plist"),
                "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>CFBundleIdentifier</key><string>dev.pision.apps</string></dict></plist>");
        check(!apps.wantsEntry("7"), "the entry is there");

        // ---- under the names that stay ----
        TreeSet<String> names = new TreeSet<>();
        prefs.forEach((file, values) -> values.keySet().forEach(k -> names.add(file + "/" + k)));
        check(new ArrayList<>(names).equals(NAMES), "the preferences: " + names);
        List<String> written = below(files);
        for (String f : FILES) check(written.contains(f), f + " is not written; there are " + written);

        // ---- the next version ----
        long now = System.currentTimeMillis() + 60_000;
        Context next = new Context(files, prefs, CODE + 100, "0.2.0", now);
        check(!Setup.needed(next), "the guide would come again");
        check(AppLanguage.saved(next).equals("zh-CN"), "the language");
        check(!VisionMode.room(next) && VisionMode.roomPossible(next), "the room");
        check(VisionMode.fastClock(Device.VISION.home(next)), "90 pictures a second");
        check(VisionMode.knowsEyes(next) && Arrays.equals(VisionMode.started(next), eyes), "the eyes");
        check(next.getSharedPreferences("xr", 0).getBoolean("apps_warned", false), "the warning would come again");
        check(FirmwareDownload.have(next) == have && !FirmwareDownload.downloaded(next), "the download would begin again");
        FirmwareDownload.delete(next);
        check(FirmwareDownload.have(next) == 0 && !FirmwareDownload.downloaded(next), "download left after cleanup");
        check(!tree.exists() && !new File(image.getPath() + ".part").exists(), "download members left after cleanup");
        for (File original : originals) {
            String saved = new String(Files.readAllBytes(original.toPath()), StandardCharsets.UTF_8);
            check(original.getName().endsWith("-" + saved), "cleanup changed a saved original");
        }
        check((CODE + " " + NAME + " 24N311").equals(VisionStore.read(root, VisionStore.INSTALLED))
                && (CODE + " " + NAME).equals(VisionStore.read(root, VisionStore.STARTED)), "whose store it is");
        check(!VisionMode.startedSinceUpdate(next), "the first start after an update is said to take longer");
        // Another package with the same part: the file in the root stays. Then with a new one.
        File newApk = apk(new File(dir, "new.apk"), "the same");
        File stamp = BundleAssets.stampFile(stamps, "assets/part/", part);
        BundleAssets.install(newApk, "assets/part/", part, true, (f, mode) -> {}, stamp);
        check(new File(part, "Part").lastModified() == 1_000_000_000_000L, "a part that is the same was put there again");
        BundleAssets.install(apk(newApk, "another"), "assets/part/", part, true, (f, mode) -> {}, stamp);
        check(new File(part, "Part").length() == 7, "a new part was not put there");
        Gpu.updateCaches(gpu, marker, Files.readAllLines(marker.toPath()), "v2|new.apk|1|2|3|system", key);
        check(pipeline.exists() && !new File(ShaderPrecompile.dir(gpu), "force").exists(), "the pipelines would be made again");
        apps = new VisionApps(home);
        check(!apps.wantsEntry("7") && apps.wantsEntry("8"), "the entry, the same and a new one");

        // It starts visionOS, and is the last then. What a version after it wrote stays.
        try (FileOutputStream out = new FileOutputStream(new File(root, "System/Library/Caches/idroid/pision-versions"), true)) {
            out.write("later 1\n".getBytes(StandardCharsets.UTF_8));
        }
        VisionStore.starting(next, root);
        check(((CODE + 100) + " 0.2.0").equals(VisionStore.read(root, VisionStore.STARTED)), "the last start's version");
        check(VisionStore.read(root, VisionStore.INSTALLED).startsWith(CODE + " ") && "1".equals(VisionStore.read(root, "later")), "the other lines");
        check(VisionStore.read(new File(dir, "none"), VisionStore.INSTALLED) == null, "a root from before 0.1.0");
    }
}
