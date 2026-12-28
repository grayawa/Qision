// SPDX-License-Identifier: GPL-3.0-or-later

// How fast the headset may run while visionOS shows in space (xr_host.c). "Automatic" asks for nothing,
// not even the extension. "High" asks XR_EXT_performance_settings for the sustained high level, of the
// CPU and of the GPU; not for boost, which is for moments. The runtime then says when it gets too warm,
// and the host asks for less until visionOS is shown anew.
//
// OpenXR has no call that takes a request back, and names sustained high as what an app that asks for
// nothing gets. So after a warning it is the next level down, sustained low; and whether "High" changes
// anything is up to the runtime. The clocks beside the pace line tell.
//
// Part of xr_host.c, for its log and g, but for the clocks, which are plain files.
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct Xperf {
  bool on;    // the extension is enabled: High was chosen
  bool warm;  // it was too warm: no longer
  PFN_xrPerfSettingsSetPerformanceLevelEXT set;
};

// ---- the clocks ----

static inline long xperf_number(const char* root, const char* path) {  // -errno: not to be read
  char name[256];
  long n = -EINVAL;
  snprintf(name, sizeof name, "%s%s", root, path);
  FILE* f = fopen(name, "re");
  if (!f) return -errno;
  if (fscanf(f, "%ld", &n) != 1 || n < 0) n = -EINVAL;
  fclose(f);
  return n;
}

// " cpu0 1804 of 2035 MHz, cpu6 ..., gpu ...": each cluster by its first CPU, now and at most (what heat
// lowers). False with the reason where an app may read none. `root` is for tests.
static inline bool xperf_clocks(const char* root, char* out, size_t cap) {
  char path[96];
  size_t used = 0;
  long why = -ENOENT;
  out[0] = 0;
  for (int cpu = 0; cpu < 16; ++cpu) {
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", cpu);
    const long now = xperf_number(root, path);
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq", cpu);
    if (now == -EACCES) why = now;
    if (now < 0 || used >= cap) continue;
    const long most = xperf_number(root, path);
    used += (size_t)snprintf(out + used, cap - used, "%s cpu%d %ld", used ? "," : "", cpu, now / 1000);
    if (used < cap && most >= 0) used += (size_t)snprintf(out + used, cap - used, " of %ld", most / 1000);
    if (used < cap) used += (size_t)snprintf(out + used, cap - used, " MHz");
  }
  const long gpu = xperf_number(root, "/sys/class/kgsl/kgsl-3d0/gpuclk");
  const long most = xperf_number(root, "/sys/class/kgsl/kgsl-3d0/max_gpuclk");
  if (used < cap) {
    if (gpu >= 0)
      used += (size_t)snprintf(out + used, cap - used, "%s gpu %ld of %ld MHz", used ? "," : "", gpu / 1000000,
                               (most < 0 ? gpu : most) / 1000000);
    else if (used) used += (size_t)snprintf(out + used, cap - used, ", gpu: %s", strerror((int)-gpu));
  }
  if (!used) snprintf(out, cap, "%s", strerror((int)-(gpu == -EACCES ? gpu : why)));
  return used > 0;
}

// ---- the level ----

static const char* xperf_level(int level) {
  return level == XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT  ? "sustained high"
         : level == XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT ? "sustained low"
                                                             : "another";
}

// Asks for the level there should be. Again after each beginning: a session that ended may have lost it.
static void xperf_ask(struct Xperf* p, XrInstance instance, XrSession session) {
  if (!p->on) return;
  if (!p->set)
    xrGetInstanceProcAddr(instance, "xrPerfSettingsSetPerformanceLevelEXT", (PFN_xrVoidFunction*)&p->set);
  const XrPerfSettingsLevelEXT level =
      p->warm ? XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT : XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
  const XrResult cpu = p->set ? p->set(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, level) : XR_ERROR_FUNCTION_UNSUPPORTED;
  const XrResult gpu = p->set ? p->set(session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, level) : XR_ERROR_FUNCTION_UNSUPPORTED;
  LOGI("performance: asked for %s: the CPU %d, the GPU %d (0: taken)", xperf_level(level), (int)cpu, (int)gpu);
}

// The runtime's word. Heat is of its own: that a frame came late is no reason to go slower.
static void xperf_event(struct Xperf* p, XrInstance instance, XrSession session, const XrEventDataPerfSettingsEXT* e) {
  const bool heat = e->subDomain == XR_PERF_SETTINGS_SUB_DOMAIN_THERMAL_EXT;
  LOGI("performance: the runtime says of the %s, %s: from %d to %d (0 normal, 25 a warning, 75 impaired)",
       e->domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT ? "CPU" : "GPU",
       heat                                                             ? "heat"
       : e->subDomain == XR_PERF_SETTINGS_SUB_DOMAIN_COMPOSITING_EXT ? "compositing"
                                                                        : "rendering",
       (int)e->fromLevel, (int)e->toLevel);
  if (!p->on || p->warm || !heat || e->toLevel < XR_PERF_SETTINGS_NOTIF_LEVEL_WARNING_EXT) return;
  p->warm = true;
  LOGW("performance: too warm: High ends until visionOS is shown in space anew");
  xperf_ask(p, instance, session);
}

// Beside the pace line.
static void xperf_report(const struct Xperf* p) {
  static bool told;
  char clocks[320];
  const bool known = xperf_clocks("", clocks, sizeof clocks);
  if (known || !told)
    LOGI("performance: %s; clocks%s%s", !p->on ? "automatic" : p->warm ? "high, ended by heat" : "high",
         known ? "" : " cannot be read: ", clocks);
  told = !known;
}
