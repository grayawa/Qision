// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the OpenXR host's waits (app/xr/jni/xr_sync.h) on a computer:
//   cc -O1 -Wall -o /tmp/sync_test app/xr/tests/sync_test.c -lpthread && /tmp/sync_test
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#include "../jni/xr_sync.h"

static int failures;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                \
    }                                                            \
  } while (0)

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// ---- the acquire fence (a pipe stands in: readable once "signalled") ----

struct Late {
  int fd, after_ms;
};

static void* signal_later(void* arg) {
  struct Late* l = arg;
  usleep(l->after_ms * 1000);
  char c = 1;
  (void)!write(l->fd, &c, 1);
  return NULL;
}

static void test_fence(void) {
  int p[2];
  CHECK(pipe(p) == 0);
  // Not signalled: not in time, after about the timeout, never early.
  int64_t t0 = now_ms();
  CHECK(xsync_fence_wait(p[0], 60) == 0);
  CHECK(now_ms() - t0 >= 55);
  // Signalled while waiting: the wait returns then, not at the timeout.
  struct Late l = {p[1], 20};
  pthread_t t;
  pthread_create(&t, NULL, signal_later, &l);
  t0 = now_ms();
  CHECK(xsync_fence_wait(p[0], 1000) == 1);
  CHECK(now_ms() - t0 < 500);
  pthread_join(t, NULL);
  // Signalled already: at once, even with no time left.
  CHECK(xsync_fence_wait(p[0], 0) == 1);
  close(p[0]);
  close(p[1]);
  // A closed descriptor is no fence.
  CHECK(xsync_fence_wait(p[0], 10) == -1);
}

// ---- the swapchain image: a fake swapchain of three images, checked against OpenXR's rules ----

struct Fake {
  int images, next;       // round robin
  int acquired[8];        // acquired, in order, not yet released
  int count;              // of acquired
  int waited;             // the oldest acquired image has been waited for
  int busy_waits;         // waits to come that time out (the compositor still reads)
  int fail_wait;
  int acquires, waits, errors;
};

static int fake_acquire(void* context, uint32_t* index) {
  struct Fake* f = context;
  if (f->count == f->images) return -1;
  f->acquired[f->count++] = f->next;
  *index = (uint32_t)f->next;
  f->next = (f->next + 1) % f->images;
  ++f->acquires;
  return 0;
}

static int fake_wait(void* context) {
  struct Fake* f = context;
  ++f->waits;
  if (f->count == 0 || f->waited) ++f->errors;  // XR_ERROR_CALL_ORDER_INVALID
  if (f->fail_wait) return -1;
  if (f->busy_waits > 0) {
    --f->busy_waits;
    return 0;  // XR_TIMEOUT_EXPIRED
  }
  f->waited = 1;
  return 1;
}

// xrReleaseSwapchainImage: releases the oldest waited image. Returns its index.
static int fake_release(struct Fake* f) {
  if (f->count == 0 || !f->waited) {
    ++f->errors;
    return -1;
  }
  const int index = f->acquired[0];
  for (int i = 1; i < f->count; ++i) f->acquired[i - 1] = f->acquired[i];
  --f->count;
  f->waited = 0;
  return index;
}

static void test_image(void) {
  struct Fake f = {.images = 3};
  struct XsyncImage s = {0};
  uint32_t index;

  // Ready at once: acquire, wait, write, release the same image.
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == 1);
  CHECK(index == 0);
  CHECK(fake_release(&f) == 0);
  xsync_released(&s);

  // The compositor still reads image 1: the wait times out twice. The image stays held, and
  // no second image is acquired while it is.
  f.busy_waits = 2;
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == 0);
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == 0);
  CHECK(f.acquires == 2 && f.count == 1);
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == 1);
  CHECK(index == 1);
  // The image written is the one released.
  CHECK(fake_release(&f) == (int)index);
  xsync_released(&s);

  // Ready, but the frame is dropped (its fence was not done): the next frame gets the same
  // image without a second wait.
  const int waits = f.waits;
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == 1 && index == 2);
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == 1 && index == 2);
  CHECK(f.waits == waits + 1);
  CHECK(fake_release(&f) == 2);
  xsync_released(&s);

  // A failed wait: nothing held afterwards.
  f.fail_wait = 1;
  CHECK(xsync_next_image(&s, fake_acquire, fake_wait, &f, &index) == -1);
  CHECK(!s.held);
  CHECK(f.errors == 0);
}

// What the old code did, for contrast: after a timed-out wait it acquired again, so the copy
// went into the new image while the release gave back the old one.
static void test_old_order_was_wrong(void) {
  struct Fake f = {.images = 3, .busy_waits = 1};
  uint32_t first, second;
  fake_acquire(&f, &first);
  CHECK(fake_wait(&f) == 0);  // timed out: the old code dropped the frame here, still holding it
  fake_acquire(&f, &second);
  CHECK(fake_wait(&f) == 1);  // waits for the oldest: `first`
  CHECK(fake_release(&f) == (int)first && first != second);  // wrote `second`, released `first`
}

int main(void) {
  test_fence();
  test_image();
  test_old_order_was_wrong();
  if (failures) {
    fprintf(stderr, "sync_test: %d failures\n", failures);
    return 1;
  }
  printf("sync_test: all checks pass\n");
  return 0;
}
