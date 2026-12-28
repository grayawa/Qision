// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of gpu-host's count of the surface RAM: pages somebody wrote, those of surfaces the
// GPU has, a part that begins inside a run of them, pages taken back, when to count, and when a count is
// worth a line.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "../../gpu/host/surface_ram.hpp"

namespace {

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

constexpr uint64_t kPage = 16384;

bool is(const SurfaceRamCount& c, uint64_t file, uint64_t gpu, uint64_t outdated) {
  return c.file == file * kPage && c.gpu == gpu * kPage && c.outdated == outdated * kPage;
}

void counts() {
  const int fd = static_cast<int>(syscall(SYS_memfd_create, "surfaces", MFD_CLOEXEC));
  const uint64_t size = 64 * kPage;
  check(fd >= 0 && ftruncate(fd, size) == 0, "a file");
  auto* at = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
  check(at != MAP_FAILED, "mapped");
  SurfaceRamCount now;
  check(count_surface_ram(fd, size, {{0, 4 * kPage, false}}, &now) && is(now, 0, 0, 0) && now.surfaces == 1,
        "an empty file holds nothing");
  for (uint64_t page : {2, 3, 4, 5, 20, 63}) memset(at + page * kPage, 1, kPage);
  check(count_surface_ram(fd, size, {}, &now) && is(now, 6, 0, 0), "written pages count, no surface open");
  // Out of order; the first two meet inside the run of pages 2 to 5.
  const std::vector<SurfaceRamPart> parts = {
      {60 * kPage, 4 * kPage, true}, {4 * kPage, 8 * kPage, false}, {0, 4 * kPage, true}, {30 * kPage, kPage, true}};
  check(count_surface_ram(fd, size, parts, &now) && is(now, 6, 5, 3) && now.surfaces == 4,
        "each surface has its own pages of a run");
  check(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 4 * kPage) == 0 &&
            count_surface_ram(fd, size, parts, &now) && is(now, 4, 3, 1),
        "pages taken back do not count");
  check(surface_ram_held(fd) == 4 * kPage, "the kernel's own count is the same");
  check(surface_ram_held(-1) == 0, "and none of no file");
  // As the device gives pages back: through a mapping, seen by every other one of the file.
  auto* other = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
  check(other != MAP_FAILED && other[20 * kPage] == 1 && madvise(at + 20 * kPage, kPage, MADV_REMOVE) == 0 &&
            surface_ram_held(fd) == 3 * kPage && other[20 * kPage] == 0 && other[5 * kPage] == 1,
        "a page given back through a mapping is gone from all, and reads zero");
  munmap(other, size);
  const uint64_t held = surface_ram_held(fd);
  check(surface_ram_empty(fd, 3 * kPage, 2 * kPage) == kPage && surface_ram_held(fd) == held - kPage && at[4 * kPage] == 0 &&
            at[5 * kPage] == 1,
        "a part emptied gives back what it held, and nothing beside it");
  check(surface_ram_empty(fd, 0, 2 * kPage) == 0 && surface_ram_empty(-1, 0, kPage) == 0, "nothing where nothing was");
  check(!count_surface_ram(-1, size, {}, &now), "no file, no count");
  munmap(at, size);
  close(fd);
}

void lines() {
  SurfaceRamCount said, now;
  said.file = 100, said.gpu = 50;
  now = said;
  check(!now.moved(said, 10), "the same is no news");
  now.file = 110;
  check(now.moved(said, 10), "more in the file is");
  now = said, now.gpu = 40;
  check(now.moved(said, 10), "and less at the GPU");
  now = said, now.outdated = 50;
  check(!now.moved(said, 10), "pages that only grew old are none");
}

void pace() {
  SurfaceRamPace pace(10);
  int due = 0;
  for (int second = 0; second < 10; ++second) due += pace.due(9);
  check(due == 2, "at rest every fifth second");
  check(!pace.due(18), "a little more waits");
  check(pace.due(19), "a step more is counted at once");
  check(pace.due(9), "and a step less");
  due = 0;
  for (int second = 0; second < 4; ++second) due += pace.due(9);
  check(due == 0 && pace.due(9), "five seconds from the last count on");
}

}  // namespace

int main() {
  counts();
  lines();
  pace();
  printf("%d failures\n", failures);
  return failures != 0;
}
