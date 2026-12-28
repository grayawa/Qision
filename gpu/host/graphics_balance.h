// SPDX-License-Identifier: GPL-3.0-or-later
// Part of vulkan_memory.c. GfxTotal is the same counter as visionOS's memory.log.
// On the headset KGSL's kernel counter charges a process for its own allocations.
// Imported buffers have a separate charge. Do not add it to the headset total.
#pragma once

#include <inttypes.h>
#include <unistd.h>

static int64_t kgsl_bytes(const char* field) {
    char path[128];
    snprintf(path, sizeof path, "/sys/class/kgsl/kgsl/proc/%d/%s", (int)getpid(), field);
    FILE* f = fopen(path, "re");
    if (!f) return -1;
    long long bytes;
    const int n = fscanf(f, "%lld", &bytes);
    fclose(f);
    return n == 1 ? bytes : -1;
}

static int64_t graphics_kib(FILE* meminfo) {
    char line[128];
    long long kib;
    while (fgets(line, sizeof line, meminfo))
        if (sscanf(line, "GfxTotal: %lld kB", &kib) == 1) return kib;
    return -1;
}

static void say_balance(int64_t total_kib, int64_t kernel, int64_t imported) {
    if (total_kib < 0) return;
    // Only hold the allocation lock for the live handles, never for procfs, sysfs or logging.
    pthread_mutex_lock(&lock);
    const int64_t backed = lazy_backing(NULL);
    const int64_t live = sum[kPrivate] + sum[kShared] + sum[kImage] + backed;
    pthread_mutex_unlock(&lock);

    // Samples can straddle an allocation or free. Keep signed differences, including small ones.
    char host[96] = "KGSL unavailable", imports[48] = "";
    if (kernel >= 0)
        snprintf(host, sizeof host, "KGSL %" PRId64 ", KGSL minus Vulkan %+" PRId64,
                 kernel >> 20, (kernel - live) / (1 << 20));
    if (imported >= 0) snprintf(imports, sizeof imports, ", imported %" PRId64, imported >> 20);
    const time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    fprintf(stderr, "libidroid_vulkan: graphics balance %02d:%02d:%02d MiB: GfxTotal %" PRId64
                    ", Vulkan %" PRId64 " (lazy %" PRId64 "), system minus Vulkan %+" PRId64 " | pid %d %s%s\n",
            utc.tm_hour, utc.tm_min, utc.tm_sec, total_kib >> 10, live >> 20, backed >> 20,
            (total_kib * 1024 - live) / (1 << 20), (int)getpid(), host, imports);
}

// Called once a second on gpu-host's surface watcher, independently of vkAllocateMemory.
void idroid_graphics_balance(void) {
    FILE* f = fopen("/proc/meminfo", "re");
    if (!f) return;
    const int64_t kib = graphics_kib(f);
    fclose(f);
    if (kib >= 0) say_balance(kib, kgsl_bytes("kernel"), kgsl_bytes("imported_mem"));
}
