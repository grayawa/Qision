// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of gpu-host's MapWatcher: what a line of /proc/self/maps counts as, when the count
// is said, and that this process's own mappings are seen to grow.
#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "../../gpu/host/map_watch.hpp"

namespace {

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

void kinds() {
  const char text[] =
      "7a00000000-7a00007000 rw-p 00000000 00:00 0    [anon:scudo:secondary]\n"
      "7a00007000-7a00008000 ---p 00000000 00:00 0    [anon:scudo:secondary]\n"
      "7b00000000-7b00010000 rw-s 00100000 00:05 123  /dev/kgsl-3d0\n"
      "7c00000000-7c00010000 r-xp 00000000 fe:00 456  /system/lib64/libc.so\n"
      "7d00000000-7d00010000 rw-p 00000000 00:00 0 \n";
  MapCount whole;
  whole.add(text, strlen(text));
  check(whole.total() == 5 && whole.heap() == 1 && whole.guard() == 1 && whole.gpu() == 1 &&
            whole.other() == 2,
        "each kind of line is counted once");
  MapCount pieces;
  for (size_t i = 0; i < strlen(text); i++) pieces.add(text + i, 1);
  check(pieces.total() == 5 && pieces.heap() == 1 && pieces.guard() == 1 && pieces.gpu() == 1,
        "pieces that end anywhere count alike");
  MapCount lone;
  std::vector<char> path(3000, 'x');
  path.push_back('\n');
  lone.add(path.data(), path.size());
  check(lone.total() == 1, "a line longer than the buffer is one line");
}

void alarms() {
  MapAlarm alarm(10000);
  check(alarm.look(3999) == 0, "quiet below the first step");
  check(alarm.look(4000) == 40, "said at 40 percent");
  check(alarm.look(4500) == 0, "said once");
  check(alarm.look(3500) == 0 && alarm.look(4100) == 0, "a small dip does not say it again");
  check(alarm.look(9200) == 90, "a jump says the highest step alone");
  check(alarm.look(7600) == 0 && alarm.look(9100) == 90, "far enough below, a step counts as new");
  check(alarm.look(100) == 0 && alarm.look(4000) == 40, "and so after a fall to nothing");
  check(alarm.next(100).count() == 5 && alarm.next(4000).count() == 1, "looked at more often from 40 percent");
}

void own() {
  MapCount before, after;
  check(MapWatcher::count("/proc/self/maps", &before) && before.total() > 0, "this process's maps are read");
  const long page = sysconf(_SC_PAGESIZE);
  constexpr int kPairs = 500;
  // Neighbours of different access cannot be one mapping.
  char* room = static_cast<char*>(
      mmap(nullptr, page * kPairs * 2, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  for (int i = 0; i < kPairs; i++) mprotect(room + 2 * i * page, page, PROT_READ | PROT_WRITE);
  check(MapWatcher::count("/proc/self/maps", &after), "and again");
  check(after.total() >= before.total() + 2 * kPairs - 2 && after.guard() >= before.guard() + kPairs - 1,
        "a thousand more are seen, half of them guards");
  munmap(room, page * kPairs * 2);
  check(MapWatcher::limit() >= 1000, "the limit is known");
  MapCount none;
  check(!MapWatcher::count("/proc/self/nothing", &none), "a file that is not there is an error");
}

void stops() {
  MapWatcher watcher;
  watcher.start([](unsigned, const MapCount&, size_t) {});
  const auto since = std::chrono::steady_clock::now();
  watcher.stop();
  check(std::chrono::steady_clock::now() - since < std::chrono::seconds(2), "it ends without waiting its time out");
}

}  // namespace

int main() {
  kinds();
  alarms();
  own();
  stops();
  printf("%s\n", failures ? "FAILED" : "passed");
  return failures != 0;
}
