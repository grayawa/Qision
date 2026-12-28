// SPDX-License-Identifier: GPL-3.0-or-later

#include "vision_picture.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "identity.h"
#include "iosurface.h"
#include "log.h"
#include "path.h"
#include "vision_home.h"

namespace idroid::vision {

namespace {

constexpr char kDirectory[] = "/private/var/idroid";
constexpr char kReady[] = "/private/var/idroid/home-ready";
constexpr char kReadyPart[] = "/private/var/idroid/home-ready.part";

// Written whole, as iOS's: the app sees it appear by its name. One that is there stays: this
// boot has said it already (a compositor that started again), and Kernel.boot removes it before
// the next.
bool tell() {
  char dir[path::kMax], part[path::kMax], ready[path::kMax];
  if (path::resolve(kDirectory, true, dir) == 0) mkdir(dir, 0755);
  if (path::resolve(kReadyPart, false, part) != 0 || path::resolve(kReady, false, ready) != 0) return false;
  if (access(ready, F_OK) == 0) return true;
  const int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  bool written = fd >= 0 && write(fd, "1\n", 2) == 2;
  if (fd >= 0 && close(fd) != 0) written = false;
  if (!written || rename(part, ready) != 0) {
    logf("ikernel: %s: %s", kReady, strerror(errno));
    return false;
  }
  logf("ikernel: visionOS shows a picture");
  return true;
}

// A picture disarms the Home key immediately. Its marker can take more than one try.
// The compositor's watcher and frame callbacks share one writer. Success keeps the fast path.
void publish() {
  static std::atomic<uint64_t> next{0};
  uint64_t due = next.load(std::memory_order_relaxed);
  if (due == UINT64_MAX || home_clock_ms() < due) return;
  if (next.compare_exchange_strong(due, UINT64_MAX) && !tell()) next.store(home_clock_ms() + kLookEveryMs);
}

}  // namespace

void picture_shown(uint32_t id, const hostlink::Picture& picture) {
  static const bool here = identity::vision();
  static std::atomic<uint64_t> last{0};
  if (!here) return;
  if (home_seen()) return publish();
  if (!look_due(home_clock_ms(), last)) return;
  iosurface::cpu_reads(id);
  picture_now(picture);
}

bool picture_now(const hostlink::Picture& picture) {
  if (!is_picture(lit_points(picture))) return false;
  home_see();
  publish();
  return true;
}

}  // namespace idroid::vision
