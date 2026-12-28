// SPDX-License-Identifier: GPL-3.0-or-later

// Another consumer of the display link's frames (app/jni/display.c), in place of the panel's
// SurfaceFlinger layer: the OpenXR host (app/xr/jni/xr_host.c) copies each frame into a
// compositor layer of its own. While a sink is set, every frame the host sends goes to it,
// whether or not the panel's view has a surface, and the host is told the frames are shown.
//
// The sink gets the frame's buffer (the link's reference: AHardwareBuffer_acquire one of its
// own to keep it past the call), the acquire fence (-1: none; the sink owns it) and the
// frame's generation, sequence and flags. It must give each frame back exactly once, with
// idroid_display_release, when it no longer reads the buffer: with a fence that signals when it
// is done (-1: done already). The call is made on the link's thread with the link's lock held,
// so it must not block, and may call idroid_display_release from inside it.
//
// The OpenXR library is loaded beside libidroidpanel.so and finds these two functions with
// dlsym, so that the panel's library never links the OpenXR loader.
#pragma once
#include <android/hardware_buffer.h>
#include <stdbool.h>
#include <stdint.h>

#include "../../kernel/frame_view.h"

struct IdroidDisplaySink {
  void (*frame)(void* context, AHardwareBuffer* buffer, uint32_t width, uint32_t height, int fence,
                uint32_t generation, uint32_t sequence, uint32_t flags);
  void* context;
  // Pision: from where visionOS drew the frame, called right before `frame` for a frame that says;
  // null: the sink does not want to know. The same thread and the same lock.
  void (*view)(void* context, const struct FrameView* view);
  // Pision: a picture that the host drew into an image of the sink's own (IdroidDisplayImages), its index
  // in the set and the fence of its drawing (-1: none; the sink owns it). `view` goes before it as before
  // a frame. Nothing is given back for it. Null: the sink has no such images. The same thread and lock.
  void (*image)(void* context, uint32_t set, uint32_t index, int fence, uint32_t generation, uint32_t sequence);
  // Last frame returned. Forget any cached import on the rendering thread.
  void (*retire)(void* context, AHardwareBuffer* buffer);
  // Pision: the host is gone (it ended, or was ended), and no frame comes until there is another. Null: the sink does
  // not want to know. The same lock.
  void (*gone)(void* context);
  // Pision: for so many milliseconds of the last second the GPU's driver was making pipelines, for which a picture may
  // have to wait. Null: the sink does not want to know. The link's thread, the same lock.
  void (*making)(void* context, uint32_t ms);
};

// Sets the sink (null: none; frames go to the panel's layer again). Starts the link's listener
// where the panel has not yet started it. A frame given to the sink before it was replaced
// still has to be given back by it.
typedef void (*IdroidDisplaySetSink)(const struct IdroidDisplaySink* sink);
#define IDROID_DISPLAY_SET_SINK "idroid_display_set_sink"

// Gives a frame back to the host (fence: owned by the call).
typedef void (*IdroidDisplayRelease)(uint32_t generation, uint32_t sequence, int fence, uint32_t flags);
#define IDROID_DISPLAY_RELEASE "idroid_display_release"

// Pision: the sink's own images, for a host that says it takes them (kDisplayTakesImages among a
// frame's flags; kernel/display_link.h, "The app's own images"). `files` are the memory of each
// and stay the caller's; `uuids`: those of the sink's Vulkan device and driver, 16 bytes each. False
// where the host of that generation is not there any more or does not take it.
typedef bool (*IdroidDisplayImages)(uint32_t generation, uint32_t set, uint32_t count, uint32_t width, uint32_t height,
                                    const int* files, const uint8_t uuids[32]);
#define IDROID_DISPLAY_IMAGES "idroid_display_images"

// Offers the host an image of that set; `seen`: the frame that came last.
typedef bool (*IdroidDisplayOffer)(uint32_t generation, uint32_t set, uint32_t index, uint32_t seen);
#define IDROID_DISPLAY_OFFER "idroid_display_offer"

// Pision: paces the host's pictures: the least time from one to the next (0: the full pace), and for how long the
// word holds unless it is said again (kernel/display_link.h, 'IXSW'). Any thread. False where no host is there.
typedef bool (*IdroidDisplaySlow)(uint32_t period_ms, uint32_t for_ms);
#define IDROID_DISPLAY_SLOW "idroid_display_slow"
