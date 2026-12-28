// SPDX-License-Identifier: GPL-3.0-or-later

// Which of the app's images the next picture may be drawn into, as gpu-host keeps it (Pision;
// kernel/display_link.h, "The app's own images").
//
// The app offers one image at a time, and says with it which frame it had last. Two things keep
// a picture from being shown in the wrong place of the row, or drawn into an image the app is
// writing:
//
// - An offer is good only while the last frame sent is the one the app had when it made it. A
//   frame sent after that (a copied one: no picture is drawn into an image that is not offered)
//   voids the offer here and, when it arrives, there. The app may then write into the image.
// - No image of the app's is drawn into while a picture presented the other way is still on its
//   way to the app. So the pictures reach the app in the order they were presented.
//
// Plain C with nothing of Vulkan's or Android's, for its test (tests/host/directoffertest.c).
// Not locked.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// A picture presented the other way that has not come out of the window's queue in this time
// never will: the display may have failed to take it. One that comes all the same voids the
// image being drawn into, as any frame does.
#define DIRECT_COPY_LOST_NS 2000000000LL

struct DirectOffer {
  int64_t hold_ns;  // stop taking new images until this time, even if the app disappears
  bool free;  // an image is offered, and not taken
  uint32_t set, index;
  enum { kDirectNotDrawn, kDirectDrawn, kDirectDrawnInVain } drawn;  // the image the window has taken
  uint32_t drawn_set, drawn_index;
  uint32_t last;      // the frame sent last to this app (0: none)
  uint32_t on_way;    // pictures presented the other way and not yet sent or dropped
  int64_t on_way_ns;  // when the last of them was presented
};

// The app connected, or is gone: its images are offered no more, and it knows of no frame.
static inline void direct_offer_relinked(struct DirectOffer* o) {
  o->free = false;
  o->last = 0;
  if (o->drawn) o->drawn = kDirectDrawnInVain;
}

// The app offers image `index` of its set, having had frame `seen` last. Whether it holds.
static inline bool direct_offer_made(struct DirectOffer* o, uint32_t set, uint32_t index, uint32_t seen) {
  if (seen != o->last || o->drawn == kDirectDrawn) return false;
  o->free = true;
  o->set = set, o->index = index;
  return true;
}

// The image the window is to draw into next, of the set it has (-1: none, one of its own).
static inline int direct_offer_take(struct DirectOffer* o, uint32_t set, int64_t now_ns) {
  if (o->on_way && now_ns - o->on_way_ns > DIRECT_COPY_LOST_NS) o->on_way = 0;
  if (!o->free || o->drawn || !set || o->set != set || o->on_way || now_ns < o->hold_ns) return -1;
  o->free = false;
  o->drawn = kDirectDrawn;
  o->drawn_set = o->set, o->drawn_index = o->index;
  return (int)o->index;
}

// A frame went to the app: the one drawn into its image, or another one, which voids the offer.
static inline void direct_offer_sent(struct DirectOffer* o, uint32_t sequence, bool direct) {
  o->last = sequence;
  o->free = false;
  if (direct) o->drawn = kDirectNotDrawn;
  else if (o->drawn) o->drawn = kDirectDrawnInVain;
}

// What was drawn into the app's image does not go to it (nothing shows, or the window's images were made again):
// the image is still the app's offer, where that holds. The GPU's work in it is for the next drawing to wait for.
static inline void direct_offer_not_sent(struct DirectOffer* o) {
  if (o->drawn == kDirectDrawn) {
    o->free = true;
    o->set = o->drawn_set, o->index = o->drawn_index;
  }
  o->drawn = kDirectNotDrawn;
}

// A picture was presented the other way, and one of those was sent or dropped.
static inline void direct_offer_presented(struct DirectOffer* o, int64_t now_ns) {
  ++o->on_way;
  o->on_way_ns = now_ns;
}
static inline void direct_offer_arrived(struct DirectOffer* o) {
  if (o->on_way) --o->on_way;
}
