// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the record of PICO's tracking for one frame, and the memory arkitd reads it from, as plain C for
// all who have to do with it: the OpenXR host makes the record (app/xr/jni/xr_record.h), ikernel hands it on
// (vision_tracking.h), code in arkitd reads it. docs/vision/tracking.md, "The record". Version 1, fixed.
//
// Little-endian. Metres, radians, seconds. A pose is a position and an orientation (x, y, z, w). Every pose
// and every velocity is in the axes of the host's room, OpenXR's: x right, y up, -z ahead. What is not known
// is zero, and its flag says so. Spare bytes are zero: a later version only uses them, or appends.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
#define IDTR_ASSERT(what) static_assert(what, #what)
#else
#define IDTR_ASSERT(what) _Static_assert(what, #what)
#endif

enum { kIdtrMagic = 0x52545849 /* 'IXTR' */, kIdtmMagic = 0x4d544449 /* 'IDTM' */, kIdtrVersion = 1 };

// The kinds, as an open and a record name them. All bring the head along. Now is no part of the record: the head
// at this moment, in IdtrNow.
enum { kIdtrHead = 1, kIdtrHands = 2, kIdtrGaze = 4, kIdtrNow = 8 };
enum { kIdtrWornKnown = 1, kIdtrWorn = 2, kIdtrLast = 4 };  // IdtrRecord.flags; the last: of this sender's, for now
enum { kIdtrStateUnknown = 0, kIdtrStateNormal = 1, kIdtrStateLimited = 2, kIdtrStateLost = 3 };
// A pose's flags. The first four are OpenXR's own: known, and seen rather than guessed.
enum { kIdtrOrientationValid = 1, kIdtrPositionValid = 2, kIdtrOrientationTracked = 4, kIdtrPositionTracked = 8,
       kIdtrVelocityValid = 16, kIdtrAngularVelocityValid = 32 };
// A hand's. The last pinch was cut off: the hand was lost, or the host took it, and the fingers did not open.
enum { kIdtrHandTracked = 1, kIdtrWristVelocity = 2, kIdtrWristAngularVelocity = 4, kIdtrPinching = 8,
       kIdtrStrengthKnown = 16, kIdtrPinchCutOff = 32 };

enum { kIdtrJoints = 26 };  // XR_EXT_hand_tracking's: the palm, the wrist, the thumb's 4, 5 of each finger

typedef struct {
  float position[3], orientation[4];
} IdtrPose;
typedef struct {
  IdtrPose pose;
  float radius;
  uint32_t flags;
} IdtrJoint;
typedef struct {
  uint32_t flags;
  uint32_t found;    // goes up each time the hand is back after it was lost
  uint32_t pinches;  // goes up with each beginning
  float strength;    // 0 to 1
  float velocity[3], angular_velocity[3];  // the wrist's
  uint8_t spare[24];
  IdtrJoint joints[kIdtrJoints];
  uint8_t spare2[24];
} IdtrHand;
typedef struct {
  uint32_t flags;
  uint32_t spare;
  uint64_t sample_ns;    // CLOCK_MONOTONIC; 0: not told
  uint64_t sample_mach;  // ikernel's
  float origin[3], direction[3];  // raw: without a filter of ours
  uint8_t spare2[48];
} IdtrGaze;
typedef struct {
  uint32_t magic, version, size, kinds;
  uint32_t number, flags, state;
  float display_rate;             // 0: not known
  uint64_t time_ns;               // the moment all poses are for, CLOCK_MONOTONIC: a predicted one
  uint64_t made_ns;
  uint64_t time_mach, made_mach;  // ikernel's: the same two, in ticks of mach_absolute_time
  uint32_t room;                  // goes up each time the room's origin jumps
  uint32_t head_flags;
  IdtrPose head;
  float velocity[3], angular_velocity[3];
  uint32_t spare;
  IdtrPose world;                 // ikernel's: the room in visionOS's world
  uint32_t world_known;
  IdtrGaze gaze;
  IdtrHand hands[2];              // the left one, the right one
} IdtrRecord;
IDTR_ASSERT(sizeof(IdtrPose) == 28 && sizeof(IdtrJoint) == 36 && sizeof(IdtrHand) == 1024 && sizeof(IdtrGaze) == 96);
IDTR_ASSERT(offsetof(IdtrHand, joints) == 64 && offsetof(IdtrRecord, time_ns) == 32 && offsetof(IdtrRecord, room) == 64);
IDTR_ASSERT(offsetof(IdtrRecord, head) == 72 && offsetof(IdtrRecord, world) == 128 && offsetof(IdtrRecord, gaze) == 160);
IDTR_ASSERT(offsetof(IdtrRecord, hands) == 256 && sizeof(IdtrRecord) == 2304);

// The memory: this, then the slots. The newest record, number n, is in slot (n - 1) % slots, complete where
// the slot's sequence is 2n before and after it was read.
typedef struct {
  uint32_t magic, version, first_slot, slot_size, slots;
  uint32_t kinds;    // that are on
  uint32_t flags;    // kIdtmConnected: a host sends
  uint32_t session;  // goes up with each host that begins to send
  uint64_t newest;   // n; 0: none yet. It never goes back while ikernel runs, also where the slots are cleared
} IdtmMemory;
enum { kIdtmConnected = 1 };
// The head as it is and not as it will be when a frame is seen, about 200 times a second while kIdtrNow is asked for.
// It has a place of its own, and no slots: only the last one counts.
typedef struct {
  uint32_t sequence;  // odd while it is written
  uint32_t flags;     // a pose's; 0: not known
  uint64_t time_ns;   // the moment it is for, CLOCK_MONOTONIC
  uint64_t time_mach;
  uint32_t room;      // as the record's
  IdtrPose head;
  float velocity[3], angular_velocity[3];
  uint32_t world_known;
  IdtrPose world;     // as the record's
} IdtrNow;
enum { kIdtmNowAt = 64 };  // in the memory
IDTR_ASSERT(sizeof(IdtmMemory) <= kIdtmNowAt && offsetof(IdtrNow, head) == 28 && sizeof(IdtrNow) == 112);
typedef struct {
  uint64_t sequence;
  uint8_t spare[56];
  IdtrRecord record;
} IdtmSlot;
IDTR_ASSERT(offsetof(IdtmMemory, newest) == 32 && offsetof(IdtmSlot, record) == 64);

static inline const IdtmSlot* idtm_slot(const IdtmMemory* m, uint64_t n) {
  return (const IdtmSlot*)((const uint8_t*)m + m->first_slot + (n - 1) % m->slots * m->slot_size);
}

// Copies the head for a reader. 0: it is not known.
static inline int idtm_now(const IdtmMemory* m, IdtrNow* out) {
  const IdtrNow* now = (const IdtrNow*)((const uint8_t*)m + kIdtmNowAt);
  for (int tries = 0; tries < 8; ++tries) {
    const uint32_t before = __atomic_load_n(&now->sequence, __ATOMIC_ACQUIRE);
    memcpy(out, now, sizeof *out);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (!(before & 1) && __atomic_load_n(&now->sequence, __ATOMIC_RELAXED) == before) return out->flags != 0;
  }
  return 0;
}

// Copies record n for a reader. 0: it is not there, or was written over meanwhile.
static inline int idtm_take(const IdtmMemory* m, uint64_t n, IdtrRecord* out) {
  if (!n || !m->slots) return 0;
  const IdtmSlot* s = idtm_slot(m, n);
  if (__atomic_load_n(&s->sequence, __ATOMIC_ACQUIRE) != 2 * n) return 0;
  memcpy(out, &s->record, sizeof *out);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  return __atomic_load_n(&s->sequence, __ATOMIC_RELAXED) == 2 * n;
}
