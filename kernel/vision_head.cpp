// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: visionOS's head pose (vision_head.h).
#include "vision_head.h"

#include <time.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <type_traits>

#include "log.h"
#include "shm.h"

namespace idroid {
extern char g_exe_path[1024];
}

namespace idroid::vision_head {

using vision_pose::Pose;
using vision_pose::Sample;
using vision_pose::Track;

namespace {

static_assert(std::is_trivially_copyable_v<Track> && sizeof(Track) % 8 == 0);
constexpr int kWords = sizeof(Track) / 8;

// One writer, backboardd; the sequence is odd while it writes.
struct Shared {
  std::atomic<uint32_t> sequence;
  std::atomic<uint64_t> words[kWords];
};
Shared* g_shared = nullptr;
std::mutex g_writer;

uint64_t now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
}

bool read(Track* out) {
  uint64_t raw[kWords];
  // A write is a few dozen stores. One that does not end is that of a backboardd that was killed.
  for (int tries = 0; tries < 10000; ++tries) {
    const uint32_t before = g_shared->sequence.load(std::memory_order_acquire);
    if (before & 1) continue;
    for (int i = 0; i < kWords; ++i) raw[i] = g_shared->words[i].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_shared->sequence.load(std::memory_order_relaxed) != before) continue;
    memcpy(static_cast<void*>(out), raw, sizeof raw);
    return true;
  }
  return false;
}

// Lock held.
void write(const Track& t) {
  uint64_t raw[kWords];
  memcpy(raw, &t, sizeof raw);
  const uint32_t odd = g_shared->sequence.load(std::memory_order_relaxed) | 1;
  g_shared->sequence.store(odd, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  for (int i = 0; i < kWords; ++i) g_shared->words[i].store(raw[i], std::memory_order_relaxed);
  g_shared->sequence.store(odd + 1, std::memory_order_release);
}

// Lock held. This process's own copy: what a killed one was writing is of no use.
Track g_track{};

}  // namespace

void init() {
  g_shared = shm::make<Shared>();
}

void sent(int source, uint32_t flags, uint64_t time_ns, const float* floats) {
  float f[vision_pose::kSampleFloats];
  memcpy(f, floats, sizeof f);
  Sample s;
  if (!g_shared || !vision_pose::sample_of(time_ns ? time_ns : now_ns(), f, &s)) return;
  std::lock_guard<std::mutex> hold(g_writer);
  if (!g_track.live()) logf("ikernel: vision: a head pose from connection %d", source);
  g_track.sent(source, flags, s);
  write(g_track);
}

void gone(int source) {
  if (!g_shared) return;
  std::lock_guard<std::mutex> hold(g_writer);
  if (!g_track.gone(source)) return;
  logf("ikernel: vision: connection %d ended: the head stays where it was", source);
  write(g_track);
}

vision_eyes::Eyes g_eyes;

namespace {
// wakeboardd composites and swaps on one thread; the lock is for whoever swaps besides.
std::mutex g_frame_lock;
FrameView g_frame{};

void frame_drawn(const uint8_t* descriptor) {
  Pose world;
  FrameView view{};
  vision_eyes::Composite composite;
  view.kind = static_cast<uint8_t>(vision_eyes::drawn_from(descriptor, &world, &composite));
  view.orientation[3] = 1;
  if (g_eyes.two) view.flags |= kFrameViewTwoEyes;
  Track t;
  if (g_shared && read(&t)) {
    if (t.live()) view.flags |= kFrameViewLive;
    view.room = t.rooms();
    if (view.kind == kFrameViewRoom) {
      const Pose p = t.in_room(world);
      for (int i = 0; i < 3; ++i) view.position[i] = static_cast<float>(p.position[i]);
      for (int i = 0; i < 4; ++i) view.orientation[i] = static_cast<float>(p.orientation[i]);
    }
  } else if (view.kind == kFrameViewRoom) {
    // Without the transform there is no pose to send. Keep the previous XR picture
    // with its own anchor instead of claiming the new one was drawn at the origin.
    view.kind = kFrameViewNone;
  }
  std::lock_guard<std::mutex> hold(g_frame_lock);
  if (log_on(Log::kFrames)) {
    static vision_eyes::Composite last;
    static FrameView previous;
    const bool changed = view.kind != previous.kind || view.room != previous.room ||
                         memcmp(view.position, previous.position, sizeof view.position) ||
                         memcmp(view.orientation, previous.orientation, sizeof view.orientation);
    logf("frame layers: %llu ns present %u advanced %u tracked %u selected %u pose changed %d",
         static_cast<unsigned long long>(now_ns()), composite.present, composite.changed(last), composite.room,
         composite.selected, changed);
    last = composite;
    previous = view;
  }
  static uint32_t said = 0;
  if (view.kind != kFrameViewNone && view.kind != said) {
    said = view.kind;
    logf("ikernel: vision: frames are drawn for %s", said == kFrameViewRoom ? "the head in the room" : "any head: head-locked");
  }
  g_frame = view;
}
}  // namespace

FrameView take_frame(uint32_t swap) {
  std::unique_lock<std::mutex> hold(g_frame_lock);
  const FrameView view = g_frame;
  g_frame = {};
  hold.unlock();
  // Never the pose: no value of the head, the hands or the gaze goes into a log, at any level.
  if (view.kind == kFrameViewRoom && log_on(Log::kFrames))
    logf("frame view: swap %u flags %u room %u", swap, view.flags, view.room);
  return view;
}

Pose room() {
  Track t;
  return g_shared && read(&t) ? t.room() : Pose{};
}

Pose in_room(uint64_t time_ns, uint32_t* number) {
  Track t;
  if (!g_shared || !read(&t)) return {};
  *number = t.rooms();
  return t.in_room(t.at(time_ns));
}

void begin(uint64_t time_ns) {
  static std::atomic<bool> begun{false};
  if (!g_shared || begun.load(std::memory_order_relaxed)) return;
  std::lock_guard<std::mutex> hold(g_writer);
  if (begun.exchange(true)) return;
  g_track.begin(time_ns);
  write(g_track);
  logf("ikernel: vision: the world begins at the head, %s", g_track.live() ? "tracked" : "at rest");
}

Pose now() {
  Track t;
  return g_shared && read(&t) ? t.at(now_ns()) : Pose{};
}

void call(uint64_t number, uint64_t* x, uint64_t sp) {
  switch (number) {
    case kMonoCall:
      x[1] = static_cast<uint32_t>(x[1]) == 2 && !g_eyes.two;  // what the firmware compares with
      break;
    case kLayoutCall:
      x[0] = x[19];
      x[1] = g_eyes.two ? 2 : x[21];
      break;
    case kConfigCall: {
      uint32_t size[2];
      memcpy(size, reinterpret_cast<const void*>(x[19] + 0x3770), sizeof size);
      if (g_eyes.two) {
        size[0] /= 2;
        logf("ikernel: vision: two eyes, %ux%u per eye", size[0], size[1]);
        vision_eyes::configure(g_eyes, reinterpret_cast<uint8_t*>(sp));
      }
      x[0] = x[19];
      x[1] = x[19] + x[20];
      x[3] = size[0] | static_cast<uint64_t>(size[1]) << 32;
      break;
    }
    case kFrameCall:
      frame_drawn(reinterpret_cast<const uint8_t*>(x[20]));
      x[0] = x[19] + x[27];
      x[1] = x[23];
      x[2] = x[21];
      break;
    case kViewsCall:
      x[0] = x[19];
      x[1] = x[20];
      x[2] = g_eyes.two ? 2 : 1;
      break;
  }
}

}  // namespace idroid::vision_head
