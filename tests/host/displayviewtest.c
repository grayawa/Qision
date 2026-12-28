// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pision: the display link hands a sink from where a frame was drawn, right before that frame and no
// other, and asks the host for it only where the sink wants it.
// Test with an Android NDK compiler for arm64, then run the resulting binary:
// aarch64-linux-android29-clang -O2 -static -ffunction-sections -fdata-sections
//   -Wl,--gc-sections,--unresolved-symbols=ignore-all tests/host/displayviewtest.c -o displayviewtest
// No layer is made, so the calls for one stay unresolved; the test needs no display or firmware.
#include "../../app/jni/display.c"
#include <assert.h>
#include <stdio.h>

static struct FrameView last;
static int views, frames, view_of[8];  // view_of[sequence]: the views handed on up to that frame

static void on_view(void* context, const struct FrameView* view) {
  assert(context == &last);
  last = *view;
  ++views;
}
static void on_frame(void* context, AHardwareBuffer* buffer, uint32_t width, uint32_t height, int fence,
                     uint32_t generation, uint32_t sequence, uint32_t flags) {
  (void)buffer, (void)width, (void)height, (void)generation, (void)flags;
  assert(context == &last && fence < 0 && sequence < 8);
  view_of[sequence] = views;
  ++frames;
}

static void* listen_on(void* fd) {
  serve((int)(intptr_t)fd);
  return NULL;
}

static void put(int fd, struct DisplayPacket p) { assert(send(fd, &p, sizeof p, 0) == sizeof p); }

static void put_view(int fd, const struct FrameView* v) {
  struct DisplayPacket place = {kDisplayViewPlace, 0, 0, 0, v->kind | v->flags << 8 | (uint32_t)v->room << 16}, turn = {kDisplayViewTurn, 0, 0, 0, 0};
  memcpy(&place.a, v->position, sizeof v->position);
  memcpy(&turn.a, v->orientation, sizeof v->orientation);
  put(fd, place);
  put(fd, turn);
}

static uint32_t showing_flags(int fd) {
  struct DisplayPacket p;
  do assert(recv(fd, &p, sizeof p, 0) == sizeof p);
  while (p.magic != kDisplayShowing);
  return p.d;
}

int main(void) {
  for (int wants = 0; wants < 2; ++wants) {
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
    g_sink = (struct IdroidDisplaySink){on_frame, &last, wants ? on_view : NULL};
    views = frames = 0;
    pthread_t listener;
    assert(pthread_create(&listener, NULL, listen_on, (void*)(intptr_t)pair[0]) == 0);
    assert(((showing_flags(pair[1]) & kDisplayTakesViews) != 0) == wants);
    pthread_mutex_lock(&g_lock);
    g_buffers[0] = (struct Buffer){5, (AHardwareBuffer*)&last, 64, 32};
    pthread_mutex_unlock(&g_lock);
    const struct FrameView room = {{0.5f, 1.6f, -2}, {0, 0.6f, 0, 0.8f}, kFrameViewRoom, kFrameViewTwoEyes | kFrameViewLive, 0xfedc};
    const struct FrameView locked = {{0, 0, 0}, {0, 0, 0, 1}, kFrameViewHeadLocked, 0, 1};
    put(pair[1], (struct DisplayPacket){kDisplayFrame, 5, 0, 1, 0});  // says nothing
    put_view(pair[1], &locked);
    put(pair[1], (struct DisplayPacket){kDisplayFrame, 5, 0, 2, 0});
    put_view(pair[1], &room);
    put(pair[1], (struct DisplayPacket){kDisplayFrame, 5, 0, 3, 0});
    put(pair[1], (struct DisplayPacket){kDisplayFrame, 5, 0, 4, 0});  // nothing again
    shutdown(pair[1], SHUT_WR);
    // The end of the link lets go of the buffers: this one is none.
    while (1) {
      pthread_mutex_lock(&g_lock);
      const int all = frames == 4;
      if (all) g_buffers[0].buffer = NULL;
      pthread_mutex_unlock(&g_lock);
      if (all) break;
      usleep(1000);
    }
    pthread_join(listener, NULL);
    close(pair[1]);
    if (wants) {
      assert(view_of[1] == 0 && view_of[2] == 1 && view_of[3] == 2 && view_of[4] == 2);
      assert(memcmp(&last, &room, sizeof last) == 0);
    } else {
      assert(views == 0);
    }
  }
  printf("a frame's view: right before the frame, to a sink that wants it\n");
}
