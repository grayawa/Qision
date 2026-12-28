// SPDX-License-Identifier: GPL-3.0-or-later

// The marker test's rule (app/xr/jni/xr_marker.h): when a picture is due, and who is said to have waited for it.
#include <string.h>

#define XR_MARKER_PURE
#include "../jni/xr_marker.h"

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))

enum { kMs = 1000000 };
static const int64_t kFrame = 11111111;

// One picture: released at `at` by a call of `release_took`; XR frames every `frame` until the second batch is
// finished after `held`, each ending with an xrEndFrame of `end_took`.
static int picture(struct Xmarker* m, int64_t at, int64_t release_took, int64_t end_took, int64_t frame, int64_t held) {
  xmarker_waited(m, at - release_took);
  xmarker_released(m, at, release_took);
  int64_t now = at;
  while (now - at < held) {
    xmarker_ended(m, end_took);
    now += frame;
    xmarker_waited(m, now);
  }
  return xmarker_finished(m);
}

int main(void) {
  struct Xmarker m;
  char line[640];
  const int64_t t0 = 5000LL * kMs, held = kXmarkerHeldMs * (int64_t)kMs;

  // Not asked for, or for no time: nothing runs.
  xmarker_begin(&m, t0, 0);
  CHECK(!xmarker_runs(&m) && !xmarker_due(&m, t0) && !xmarker_over(&m, t0 + held));

  // A picture at once, the next kXmarkerEveryMs after the release, never one while another is unfinished.
  xmarker_begin(&m, t0, 2);
  CHECK(xmarker_runs(&m) && xmarker_due(&m, t0) && !xmarker_over(&m, t0));
  xmarker_released(&m, t0 + kMs, 20000);
  CHECK(!xmarker_due(&m, t0 + 600 * kMs));  // unfinished: not even when it is time
  CHECK(!xmarker_over(&m, t0 + 3000LL * kMs));  // and the test does not end over it
  CHECK(xmarker_finished(&m) == kXmarkerNobody && m.pictures == 1);
  CHECK(!xmarker_due(&m, t0 + 400 * kMs) && xmarker_due(&m, t0 + 501 * kMs));
  CHECK(!xmarker_due(&m, t0 + 2000LL * kMs) && xmarker_over(&m, t0 + 2000LL * kMs));  // none after the end

  // More than a minute is not given.
  xmarker_begin(&m, t0, 3600);
  CHECK(m.until == t0 + kXmarkerMostS * 1000LL * kMs);

  // Who waited. Nobody: the calls are short and the XR frames come at their pace.
  xmarker_begin(&m, t0, 20);
  CHECK(picture(&m, t0, 30000, 40000, kFrame, held) == kXmarkerNobody && m.frames >= 13 && m.gap < 12 * kMs);
  // The release itself took as long as the batch was held.
  CHECK(picture(&m, t0 + 500 * kMs, held, 40000, kFrame, held) == kXmarkerRelease);
  // xrEndFrame of the frame did.
  CHECK(picture(&m, t0 + 1000 * kMs, 30000, held, kFrame, held) == kXmarkerEnd);
  // Neither, but the next XR frame came only when the batch was done (xrWaitFrame, say).
  CHECK(picture(&m, t0 + 1500 * kMs, 30000, 40000, held, held) == kXmarkerFrames);
  // A frame that is one period late is not "held up": half the hold is the mark.
  CHECK(picture(&m, t0 + 2000 * kMs, 30000, 40000, 2 * kFrame, held) == kXmarkerNobody);
  CHECK(picture(&m, t0 + 2500 * kMs, held / 2, 40000, kFrame, held) == kXmarkerRelease);
  // What a picture measured does not stay for the next one.
  CHECK(picture(&m, t0 + 3000 * kMs, 30000, 40000, kFrame, held) == kXmarkerNobody && m.end_took == 40000);
  CHECK(m.pictures == 7 && m.verdicts[kXmarkerNobody] == 3 && m.verdicts[kXmarkerRelease] == 2 &&
        m.verdicts[kXmarkerEnd] == 1 && m.verdicts[kXmarkerFrames] == 1);

  // The lines: counts and times, and what cannot be known from here is said so only where it applies.
  CHECK(xmarker_picture_line(&m, kXmarkerNobody, t0 + 3160 * kMs, line, sizeof line) < (int)sizeof line);
  CHECK(strstr(line, "picture 7 was seen finished 160 ms after its release") && strstr(line, "the app's thread waited for nothing"));
  CHECK(xmarker_line(&m, line, sizeof line) < (int)sizeof line);
  CHECK(strstr(line, "7 pictures") && strstr(line, "xrReleaseSwapchainImage waited for 2, xrEndFrame for 1") &&
        strstr(line, "held up for 1") && strstr(line, "for 3 the app's thread waited for nothing: whether the compositor"));
  m.verdicts[kXmarkerNobody] = 0;
  xmarker_line(&m, line, sizeof line);
  CHECK(!strstr(line, "whether the compositor"));

  // Where the XR thread was: the longest time between two of its places while a picture is pending, by its name.
  xmarker_begin(&m, t0, 20);
  xmarker_at(&m, "a", t0);
  xmarker_at(&m, "b", t0 + 50 * kMs);  // no picture is pending: nothing is kept
  CHECK(m.stretch == 0 && !m.stretch_in);
  xmarker_released(&m, t0 + 51 * kMs, 20000);
  xmarker_at(&m, "c", t0 + 52 * kMs);
  xmarker_at(&m, "d", t0 + 183 * kMs);
  xmarker_at(&m, "e", t0 + 190 * kMs);
  CHECK(m.stretch == 131 * kMs && !strcmp(m.stretch_in, "d"));
  xmarker_picture_line(&m, xmarker_finished(&m), t0 + 205 * kMs, line, sizeof line);
  CHECK(strstr(line, "the app's thread waited for nothing; the XR thread's longest stretch meanwhile: 131.0 ms in d"));
  xmarker_at(&m, "f", t0 + 400 * kMs);  // between two pictures: not the next one's
  xmarker_released(&m, t0 + 600 * kMs, 20000);
  CHECK(m.stretch == 0 && !m.stretch_in);
  xmarker_at(&m, "g", t0 + 601 * kMs);
  CHECK(m.stretch == 201 * kMs && !strcmp(m.stretch_in, "g"));  // the stretch the release itself lay in
  xmarker_begin(&m, t0, 0);  // no test: no place is taken
  xmarker_at(&m, "h", t0);
  CHECK(m.at == 0);

  printf(failures ? "marker_test: %d failed\n" : "marker_test: ok\n", failures);
  return failures != 0;
}
