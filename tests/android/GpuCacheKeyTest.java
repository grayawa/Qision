// SPDX-License-Identifier: GPL-3.0-or-later
package dev.pision.app;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

public class GpuCacheKeyTest {
    private static void different(String key, File host, File bundle, String system) throws IOException {
        if (key.equals(GpuCacheKey.content(host, bundle, system))) throw new AssertionError("stale cache");
    }

    private static final String[] NOT_GPU = {
        "libikernel.so", "libidroidpanel.so", "libidroidrelay.so", "libfwprep.so",
        "libpisionxr.so", "libopenxr_loader.so"
    };

    /** The other native libraries of a Pision package: gpu-host, its compiler, a driver and what loads it. */
    private static final String[] GPU = {
        "libgpuhost.so", "libreims_vgpu.so", "libreims_vgpu_compile.so", "libidroid_vulkan.so",
        "libvulkan_freedreno.so", "libfile_redirect_hook.so", "libgsl_alloc_hook.so", "libhook_impl.so",
        "libmain_hook.so"
    };

    /** A whole package, with one file changed at a time. */
    private static void eachAlone(Path root) throws IOException {
        Path libs = Files.createDirectory(root.resolve("all"));
        File bundle = root.resolve("all-bundle").toFile(), host = libs.resolve("libgpuhost.so").toFile();
        try {
            for (String name : GPU) Files.write(libs.resolve(name), new byte[]{1});
            for (String name : NOT_GPU) Files.write(libs.resolve(name), new byte[]{1});
            Files.write(bundle.toPath(), new byte[]{1});
            String key = GpuCacheKey.content(host, bundle, "os");
            for (String name : NOT_GPU) {
                Files.write(libs.resolve(name), new byte[]{2});
                same(key, host, bundle, "os", name + " changed the key");
                Files.write(libs.resolve(name), new byte[]{1});
            }
            for (String name : GPU) {
                Files.write(libs.resolve(name), new byte[]{2});
                different(key, host, bundle, "os");
                Files.write(libs.resolve(name), new byte[]{1});
            }
            same(key, host, bundle, "os", "the key is not of the contents alone");
        } finally {
            for (String name : GPU) Files.deleteIfExists(libs.resolve(name));
            for (String name : NOT_GPU) Files.deleteIfExists(libs.resolve(name));
            Files.deleteIfExists(bundle.toPath());
            Files.deleteIfExists(libs);
        }
    }

    private static void same(String key, File host, File bundle, String system, String what)
            throws IOException {
        if (!key.equals(GpuCacheKey.content(host, bundle, system))) throw new AssertionError(what);
    }

    public static void main(String[] args) throws IOException {
        Path root = Files.createTempDirectory("gpu-key");
        Path libs = Files.createDirectory(root.resolve("lib"));
        File host = libs.resolve("libgpuhost.so").toFile();
        File bundle = root.resolve("reims-graphics").toFile();
        Path compiler = libs.resolve("libreims_vgpu_compile.so");
        Path driver = libs.resolve("libvulkan_freedreno.so");
        try {
            Files.write(host.toPath(), new byte[]{1});
            Files.write(compiler, new byte[]{2});
            Files.write(bundle.toPath(), new byte[]{3});
            String key = GpuCacheKey.content(host, bundle, "os");
            Files.setLastModifiedTime(host.toPath(), java.nio.file.attribute.FileTime.fromMillis(10000));
            if (!key.equals(GpuCacheKey.content(host, bundle, "os"))) throw new AssertionError("mtime");
            // Libraries that never draw: adding or changing them keeps the shaders.
            for (String name : NOT_GPU) Files.write(libs.resolve(name), new byte[]{7});
            same(key, host, bundle, "os", "a library that never draws added");
            for (String name : NOT_GPU) Files.write(libs.resolve(name), new byte[]{8, 9});
            same(key, host, bundle, "os", "a library that never draws changed");
            for (String name : NOT_GPU) Files.delete(libs.resolve(name));
            different(key, host, bundle, "ota");
            // A library the key has never heard of counts: it may draw.
            Files.write(driver, new byte[]{4});
            different(key, host, bundle, "os");
            Files.delete(driver);
            Files.write(compiler, new byte[]{5});
            different(key, host, bundle, "os");
            Files.write(compiler, new byte[]{2});
            Files.write(bundle.toPath(), new byte[]{6});
            different(key, host, bundle, "os");
            Files.delete(bundle.toPath());
            try {
                GpuCacheKey.content(host, bundle, "os");
                throw new AssertionError("missing bundle accepted");
            } catch (IOException expected) { }
            eachAlone(root);
        } finally {
            Files.deleteIfExists(bundle.toPath());
            Files.deleteIfExists(compiler);
            Files.deleteIfExists(driver);
            for (String name : NOT_GPU) Files.deleteIfExists(libs.resolve(name));
            Files.deleteIfExists(host.toPath());
            Files.deleteIfExists(libs);
            Files.deleteIfExists(root);
        }
    }
}
