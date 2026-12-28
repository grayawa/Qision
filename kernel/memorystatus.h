// SPDX-License-Identifier: GPL-3.0-or-later

// Per-process Jetsam limits and priority state (BSD memorystatus_control and _posix_spawnattr).
//
// Interface numbers and struct layouts follow XNU bsd/sys/kern_memorystatus.h and
// bsd/sys/spawn_internal.h (verified against visionOS 27.3 libsystem_kernel and RunningBoard).
// Limits stored here are answered honestly to callers (RunningBoard, WebKit/JSC, task_info,
// os_proc_available_memory) and are non-fatal: ikernel does not kill processes for crossing
// their limit because every guest process carries ikernel's own mappings and host page tables.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace idroid::memorystatus {

// memorystatus_control(2) command numbers (bsd/sys/kern_memorystatus.h).
enum : uint32_t {
  kCmdGetPriorityList = 1,
  kCmdSetPriorityProperties = 2,
  kCmdGetSnapshot = 3,
  kCmdSetHighWaterMark = 6,
  kCmdSetMemlimitProperties = 7,
  kCmdGetMemlimitProperties = 8,
  kCmdGetMemlimitExcess = 13,
  kCmdConvertMemlimitMb = 28,
};

// memorystatus_priority_entry_t (24 bytes, cmd=1 single-pid query).
struct PriorityEntry {
  int32_t pid;
  int32_t priority;
  uint64_t user_data;
  int32_t limit;
  uint32_t state;
};
static_assert(sizeof(PriorityEntry) == 24);

// memorystatus_priority_properties_t (16 bytes, cmd=2).
struct PriorityProperties {
  int32_t priority;
  uint32_t pad;
  uint64_t user_data;
};
static_assert(sizeof(PriorityProperties) == 16);

// memorystatus_memlimit_properties_t (16 bytes) and properties2 (24 bytes, cmds=7,8).
struct MemlimitProperties {
  int32_t active_mb;
  uint32_t active_attr;
  int32_t inactive_mb;
  uint32_t inactive_attr;
};
static_assert(sizeof(MemlimitProperties) == 16);

// Per-process state stored in Proc (zero-initialized = unset / default task limit).
struct State {
  bool priority_set;
  int32_t priority;     // jetsam priority band when priority_set
  uint64_t user_data;   // opaque user_data from cmd=2
  int32_t active_mb;    // 0: default (max_task_pmem), -1: unlimited (memsize), >0: MiB
  int32_t inactive_mb;  // 0: default (max_task_pmem), -1: unlimited (memsize), >0: MiB
};

// Jetsam fields extracted from Darwin _posix_spawnattr (offsets 0x40..0x4f):
//   +0x40 uint16_t psa_jetsam_flags
//   +0x44 int32_t  psa_priority
//   +0x48 int32_t  psa_memlimit_active
//   +0x4c int32_t  psa_memlimit_inactive
inline constexpr size_t kSpawnAttrJetsamEnd = 0x50;

struct SpawnJetsam {
  bool set;
  int32_t priority;
  int32_t active_mb;    // XNU convention: -1 default, 0 unlimited, >0 MiB
  int32_t inactive_mb;  // XNU convention: -1 default, 0 unlimited, >0 MiB
};

inline SpawnJetsam parse_spawn_jetsam(const uint8_t* buf, size_t len) {
  SpawnJetsam out{};
  if (!buf || len < kSpawnAttrJetsamEnd) return out;
  uint16_t flags = 0;
  memcpy(&flags, buf + 0x40, sizeof flags);
  if (flags == 0) return out;
  out.set = true;
  memcpy(&out.priority, buf + 0x44, sizeof out.priority);
  memcpy(&out.active_mb, buf + 0x48, sizeof out.active_mb);
  memcpy(&out.inactive_mb, buf + 0x4c, sizeof out.inactive_mb);
  return out;
}

// Encodes an XNU MiB limit (-1 default, 0 unlimited, >0 MiB) into State's zero-safe form.
inline int32_t encode_limit_mb(int32_t xnu_mb) {
  if (xnu_mb < 0) return 0;   // default (max_task_pmem)
  if (xnu_mb == 0) return -1; // unlimited (memsize)
  return xnu_mb;
}

// Resolves a stored limit into effective MiB.
inline int32_t resolve_stored_mb(int32_t stored_mb, int32_t default_mb, int32_t memsize_mb) {
  if (stored_mb < 0) return memsize_mb;
  if (stored_mb == 0) return default_mb;
  return stored_mb;
}

// Resolves an XNU MiB input directly (MEMORYSTATUS_CMD_CONVERT_MEMLIMIT_MB).
inline int32_t convert_xnu_mb(int32_t xnu_mb, int32_t default_mb, int32_t memsize_mb) {
  return resolve_stored_mb(encode_limit_mb(xnu_mb), default_mb, memsize_mb);
}

inline void apply_spawn_jetsam(State* s, const SpawnJetsam& j) {
  if (!j.set) return;
  s->priority_set = true;
  s->priority = j.priority;
  s->active_mb = encode_limit_mb(j.active_mb);
  s->inactive_mb = encode_limit_mb(j.inactive_mb);
}

inline void apply_limits(State* s, int32_t xnu_active_mb, int32_t xnu_inactive_mb) {
  s->active_mb = encode_limit_mb(xnu_active_mb);
  s->inactive_mb = encode_limit_mb(xnu_inactive_mb);
}

inline void apply_priority(State* s, int32_t priority, uint64_t user_data) {
  s->priority_set = true;
  s->priority = priority;
  s->user_data = user_data;
}

// Minimum interval between self /proc/self/smaps_rollup walks. Between walks, footprint tracks
// the delta of RssAnon + VmSwap from /proc/self/status, clamped at 0.
inline constexpr uint64_t kSelfRollupIntervalMs = 1000;

inline uint64_t footprint_with_delta(uint64_t base_fp, uint64_t base_anon_swap, uint64_t cur_anon_swap) {
  if (cur_anon_swap >= base_anon_swap) return base_fp + (cur_anon_swap - base_anon_swap);
  const uint64_t drop = base_anon_swap - cur_anon_swap;
  return base_fp > drop ? base_fp - drop : 0;
}

}  // namespace idroid::memorystatus
