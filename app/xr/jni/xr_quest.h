// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what the OpenXR host decides differently on a Meta Quest 3 (Horizon OS's runtime), kept apart from
// xr_host.c so that it is checked on any computer (app/xr/tests/quest_test.c). Plain C, no Android or OpenXR headers.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Whether `text` holds `word`, without regard to case. Plain ASCII: runtime names are ASCII.
static inline bool xq_names(const char* text, const char* word) {
  if (!text || !word) return false;
  const size_t n = strlen(word);
  for (; *text; ++text) {
    size_t i = 0;
    while (i < n && text[i] && (text[i] | 0x20) == (word[i] | 0x20)) ++i;
    if (i == n) return true;
  }
  return false;
}

// Whether the runtime is Meta's (Oculus): XR_FB_* alone is not enough, PICO offers those too. The instance's
// runtimeName says so: "Oculus ..." or "... Meta ...". A name with neither is treated as not Meta.
static inline bool xq_runtime_meta(const char* runtime_name) {
  return xq_names(runtime_name, "oculus") || xq_names(runtime_name, "meta");
}

// The refresh rate to ask the runtime for. Highest offered on PICO (90 or less). Meta's Quest 3 offers 72, 80, 90
// and 120 Hz; visionOS draws 60 or 90 pictures a second (docs/vision/frames.md), so 120 only costs heat and GPU time
// there: ask for the highest rate at or below 90 Hz. Without one at or below 90 Hz, the highest offered.
static inline float xq_refresh_rate(const float* offered, uint32_t n, bool meta) {
  float best = 0;
  for (uint32_t i = 0; i < n; ++i)
    if (offered[i] > best) best = offered[i];
  if (meta && best > 90.5f) {
    float fit = 0;
    for (uint32_t i = 0; i < n; ++i)
      if (offered[i] <= 90.5f && offered[i] > fit) fit = offered[i];
    if (fit > 0) best = fit;
  }
  return best;
}
