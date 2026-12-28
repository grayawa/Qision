// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: a gaze and two hands, as a test or a controller says them, on their way into arkitd's record of the headset's
// tracking (vision_made_up.h, vision_tracking.h).
//
// They come over the panel link as 'IXNI' (hostlink.h), or as touches on the panel, from tools/panel.py for one, which
// PanelGaze turns into a look and a pinch. A wearer's own eyes and fingers do not come this way: the headset's tracking
// ('IXTR') has them.
//
// Where the head is and what the panel shows of the room is vision_view.h's to say.
//
// No other part of the kernel is needed here, so tests/host/visioninputtest.cpp checks all of it
// on any computer.
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>

#include "vision_eyes.h"
#include "vision_pose.h"

namespace idroid::vision_input {

struct Hand {
  bool tracked = false, pinching = false;
  double position[3] = {};                 // the pinch, in the world
  double orientation[4] = {0, 0, 0, 1};    // x, y, z, w
};

struct NaturalInput {
  double origin[3] = {};     // the gaze: from between the eyes,
  double direction[3] = {};  // a unit vector
  Hand right, left;
  bool ended = false;        // the sender has nothing more to say: visionOS forgets its state
};

// An 'IXNI' record's fields (hostlink.h): false if they are not a gaze and hands.
constexpr size_t kRecordFloats = 20;
// What they are said of: visionOS's world; the head at rest, by a sender that knows no head pose
// (HeadFrame); or the room of the one who sends the head's poses, in the axes of its 'IXHP'.
enum class Axes { kWorld, kAtRest, kRoom };
bool from_record(uint32_t flags, const float (&f)[kRecordFloats], NaturalInput* out, Axes* axes);

// A flag of the record: it is the wearer's own eyes and fingers, which the headset's tracking ('IXTR') has too. What has
// not got it, a controller's ray or a test's look and pinch, reaches visionOS in no other way than this one.
constexpr uint32_t kWearers = 128;

// visionOS has one pair of eyes and hands, so one connection at a time says where they are. Two that both keep sending
// (the headset's app at every frame, a script beside it) would take turns record by record: every record of the one's
// closed pinch would be a tap of its own among the other's open hands, and the look would jump between them.
//
// Who begins has the word: a connection's first state, or its first after kSilence without one. It keeps it until it
// ends, leaves or falls silent; nobody takes it from a closed pinch.
class OneSender {
 public:
  static constexpr uint64_t kSilence = 500'000'000;  // ns

  // Whether visionOS is to hear this state of `source`. `lasts`: a finger on the panel, which is down until it is said
  // to lift; other senders repeat a pinch for as long as it is closed.
  bool takes(int source, const NaturalInput& in, bool lasts, uint64_t now_ns);
  // The connection ended. Returns how many states of others were held back while it had the word.
  unsigned gone(int source);

 private:
  std::map<int, uint64_t> heard_;  // when each connection last said something, taken or not
  int source_ = -1;                // whose word it is; -1: nobody's
  bool pinching_ = false, lasts_ = false;
  std::map<int, unsigned> held_;   // by the one who had the word
};

// The gaze and the hands, said in axes that lie in the world like this.
void place(const vision_pose::Pose& axes, NaturalInput* in);

// What a sender says of a head that has not moved, a touch on the panel first of all, is said of the
// head where it is: HeadFrame carries it there. From a pinch to its end the frame stands still, so
// that the hand is in the world: a head that turns meanwhile drags nothing, as on the headset.
class HeadFrame {
 public:
  void carry(const vision_pose::Pose& head, NaturalInput* in);

 private:
  vision_pose::Pose frame_;
  bool held_ = false;
};

// A point of the panel (0..1, from the top left) as a unit direction from the head.
void panel_direction(double x, double y, double (&direction)[3]);

// Touches on the panel, as a look and a pinch of the right hand: a finger that comes down looks at
// that point and pinches; while it moves the look stays and the hand moves, by the same angle seen
// from the head; when it lifts the pinch opens. A hovering pointer only looks. One finger at a
// time: visionOS's second hand has no counterpart in a touch.
class PanelGaze {
 public:
  // With two eyes a finger is on one eye's half, looks from that eye, and stays on that half.
  explicit PanelGaze(const vision_eyes::Eyes& eyes = {}) : eyes_(eyes) {}

  enum Phase : uint32_t { kDown, kMove, kUp, kCancel, kHover, kHoverEnd };  // 'IDTC'

  // The events a change makes, in order, into out. Returns how many: 0, 1 or 2.
  int touch(int source, uint32_t finger, uint32_t phase, double x, double y, NaturalInput (&out)[2]);
  // An 'IXNI' came from this connection: its sender's hands and gaze are its own.
  void sent(int source, const NaturalInput& in);
  // The connection ended. True if it left something held: `out` then ends it.
  bool gone(int source, NaturalInput* out);

 private:
  NaturalInput now(bool pinching) const;

  vision_eyes::Eyes eyes_;
  int owner_ = -1;         // the connection whose look (and pinch) it is; -1: none
  bool pinching_ = false;  // by a touch
  uint32_t finger_ = 0;
  double gaze_x_ = 0.5, gaze_y_ = 0.5;    // where the look rests
  double down_x_ = 0, down_y_ = 0;        // where the finger came down
  double moved_x_ = 0, moved_y_ = 0;      // and how far it went since, in panels
};

// The headset's Digital Crown as it turns: a HID service of its own (tools/fwprep/vision_input.go),
// whose scroll events SurfBoard reads as whole units. Senders count notches of a wheel, which are
// coarser: a dial of visionOS (SurfBoardUI) stays where it is until 70 units have come together
// (its default DialInitialRotationThreshold), and then moves by 0.003 of its range for each
// (DialResistance). With 20 units a notch it answers to the fourth notch and has some 17 from end to
// end. A sender may turn by part of a notch; what is short of a unit waits here for the rest.
constexpr uint32_t kCrownUsagePage = 0xff0b, kCrownUsage = 0x01;
constexpr int kCrownUnitsPerNotch = 20;
class Crown {
 public:
  int turn(float notches);  // the whole units to send now; up: more immersion

 private:
  double rest_ = 0;
};

}  // namespace idroid::vision_input
