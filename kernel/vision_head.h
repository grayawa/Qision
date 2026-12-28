// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: visionOS's head pose, from the panel link's 'IXHP' to the firmware that asks for it.
//
// The host app says where the wearer's head is and how its room lies in visionOS's world, which begins at the head. arkitd is
// told the same (vision_tracking.h), and visionOS asks arkitd. backboardd serves the panel link, so it alone writes; every
// process reads. fwprep has wakeboardd ask ikernel about the eyes and its frames (tools/fwprep/vision.go), with calls that
// no other system makes.
#pragma once
#include <cstdint>

#include "frame_view.h"
#include "vision_eyes.h"
#include "vision_pose.h"

namespace idroid::vision_head {

// Shared state, before the first fork.
void init();

// An 'IXHP' record of a connection (hostlink.h), its time (0: now) and its floats, the first
// vision_pose::kSampleFloats of `floats`; and the connection's end.
void sent(int source, uint32_t flags, uint64_t time_ns, const float* floats);
void gone(int source);

// The head now, for what else happens where the head is (vision_input.h), and the sender's axes in
// visionOS's world, for what it says of its own room.
vision_pose::Pose now();
vision_pose::Pose room();
// The head at a time in the sender's axes, and the number of those (they are laid anew now and then).
vision_pose::Pose in_room(uint64_t time_ns, uint32_t* number);
// The world begins at the head, once: with the first head that arkitd is given (vision_tracking.h). In the process that serves the panel link.
void begin(uint64_t time_ns);

// --vision-eyes: visionOS draws a picture for each eye. Set before the first fork.
extern vision_eyes::Eyes g_eyes;

// From where the frame was drawn whose swap this process is giving now: what wakeboardd said last
// (kFrameCall), once. `swap` is for --log frames.
FrameView take_frame(uint32_t swap);

// The calls the patched firmware makes (tools/fwprep/vision.go): `svc #0x80` with one of these in x16.
constexpr bool is_call(uint64_t number) { return number >= 0x56510000 && number <= 0x56550000 && !(number & 0xffff); }
void call(uint64_t number, uint64_t* x, uint64_t sp);

// wakeboardd, as it describes the display to who draws. Whether there is one view: x1 says if the
// display has one alone, and comes back 0 with two eyes.
constexpr uint64_t kMonoCall = 0x56510000;
// How the views lie in a drawable: x21 is the preferences' layout; x1 comes back with two eyes as 2, a
// layer for each, and x0 as the call after it wants it.
constexpr uint64_t kLayoutCall = 0x56520000;
// The configuration on its way to the render thread, at sp; x19 is the back end's state. Comes back
// with the size of a view in x3, and x0 and x1 as the call after it wants them.
constexpr uint64_t kConfigCall = 0x56530000;
// A frame is composited and is given to the display next: x20 is the descriptor it was drawn from.
// Comes back with x0 to x2 as the call after it wants them.
constexpr uint64_t kFrameCall = 0x56540000;
// How many views a frame's composite has, each a part of the display's width: x19 is the back end's
// state and x20 the frame's descriptor, which come back in x0 and x1, and the number in x2: 2 for
// two layers, and 1 for a texture that lies as the display does.
constexpr uint64_t kViewsCall = 0x56550000;
}  // namespace idroid::vision_head
