// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Pision: the states of purgeable memory (mach/vm_purgable.h), as an IOSurface has them
// (IOSurfaceSetPurgeable; iosurface.cpp carries them out). A program says of a surface it could draw
// again that the system may take its memory while memory is short, and is told at its next change of
// the state whether it did. The rules are macOS's own answers (tests/abi/iosurfacepurge.c).

#include <cstdint>

namespace idroid::purgeable {

inline constexpr uint8_t kNonVolatile = 0, kVolatile = 1, kEmpty = 2, kKeepCurrent = 3;

struct State {
  uint8_t now = kNonVolatile;
  uint64_t since = 0;  // when it was made volatile: the oldest is taken first
};

// Two bits are the state, and these must be 0. The bits above say in which order and group volatile
// memory goes: accepted, and here all of it goes by its age.
inline constexpr bool valid(uint64_t asked) { return !(asked & 0xc); }

// The state asked for at `now_ns`. Returns the one before it; *empties: the contents are to be thrown
// away now. What is empty stays so when it is made volatile, whatever was written there since: it is
// the program's again only once it says that it needs it.
inline uint8_t change(State& s, uint64_t asked, uint64_t now_ns, bool* empties) {
  const uint8_t old = s.now, want = asked & 3;
  *empties = want == kEmpty;
  if (want == kKeepCurrent || (want == kVolatile && old == kEmpty)) return old;
  s.now = want;
  if (want == kVolatile) s.since = now_ns;
  return old;
}

}  // namespace idroid::purgeable
