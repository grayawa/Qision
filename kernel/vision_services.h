// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: who may look up arkitd's services, com.apple.arkit.service.*, and a few more that tell where the wearer looks
// (docs/vision/tracking.md, "Privacy").
// launchd asks the Sandbox policy for each lookup, with the pid of the process that asks. Apple's profiles are not
// evaluated here, so this rule stands in for what they say about these services: the gaze is not for apps.
#pragma once
#include <cstdint>

namespace idroid::vision_services {

struct Asker {
  bool installed;   // a program from outside the firmware, as an installed app: nobody checked what its signature claims
  bool sandboxed;
  bool excepted;    // its signature has a sandbox exception that names the service
  bool authorized;  // its signature has ARKit's own entitlement; arkitd reads there for what
};

// The services of ARKit's public interface on visionOS, which any app may look up. arkitd and TCC decide what it gets.
// The camera's and the barcodes' are not among them: they are for apps with a licence of Apple's.
bool is_public(const char* service);
// An app's own ARKit asks arkitd where the head is, at the service "prediction": a moment goes there, and one pose and a tracking state come back. arkitd checks for every
// question whether the app may have it.
bool allowed(const char* service, const Asker& asker);

// The answer for a process: true for every service that the rule does not name, and on other systems than visionOS.
bool may_look_up(int32_t pid, const char* service);

}  // namespace idroid::vision_services
