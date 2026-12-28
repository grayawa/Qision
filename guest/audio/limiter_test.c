// SPDX-License-Identifier: GPL-3.0-or-later

// Host-side test of the limiter (limiter.h), run by scripts/build-audio.sh before it builds the
// driver:
//   cc -O1 -Wall -o build/guest-audio/limiter_test guest/audio/limiter_test.c -lm && build/guest-audio/limiter_test
#include "limiter.h"

#include <stdio.h>
#include <stdlib.h>

#include "downmix.h"

#define RATE 44100
#define FRAMES (RATE * 2)
#define LATE (kLimiterFrames - 1)

static float in[FRAMES * 2], out[FRAMES * 2];
static struct limiter lim;
static int failures;

static void expect(int ok, const char* what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static float tone(double a, double hz, int frame) { return (float)(a * sin(2 * M_PI * hz * frame / RATE)); }

// Runs `in` through a fresh limiter in cycles of `cycle` frames.
static void run(uint32_t cycle) {
  memcpy(out, in, sizeof in);
  limiter_reset(&lim, RATE);
  for (uint32_t i = 0; i < FRAMES; i += cycle) limiter_run(&lim, out + i * 2, FRAMES - i < cycle ? FRAMES - i : cycle);
}

static float peak(const float* s, int from, int to) {
  float p = 0;
  for (int i = from * 2; i < to * 2; ++i)
    if (fabsf(s[i]) > p) p = fabsf(s[i]);
  return p;
}

// What of the left side's second second (whole periods) is not the tone itself, in percent.
static double distortion(const float* s, double hz) {
  double re = 0, im = 0, all = 0;
  for (int i = RATE; i < FRAMES; ++i) {
    re += s[i * 2] * cos(2 * M_PI * hz * i / RATE);
    im += s[i * 2] * sin(2 * M_PI * hz * i / RATE);
    all += (double)s[i * 2] * s[i * 2];
  }
  double rest = all - 2 * (re * re + im * im) / RATE;
  return 100 * sqrt((rest > 0 ? rest : 0) / all);
}

int main(void) {
  // Under the knee: the same samples, only late.
  for (int i = 0; i < FRAMES; ++i) in[i * 2] = tone(0.71, 660, i), in[i * 2 + 1] = tone(0.5, 1000, i);
  run(480);
  expect(memcmp(out + LATE * 2, in, sizeof(float) * 2 * (FRAMES - LATE)) == 0, "under the knee nothing changes");
  expect(peak(out, 0, LATE) == 0, "the delay starts silent");

  // Loud from one frame to the next, in noise: never over the ceiling, whatever the cycle.
  srand(1);
  for (int i = 0; i < FRAMES * 2; ++i) {
    float a = i / 2 % 9000 < 3000 ? 3.0f : 0.3f;
    in[i] = a * (float)(2.0 * rand() / RAND_MAX - 1.0);
  }
  run(480);
  static float first[FRAMES * 2];
  memcpy(first, out, sizeof out);
  expect(peak(out, 0, FRAMES) <= kLimiterCeiling + 1e-6f, "noise 9.5 dB over full scale stays under the ceiling");
  run(441);
  expect(memcmp(first, out, sizeof out) == 0, "the length of a cycle makes no difference");

  // A steady tone 6 dB over full scale stays near the ceiling, with less than half the distortion
  // it has cut off flat.
  static const double tones[] = {60, 660, 5000};
  for (int t = 0; t < 3; ++t) {
    for (int i = 0; i < FRAMES; ++i) in[i * 2] = in[i * 2 + 1] = tone(2.0, tones[t], i);
    run(480);
    double off = distortion(out, tones[t]);
    int near = peak(out, RATE, FRAMES) > 0.93f;
    for (int i = 0; i < FRAMES * 2; ++i) in[i] = fmaxf(-1, fminf(1, in[i]));
    double flat = distortion(in, tones[t]);
    printf("     %.0f Hz, 6 dB over full scale: %.1f %% distortion, cut off flat %.1f %%\n", tones[t], off, flat);
    expect(near && off < flat / 2, "a loud tone stays near the ceiling and much cleaner than cut off flat");
  }

  // The bend rises all the way and has no step where it begins or ends.
  int smooth = 1;
  for (float x = 0; x < 1.4f; x += 0.001f) {
    float step = limiter_bend(x + 0.001f) - limiter_bend(x);
    smooth &= step >= 0 && step < 0.00101f && limiter_bend(-x) == -limiter_bend(x);
  }
  expect(smooth && fabsf(limiter_bend(kLimiterOver) - kLimiterCeiling) < 1e-6f, "the bend is smooth and ends at the ceiling");

  // One side loud: the other gets the same gain, that of the loud one's peaks.
  for (int i = 0; i < FRAMES; ++i) in[i * 2] = tone(4 * kLimiterOver, 660, i), in[i * 2 + 1] = in[i * 2] / 8;
  run(480);
  int same = 1;
  for (int i = RATE; i < FRAMES; ++i) same &= fabsf(out[i * 2 + 1] - in[(i - LATE) * 2 + 1] / 4) < 2e-3f;
  expect(same, "the image does not move");

  // After a peak the level comes back, and then the samples are the same ones again.
  for (int i = 0; i < FRAMES; ++i) in[i * 2] = in[i * 2 + 1] = tone(i == 1000 ? 0 : 0.5, 660, i);
  in[1000 * 2] = 4.0f;
  run(480);
  expect(peak(out, 0, FRAMES) <= kLimiterCeiling + 1e-6f, "one sample far over is held");
  int back = FRAMES;
  while (back > LATE && !memcmp(out + (back - 1) * 2, in + (back - 1 - LATE) * 2, sizeof(float) * 2)) --back;
  printf("     unchanged again %.0f ms after a peak 12 dB over\n", 1000.0 * (back - 1000) / RATE);
  expect(back - 1000 < RATE, "a second after it nothing is changed");

  // What is no number is silence, and does not stay.
  for (int i = 0; i < FRAMES; ++i) in[i * 2] = in[i * 2 + 1] = 0.25f;
  in[2000] = NAN, in[2003] = INFINITY, in[2006] = -INFINITY;
  run(480);
  int finite = 1;
  for (int i = 0; i < FRAMES * 2; ++i) finite &= isfinite(out[i]) != 0;
  expect(finite && out[FRAMES * 2 - 1] == 0.25f, "a NaN or an infinity becomes silence");

  // The Float32 fold keeps each side at its level, past full scale too.
  const float four[4] = {1.5f, 1.5f, -0.5f, -0.5f};
  float two[2];
  downmix4_sides_f32(four, two, 1);
  expect(two[0] == 1.5f && two[1] == -0.5f, "the fold keeps each side's level");

  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
