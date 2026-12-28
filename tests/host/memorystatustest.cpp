// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of per-process memory limits (kernel/memorystatus.h).
//   scripts/test-host.sh
#include "../../kernel/memorystatus.h"

#include <cstdio>

namespace {

using namespace idroid::memorystatus;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

}  // namespace

int main() {
  // 1. Limit encoding & resolution (zero-safe default, -1 unlimited, >0 MiB).
  {
    State s{};
    check(!s.priority_set && s.active_mb == 0 && s.inactive_mb == 0, "zero-initialized state is unset");
    check(resolve_stored_mb(s.active_mb, 7700, 15400) == 7700, "unset active resolves to max_task_pmem");
    check(convert_xnu_mb(-1, 7700, 15400) == 7700, "cmd=28(-1) converts to max_task_pmem");
    check(convert_xnu_mb(0, 7700, 15400) == 15400, "cmd=28(0) converts to physical memsize");
    check(convert_xnu_mb(300, 7700, 15400) == 300, "cmd=28(300) returns 300");

    apply_limits(&s, 300, 150);
    check(resolve_stored_mb(s.active_mb, 7700, 15400) == 300 &&
              resolve_stored_mb(s.inactive_mb, 7700, 15400) == 150,
          "explicit active and inactive limits kept separately");

    apply_limits(&s, 0, -1);
    check(resolve_stored_mb(s.active_mb, 7700, 15400) == 15400 &&
              resolve_stored_mb(s.inactive_mb, 7700, 15400) == 7700,
          "0 stores unlimited and -1 resets to max_task_pmem");

    apply_priority(&s, 40, 0x1234);
    check(s.priority_set && s.priority == 40 && s.user_data == 0x1234, "priority and user_data kept");

    // Footprint status-delta interpolation between 1 s smaps_rollup walks (never below 0).
    check(footprint_with_delta(4ull << 20, 20ull << 20, 20ull << 20) == (4ull << 20),
          "zero status delta preserves rollup footprint");
    check(footprint_with_delta(4ull << 20, 20ull << 20, 32ull << 20) == (16ull << 20),
          "positive status delta adds to rollup footprint");
    check(footprint_with_delta(16ull << 20, 32ull << 20, 20ull << 20) == (4ull << 20),
          "negative status delta subtracts from rollup footprint");
    check(footprint_with_delta(4ull << 20, 20ull << 20, 10ull << 20) == 0,
          "negative status delta larger than base clamps to 0");
  }

  // 2. _posix_spawnattr jetsam parsing (offsets 0x40..0x4f).
  {
    uint8_t buf[0x50] = {};
    check(!parse_spawn_jetsam(buf, 0x40).set, "short attr buffer has no jetsam fields");
    check(!parse_spawn_jetsam(buf, sizeof buf).set, "zero flags means jetsam not set");
    uint16_t flags = 0x8000;
    int32_t prio = 40, act = 300, inact = 100;
    memcpy(buf + 0x40, &flags, 2);
    memcpy(buf + 0x44, &prio, 4);
    memcpy(buf + 0x48, &act, 4);
    memcpy(buf + 0x4c, &inact, 4);
    SpawnJetsam j = parse_spawn_jetsam(buf, sizeof buf);
    check(j.set && j.priority == 40 && j.active_mb == 300 && j.inactive_mb == 100,
          "spawnattr jetsam flags, priority, active and inactive limits parsed");
    State s{};
    apply_spawn_jetsam(&s, j);
    check(s.priority_set && s.priority == 40 &&
              resolve_stored_mb(s.active_mb, 7700, 15400) == 300 &&
              resolve_stored_mb(s.inactive_mb, 7700, 15400) == 100,
          "spawnattr jetsam applied to process state");
  }

  printf(failures ? "%d FAILED\n" : "done\n", failures);
  return failures != 0;
}
