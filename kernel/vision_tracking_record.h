// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what ikernel does with the headset's tracking records (vision_tracking_layout.h) and with the memory
// they lie in. Nothing of the rest of ikernel here.
#pragma once
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "vision_tracking_layout.h"

namespace idroid::vision_tracking {

using Record = IdtrRecord;
using Hand = IdtrHand;
using Joint = IdtrJoint;
using Gaze = IdtrGaze;
using Memory = IdtmMemory;
using Slot = IdtmSlot;

constexpr uint32_t kVersion = kIdtrVersion;
constexpr uint32_t kKinds = kIdtrHead | kIdtrHands | kIdtrGaze | kIdtrNow;
constexpr uint32_t with_head(uint32_t kinds) { return kinds & kKinds ? (kinds & kKinds) | kIdtrHead : 0; }

constexpr uint32_t kFirstSlot = 1024, kSlotSize = 2560, kSlots = 8;
constexpr uint64_t kMemoryBytes = 32768;
static_assert(kIdtmNowAt + sizeof(IdtrNow) <= kFirstSlot && sizeof(Slot) <= kSlotSize && kFirstSlot + kSlots * kSlotSize <= kMemoryBytes);

inline uint64_t newest(const Memory* m) { return __atomic_load_n(&m->newest, __ATOMIC_ACQUIRE); }
inline void set_newest(Memory* m, uint64_t n) { __atomic_store_n(&m->newest, n, __ATOMIC_RELEASE); }

inline void begin(Memory* m) {
  m->magic = kIdtmMagic;
  m->version = kVersion;
  m->first_slot = kFirstSlot;
  m->slot_size = kSlotSize;
  m->slots = kSlots;
}

// A record of a host's as ikernel takes it: false if it is none, or holds a number that is none.
inline bool acceptable(const Record& r) {
  if (r.magic != kIdtrMagic || r.version != kVersion || r.size != sizeof(Record) || r.state > kIdtrStateLost) return false;
  auto finite = [](const float* f, size_t n) {
    for (size_t i = 0; i < n; ++i)
      if (!std::isfinite(f[i])) return false;
    return true;
  };
  if (!finite(&r.display_rate, 1) || !finite(r.head.position, 13) || !finite(r.gaze.origin, 6)) return false;
  for (const Hand& h : r.hands) {
    if (!finite(&h.strength, 7)) return false;
    for (const Joint& j : h.joints)
      if (!finite(j.pose.position, 8)) return false;
  }
  return true;
}

// Leaves of a record what `kinds` names. The head now is in no record.
inline void keep_only(Record* r, uint32_t kinds) {
  r->kinds &= kinds & ~static_cast<uint32_t>(kIdtrNow);
  if (!(r->kinds & kIdtrHands)) memset(r->hands, 0, sizeof r->hands);
  if (!(r->kinds & kIdtrGaze)) memset(&r->gaze, 0, sizeof r->gaze);
  if (!(r->kinds & kIdtrHead)) memset(r, 0, sizeof *r);
}

// One writer at a time (a lock of the caller's); readers take none (idtm_take).
inline void write_slot(Memory* m, uint64_t n, uint64_t busy, uint64_t done, const auto& change) {
  Slot* s = const_cast<Slot*>(idtm_slot(m, n));
  __atomic_store_n(&s->sequence, busy, __ATOMIC_RELAXED);
  std::atomic_thread_fence(std::memory_order_release);
  change(&s->record);
  __atomic_store_n(&s->sequence, done, __ATOMIC_RELEASE);
}
inline void put(Memory* m, uint64_t n, const Record& r) {
  write_slot(m, n, 2 * n - 1, 2 * n, [&](Record* to) { memcpy(to, &r, sizeof r); });
  set_newest(m, n);
}

// The same for the head now. Nothing at all with no flags.
inline void put_now(Memory* m, const IdtrNow& now) {
  auto* const to = reinterpret_cast<IdtrNow*>(reinterpret_cast<char*>(m) + kIdtmNowAt);
  const uint32_t sequence = (to->sequence + 1) | 1;
  __atomic_store_n(&to->sequence, sequence, __ATOMIC_RELAXED);
  std::atomic_thread_fence(std::memory_order_release);
  constexpr size_t kAfter = offsetof(IdtrNow, flags);
  if (now.flags) memcpy(&to->flags, &now.flags, sizeof now - kAfter);
  else memset(&to->flags, 0, sizeof now - kAfter);
  __atomic_store_n(&to->sequence, sequence + 1, __ATOMIC_RELEASE);
}

// Takes out of every slot what `kinds` does not name; with none left, the whole record and its sequence.
inline void clear(Memory* m, uint32_t kinds) {
  for (uint64_t n = 1; n <= kSlots; ++n) {
    const uint64_t sequence = idtm_slot(m, n)->sequence;
    write_slot(m, n, sequence | 1, kinds ? sequence : 0, [&](Record* r) { keep_only(r, kinds); });
  }
  if (!(kinds & kIdtrNow)) put_now(m, {});
  m->kinds = kinds;
}

}  // namespace idroid::vision_tracking
