// SPDX-License-Identifier: GPL-3.0-or-later

// gpu-host's line about the CPU locks of surfaces (gpu/host/lock_notes.hpp): a second of one
// process's locks gives one line, with what they copied; processes do not mix; nothing is said
// before the second is over, and the name is asked for only where a line is made.
//   scripts/test-host.sh
#include <cstdio>
#include <cstring>
#include <string>

#include "../../gpu/host/lock_notes.hpp"

static int failures;
static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

int main() {
  LockNotes notes;
  int asked = 0;
  auto compositor = [&] { ++asked; return std::string("7 compositor"); };
  auto other = [&] { ++asked; return std::string("9 other"); };

  // 37 locks in a second, as a compositor that locks its picture at each swap: 12 ms each, a copy in all but one.
  std::string line;
  uint64_t now = 5000000;
  for (int i = 0; i < 37; ++i, now += 27000) {
    line = notes.note(7, i != 3, i == 20 ? 30000 : 12000, now, compositor);
    check(line.empty(), "nothing within the second");
    // Another process's lock in between changes nothing of this one's.
    if (i == 10) check(notes.note(9, false, 100, now, other).empty(), "the other's first lock says nothing");
  }
  check(asked == 0, "no name was asked for yet");
  now += 1000;  // 37 x 27 ms and this: the second is over
  line = notes.note(7, true, 12000, now, compositor);
  check(asked == 1, "the name is asked for once, for the line");
  check(line == "surface locks: 7 compositor: 38 in 1.00 s, 474.0 ms here (longest 30.0); 37 of them wrote the GPU's "
                "copy to the pages, 462.0 ms",
        "the second's line");
  if (failures) printf("  %s\n", line.c_str());

  // The next second begins anew.
  check(notes.note(7, false, 50, now + 1000, compositor).empty(), "a new second");
  line = notes.note(7, false, 50, now + 1001000, compositor);
  check(line == "surface locks: 7 compositor: 2 in 1.00 s, 0.1 ms here (longest 0.1); 0 of them wrote the GPU's copy "
                "to the pages, 0.0 ms",
        "locks that copy nothing");
  if (failures) printf("  %s\n", line.c_str());

  // The other process, which locked once long ago: its line covers the time since.
  line = notes.note(9, true, 8000, now + 2000000, other);
  check(strstr(line.c_str(), "surface locks: 9 other: 2 in ") && strstr(line.c_str(), "1 of them wrote"),
        "a process that locks seldom");

  // A clock that goes back says nothing and loses nothing.
  check(notes.note(11, false, 10, 9000000, other).empty() && notes.note(11, false, 10, 8000000, other).empty(),
        "an older time");
  line = notes.note(11, false, 10, 10000001, other);
  check(strstr(line.c_str(), ": 3 in 1.00 s"), "and the count goes on");

  // Many processes that lock once and end do not stay.
  for (int pid = 100; pid < 100 + 2 * static_cast<int>(LockNotes::kMost); ++pid) notes.note(pid, false, 1, 1, other);
  line = notes.note(7, false, 1, 20000000, compositor);
  check(line.empty(), "after many others a second begins again");

  printf(failures ? "FAILED\n" : "PASSED\n");
  return failures != 0;
}
