// SPDX-License-Identifier: GPL-3.0-or-later

// What the colours of the pictures mean, told to the runtime (XR_FB_color_space). visionOS draws for a Display P3
// display, with sRGB's curve: its red of 255 is P3's, which sRGB does not have. The pictures go to the runtime byte for
// byte, in images that say sRGB's curve and nothing of the primaries (docs/vision/picture.md). A runtime nobody tells
// takes what it finds appropriate, so with sRGB's primaries it would show visionOS too pale.
//
// Part of xr_host.c, for its log.
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct Xcolour {
  bool on;     // the extension is enabled
  bool asked;  // this session's runtime was asked and, where it takes P3, told
};

static const char* xcol_name(int space) {
  static const char* const kNames[] = {"unmanaged", "Rec. 2020", "Rec. 709", "Rift CV1", "Rift S", "Quest", "P3", "Adobe RGB"};
  return space >= 0 && space < (int)(sizeof kNames / sizeof *kNames) ? kNames[space] : "another";
}

// Tells the runtime, once for each session. A space the runtime does not list is not asked for.
static void xcol_tell(struct Xcolour* c, XrInstance instance, XrSession session) {
  if (!c->on || c->asked) return;
  c->asked = true;
  const XrColorSpaceFB want = XR_COLOR_SPACE_P3_FB;
  XrColorSpaceFB offered[16];
  uint32_t n = 0;
  PFN_xrEnumerateColorSpacesFB list = NULL;
  PFN_xrSetColorSpaceFB set = NULL;
  xrGetInstanceProcAddr(instance, "xrEnumerateColorSpacesFB", (PFN_xrVoidFunction*)&list);
  xrGetInstanceProcAddr(instance, "xrSetColorSpaceFB", (PFN_xrVoidFunction*)&set);
  if (!list || XR_FAILED(list(session, sizeof offered / sizeof *offered, &n, offered))) n = 0;
  char names[160] = "";
  bool has = false;
  for (uint32_t i = 0; i < n; ++i) {
    has |= offered[i] == want;
    const size_t used = strlen(names);
    snprintf(names + used, sizeof names - used, "%s%s", i ? ", " : "", xcol_name((int)offered[i]));
  }
  LOGI("colours: the runtime takes %s", n ? names : "none it would name");
  if (!has) {
    LOGW("colours: the picture is %s, and the runtime does not take that", xcol_name(want));
    return;
  }
  const XrResult r = set ? set(session, want) : XR_ERROR_FUNCTION_UNSUPPORTED;
  LOGI("colours: told the runtime that the picture is %s: %d (0: taken)", xcol_name(want), (int)r);
}
