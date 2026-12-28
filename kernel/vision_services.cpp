// SPDX-License-Identifier: GPL-3.0-or-later

#include "vision_services.h"

#include <cstring>

namespace idroid::vision_services {

namespace {
constexpr char kPrefix[] = "com.apple.arkit.service.";
// From the providers of ARKit's public headers and the service each of them opens in visionOS 27.3 (24N311).
constexpr const char* kPublic[] = {
    "authorization", "worldTracking",  "handTracking",   "planeDetection",       "meshReconstruction",
    "imageTracking", "objectTracking", "roomTracking",   "environmentLightEstimation", "accessoryTracking",
    "sharedCoordinateSpace", "renderProperties",
};
// Services outside arkitd that tell where the wearer looks and what the hands do, or let one act in their place, and that
// ask no client for a right (read in visionOS 27.3). Programs of Apple's that run in the profile of apps, FaceTime among
// them, need an exception for each of these.
constexpr const char* kFirmwareOnly[] = {
    "com.apple.realitysystemsupport.hid_server_backboard",  // backboardd: the input events of all apps, and making some
    "com.apple.realitysimulation.naturalinput",
};
constexpr char kHead[] = "com.apple.arkit.service.prediction";
constexpr char kPolaris[] = "com.apple.polaris.";  // the streams between the tracking's programs

bool firmware_only(const char* service) {
  if (!strncmp(service, kPolaris, sizeof kPolaris - 1)) return true;
  for (const char* name : kFirmwareOnly)
    if (!strcmp(service, name)) return true;
  return false;
}
}  // namespace

bool is_public(const char* service) {
  if (strncmp(service, kPrefix, sizeof kPrefix - 1)) return false;
  for (const char* name : kPublic)
    if (!strcmp(service + sizeof kPrefix - 1, name)) return true;
  return false;
}

bool allowed(const char* service, const Asker& asker) {
  if (firmware_only(service)) return !asker.installed;
  if (strncmp(service, kPrefix, sizeof kPrefix - 1) || is_public(service)) return true;
  if (!strcmp(service, kHead)) return true;
  if (asker.installed) return false;
  // A program of the firmware with a profile of its own (backboardd's) has no exception for what that profile
  // allows, and we do not have the profile. ARKit's entitlement tells such a client from one that has no business
  // here, like a web page's process.
  return !asker.sandboxed || asker.excepted || asker.authorized;
}

}  // namespace idroid::vision_services
