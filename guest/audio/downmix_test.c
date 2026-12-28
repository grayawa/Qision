// SPDX-License-Identifier: GPL-3.0-or-later

// Host-side test of the four-to-two downmix (downmix.h) with known tones, run by
// scripts/build-audio.sh before it builds the driver:
//   cc -O1 -Wall -o build/guest-audio/downmix_test guest/audio/downmix_test.c -lm && build/guest-audio/downmix_test
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "downmix.h"

#define FRAMES 4410  // 0.1 s at 44.1 kHz: 66 whole periods of 660 Hz

static int failures;

static void expect(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static int peak(const int16_t* stereo, int channel) {
  int p = 0;
  for (int i = 0; i < FRAMES; ++i) {
    int v = abs(stereo[i * 2 + channel]);
    if (v > p) p = v;
  }
  return p;
}

// A 660 Hz tone of amplitude `a` (of full scale) at `frame`.
static int16_t tone(double a, int frame) {
  return (int16_t)lrint(a * 32767.0 * sin(2 * M_PI * 660.0 * frame / 44100.0));
}

int main(void) {
  static int16_t in[FRAMES * 4], out[FRAMES * 2];

  // The visionOS graph's layout: each side on its two adjacent outputs. A full-scale tone on
  // the left pair and a half-scale one on the right come out at their own levels, on their
  // own sides.
  for (int i = 0; i < FRAMES; ++i) {
    in[i * 4 + 0] = in[i * 4 + 1] = tone(1.0, i);
    in[i * 4 + 2] = in[i * 4 + 3] = tone(0.5, i);
  }
  downmix4_to_stereo(DOWNMIX4_SIDES_ADJACENT, in, out, FRAMES);
  expect(peak(out, 0) >= 32766, "sides adjacent: full scale on the left stays full scale");
  expect(abs(peak(out, 1) - 16384) <= 1, "sides adjacent: half scale on the right stays half scale");

  // The same frames read the old (iPad) way mix both sides into each channel: the fault
  // visionOS had, a left/right image lost.
  downmix4_to_stereo(DOWNMIX4_PAIRS_INTERLEAVED, in, out, FRAMES);
  expect(abs(peak(out, 0) - peak(out, 1)) <= 1, "pairs interleaved on visionOS frames: both sides read the same");

  // A crossover's two drivers of one side (here: the left tone split into two halves) are put
  // back together at half their sum, the right side silent.
  for (int i = 0; i < FRAMES; ++i) {
    int16_t t = tone(0.5, i);
    in[i * 4 + 0] = t / 2;
    in[i * 4 + 1] = t - t / 2;
    in[i * 4 + 2] = in[i * 4 + 3] = 0;
  }
  downmix4_to_stereo(DOWNMIX4_SIDES_ADJACENT, in, out, FRAMES);
  expect(abs(peak(out, 0) - 8192) <= 1, "sides adjacent: a split side reads back at -6 dB");
  expect(peak(out, 1) == 0, "sides adjacent: nothing leaks to the other side");

  // The extremes never wrap.
  for (int i = 0; i < 4; ++i) in[i] = -32768;
  downmix4_to_stereo(DOWNMIX4_SIDES_ADJACENT, in, out, 1);
  expect(out[0] == -32768 && out[1] == -32768, "sides adjacent: negative full scale holds");
  for (int i = 0; i < 4; ++i) in[i] = 32767;
  downmix4_to_stereo(DOWNMIX4_PAIRS_INTERLEAVED, in, out, 1);
  expect(out[0] == 32767 && out[1] == 32767, "pairs interleaved: a sum past full scale saturates");

  // iPad: stereo on 0/1 and silence on 2/3 keeps its level.
  for (int i = 0; i < FRAMES; ++i) {
    in[i * 4 + 0] = tone(1.0, i);
    in[i * 4 + 1] = tone(0.25, i);
    in[i * 4 + 2] = in[i * 4 + 3] = 0;
  }
  downmix4_to_stereo(DOWNMIX4_PAIRS_INTERLEAVED, in, out, FRAMES);
  expect(peak(out, 0) >= 32766 && abs(peak(out, 1) - 8192) <= 1, "pairs interleaved: iPad stereo on 0/1 keeps its level");

  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
