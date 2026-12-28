// SPDX-License-Identifier: GPL-3.0-or-later
// Pision: which of visionOS's programs ikernel ends when the host runs out of memory (proc::shed_tier). The list is made up
// after a start of visionOS: the picture and the input have to outlive the worst shortage, and the rest still has to go.
#include <cstdio>

#include "../../kernel/proc.h"

using namespace idroid;

namespace {

struct Program {
  const char* path;
  bool stays;
};

constexpr Program kPrograms[] = {
    {"/usr/libexec/runningboardd", true},
    {"/usr/libexec/backboardd", true},
    {"/System/Library/CoreServices/SurfBoard.app/SurfBoard", true},
    {"/Applications/RealityLauncher.app/RealityLauncher", true},
    {"/Applications/RealityKeyboard.app/RealityKeyboard", true},
    {"/Applications/MobileSafari.app/MobileSafari", true},
    {"/usr/libexec/wakeboardd", true},
    {"/usr/libexec/arkitd", true},
    {"/usr/libexec/polarisd", true},
    {"/usr/libexec/userexperiencemanagerd", true},
    {"/usr/libexec/arkitd_objecttracking", false},
    {"/System/Library/PrivateFrameworks/CVCalibration.framework/Daemon/cvcalibrationd", false},
    {"/usr/libexec/displaycompensationd", false},
    {"/System/Library/PrivateFrameworks/People.framework/peopled", false},
    {"/System/Library/PrivateFrameworks/MediaRemote.framework/Support/mediaremoted", false},
    {"/System/Library/Frameworks/HealthKit.framework/healthd", false},
    {"/usr/libexec/atc", false},
    {"/System/Library/Frameworks/WebKit.framework/XPCServices/com.apple.WebKit.WebContent.xpc/com.apple.WebKit.WebContent", false},
};

}  // namespace

int main() {
  int failures = 0, ended = 0;
  for (const long total_kb : {7594836L, 15770196L}) {  // 8 GB, and the PICO Space Pro
    const proc::ShedLevels levels = proc::shed_levels(total_kb);
    for (const Program& p : kPrograms) {
      for (long pct = 0; pct <= 100; ++pct) {
        const int tier = proc::shed_tier(p.path, pct, levels);
        const bool want = !p.stays && pct < levels.severe_pct;
        if ((tier >= 0) != want) {
          printf("%s at %ld%% of %ld kB: FAILED (tier %d)\n", p.path, pct, total_kb, tier);
          ++failures;
          break;
        }
        ended += tier >= 0;
      }
    }
  }
  if (!ended) {
    printf("nothing would ever be ended: FAILED\n");
    ++failures;
  }
  printf("visionshedtest: %s\n", failures ? "FAILED" : "ok");
  return failures != 0;
}
