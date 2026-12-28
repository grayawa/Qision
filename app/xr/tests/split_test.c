// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the account of where an XR frame's time goes (app/xr/jni/xr_split.h):
//   cc -O1 -Wall -o /tmp/split_test app/xr/tests/split_test.c && /tmp/split_test
#include <stdio.h>
#include <string.h>

#include "../jni/xr_split.h"

static int failures;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                \
    }                                                            \
  } while (0)

#define US 1000LL
#define MS 1000000LL
#define PERIOD 11111111LL

static struct Xsplit s;
static int64_t now = 5 * MS;
static char line[640];

// One XR frame: `slot` waiting for a copy, `image` for the image, `track` tracking, `end` in xrEndFrame, and `rest`.
static void frame(int64_t slot, int64_t image, int64_t track, int64_t end, int64_t rest) {
  now += PERIOD;
  xsplit_begin(&s, now);
  xsplit_add(&s, kXsplitBegin, 100 * US);
  xsplit_add(&s, kXsplitTrack, track);
  const int64_t waited = xsplit_waited(&s);
  xsplit_add(&s, kXsplitSlot, slot);
  xsplit_add(&s, kXsplitImage, image);
  // As the host does it: what taking the picture took, less what it waited meanwhile.
  xsplit_add(&s, kXsplitTake, slot + image + 200 * US - (xsplit_waited(&s) - waited));
  xsplit_add(&s, kXsplitEnd, end);
  xsplit_end(&s, now + 100 * US + track + slot + image + 200 * US + end + rest, PERIOD);
}

static void test_no_frame(void) {
  memset(&s, 0, sizeof s);
  strcpy(line, "x");
  CHECK(xsplit_line(&s, line, sizeof line) == 0);
  // Outside a frame nothing is counted, and an end without a beginning is none.
  xsplit_add(&s, kXsplitSlot, 3 * MS);
  xsplit_end(&s, now, PERIOD);
  CHECK(s.frames == 0 && s.sum[kXsplitSlot] == 0 && xsplit_line(&s, line, sizeof line) == 0);
}

static void test_parts(void) {
  memset(&s, 0, sizeof s);
  // 90 frames of 2.0 ms, and 10 that wait 9 ms for a copy and 3 ms for the image: 14.0 ms, over the period.
  for (int i = 0; i < 100; ++i) {
    if (i % 10 == 9) frame(9 * MS, 3 * MS, 1 * MS, 500 * US, 200 * US);
    else frame(0, 0, 1 * MS, 500 * US, 200 * US);
  }
  CHECK(s.frames == 100 && s.slow == 10);
  CHECK(s.sum[kXsplitSlot] == 90 * MS && s.slow_sum[kXsplitSlot] == 90 * MS && s.most[kXsplitSlot] == 9 * MS);
  CHECK(s.sum[kXsplitImage] == 30 * MS && s.most[kXsplitImage] == 3 * MS);
  // The waits are not counted twice: taking the picture is 0.2 ms in every frame.
  CHECK(s.sum[kXsplitTake] == 100 * 200 * US && s.slow_sum[kXsplitTake] == 10 * 200 * US);
  CHECK(s.sum[kXsplitTrack] == 100 * MS && s.slow_sum[kXsplitTrack] == 10 * MS);
  CHECK(s.all == 90 * 2 * MS + 10 * 14 * MS && s.slow_all == 10 * 14 * MS);
  const int n = xsplit_line(&s, line, sizeof line);
  CHECK(n > 0 && n == (int)strlen(line));
  CHECK(strstr(line, "p50 2.00 ms, p95 14.00 ms, max 14.00 ms, 10 of 100 over a period"));
  CHECK(strstr(line, "xrBeginFrame 0.10 ms (0.10 ms),"));
  CHECK(strstr(line, "waiting for a copy to finish 0.90 ms (9.00 ms),"));
  CHECK(strstr(line, "for the panel's image 0.30 ms (3.00 ms),"));
  CHECK(strstr(line, "taking the picture 0.20 ms (0.20 ms),"));
  CHECK(strstr(line, "tracking 1.00 ms (1.00 ms),"));
  CHECK(strstr(line, "xrEndFrame 0.50 ms (0.50 ms),"));
  CHECK(strstr(line, "the rest 0.20 ms (0.20 ms);"));
  CHECK(strstr(line, "the longest wait for a copy 9.00 ms, for the image 3.00 ms, tracking 1.00 ms, xrEndFrame 0.50 ms"));
  // The line forgets what it told.
  CHECK(s.frames == 0 && s.slow == 0 && s.all == 0 && s.most[kXsplitSlot] == 0);
  CHECK(xsplit_line(&s, line, sizeof line) == 0);
}

static void test_open_frame_stays(void) {
  memset(&s, 0, sizeof s);
  frame(0, 0, 1 * MS, 500 * US, 0);
  // The line is written inside a frame, after its xrEndFrame as a rule; one that is still open goes on.
  now += PERIOD;
  xsplit_begin(&s, now);
  xsplit_add(&s, kXsplitTrack, 2 * MS);
  CHECK(xsplit_line(&s, line, sizeof line) > 0);
  CHECK(s.began == now && s.part[kXsplitTrack] == 2 * MS && s.frames == 0);
  xsplit_end(&s, now + 3 * MS, PERIOD);
  CHECK(s.frames == 1 && s.sum[kXsplitTrack] == 2 * MS && s.all == 3 * MS);
  // A frame that never ends (the session went) is not counted: the next beginning takes its place.
  xsplit_begin(&s, now + PERIOD);
  xsplit_add(&s, kXsplitSlot, 50 * MS);
  xsplit_begin(&s, now + 2 * PERIOD);
  xsplit_end(&s, now + 2 * PERIOD + 1 * MS, PERIOD);
  CHECK(s.frames == 2 && s.sum[kXsplitSlot] == 0 && s.slow == 0);
}

static void test_many_and_short(void) {
  memset(&s, 0, sizeof s);
  // More frames than are kept for the percentiles: the sums are of all, the percentiles of the newest.
  for (int i = 0; i < 3 * kXsplitFrames; ++i) frame(0, 0, i < 2 * kXsplitFrames ? 20 * MS : 1 * MS, 0, 0);
  CHECK(s.frames == 3 * kXsplitFrames && s.slow == 2 * kXsplitFrames);
  CHECK(xsplit_line(&s, line, sizeof line) > 0);
  CHECK(strstr(line, "p50 1.30 ms, p95 1.30 ms, max 1.30 ms"));
  // No period known (the first frames): nothing counts as over it. A clock that went back gives no negative time.
  xsplit_begin(&s, now);
  xsplit_add(&s, kXsplitEnd, -5 * MS);
  xsplit_end(&s, now - 1 * MS, 0);
  CHECK(s.frames == 1 && s.slow == 0 && s.all == 0 && s.sum[kXsplitEnd] == 0);
  // A buffer that is too small is filled and ended, not overrun.
  char small[40];
  memset(small, 'x', sizeof small);
  const int n = xsplit_line(&s, small, sizeof small - 8);
  CHECK(n == (int)sizeof small - 9 && small[n] == 0 && small[sizeof small - 8] == 'x');
}

int main(void) {
  test_no_frame();
  test_parts();
  test_open_frame_stays();
  test_many_and_short();
  if (failures) return fprintf(stderr, "split_test: %d failed\n", failures), 1;
  puts("split_test: ok");
  return 0;
}
