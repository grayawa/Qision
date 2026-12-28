// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: from where a frame of visionOS's was drawn. It goes with the frame from ikernel
// (vision_head.h) through the GPU's host (gpu_link.h) and the display link (display_link.h) to the
// OpenXR host, whose compositor needs it to correct for how the head has moved since. Plain C.
#pragma once
#include <stdint.h>

enum {  // FrameView::kind
  kFrameViewNone = 0,        // not said: not visionOS's, or an older sender
  kFrameViewHeadLocked = 1,  // it goes with the head; the pose means nothing
  kFrameViewRoom = 2,        // drawn for the head at this pose, in the axes of 'IXHP's sender
};
enum {  // FrameView::flags
  kFrameViewTwoEyes = 1,  // a picture for each eye, side by side, the left eye's on the left (--vision-eyes)
  kFrameViewLive = 2,     // the axes are a sender's that is there; without it, the last one's
};

struct FrameView {
  float position[3];     // the head, not an eye: metres
  float orientation[4];  // a unit quaternion, x y z w
  uint8_t kind;
  uint8_t flags;
  // Another number each time ikernel lays the sender's axes into visionOS's world anew: a new sender,
  // or one that moved its origin ('IXHP's flag 1). A frame with the number from before is still in
  // the axes from before.
  uint16_t room;
};
