// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what vision_services.h's rule needs to know of a process. Apart from the rule, which the host test has alone.
#include <cstring>

#include "identity.h"
#include "log.h"
#include "path.h"
#include "proc.h"
#include "trap.h"
#include "vision_services.h"

namespace idroid::vision_services {

bool may_look_up(int32_t pid, const char* service) {
  if (!identity::vision() ||
      allowed(service, {.installed = true, .sandboxed = true, .excepted = false, .authorized = false}))
    return true;
  char path[path::kMax];
  if (!proc::path_of(pid, path, sizeof path)) return false;
  Asker asker{.installed = proc::outside_firmware(path), .sandboxed = proc::sandboxed(pid), .excepted = false, .authorized = false};
  if (!asker.installed) {
    char names[4096];
    const char* name = names;
    for (int n = trap::entitlement_strings(path, "com.apple.security.exception.mach-lookup.global-name", names, sizeof names);
         n > 0; --n, name += strlen(name) + 1)
      asker.excepted |= !strcmp(name, service);
    char value[64];
    asker.authorized = trap::entitlement(path, "com.apple.private.arkit.authorization", value, sizeof value);
  }
  if (allowed(service, asker)) return true;
  ILOG(kMissing, "look up %s: refused to pid %d (%s)", service, pid, path);
  return false;
}

}  // namespace idroid::vision_services
