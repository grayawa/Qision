// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the rule for arkitd's services (kernel/vision_services.h), for each kind of process that asks.
//   scripts/test-host.sh
#include <cstdio>
#include <initializer_list>

#include "../../kernel/vision_services.h"

using namespace idroid::vision_services;

static int g_failed;
#define CHECK(x) do { if (!(x)) { printf("visionservicestest:%d: %s\n", __LINE__, #x); ++g_failed; } } while (0)

int main() {
  constexpr char kGaze[] = "com.apple.arkit.service.gazeTracking", kHands[] = "com.apple.arkit.service.handTracking",
                 kOther[] = "com.apple.cfprefsd.daemon", kHead[] = "com.apple.arkit.service.prediction";
  for (int i = 0; i < 16; ++i) {
    const Asker asker{.installed = (i & 1) != 0, .sandboxed = (i & 2) != 0, .excepted = (i & 4) != 0, .authorized = (i & 8) != 0};
    CHECK(allowed(kHands, asker) && allowed(kOther, asker));
    // An installed app never, whatever it claims; a program of the firmware with a reason, or in no sandbox.
    CHECK(allowed(kGaze, asker) == (!asker.installed && (!asker.sandboxed || asker.excepted || asker.authorized)));
    // The head's service is for apps. The gaze never is.
    CHECK(allowed(kHead, asker));
    for (const char* service : {"com.apple.realitysystemsupport.hid_server_backboard", "com.apple.realitysimulation.naturalinput",
                                "com.apple.polaris.systemgraph", "com.apple.polaris.daemon_default"})
      CHECK(allowed(service, asker) == !asker.installed);
    CHECK(allowed("com.apple.realitysimulation.apps", asker) && allowed("com.apple.polarisaudio.workloadcontroller.xpc", asker));
  }
  CHECK(is_public(kHands) && !is_public(kGaze) && !is_public(kHead) && !is_public(kOther));
  CHECK(!is_public("com.apple.arkit.service.") && !is_public("com.apple.arkit.service.handTrackin") &&
        !is_public("com.apple.arkit.service.handTracking2") && !is_public("handTracking"));
  puts(g_failed ? "FAILED" : "ok");
  return g_failed != 0;
}
