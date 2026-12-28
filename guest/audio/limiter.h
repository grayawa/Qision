// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: a look-ahead peak limiter for visionOS's stereo mix. The system's own loudness step and
// its spatial rendering lift sound over full scale; as PCM16 that was cut off flat before the
// driver saw it (docs/vision/sound.md). The driver takes Float32 instead, and this
// turns the few milliseconds around such a peak down, to 2 dB over the ceiling, and bends those
// last 2 dB under it. The bend is what keeps loud passages about as loud as they were: turned down
// all the way they would lose 3 dB. Sound under the knee passes unchanged, but for the delay.
// Shared by the driver (idroid_audio.c) and its host-side test (limiter_test.c).
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The look-ahead, which is also the delay and the time the gain takes to come down: 2.9 ms at 44.1 kHz.
enum { kLimiterFrames = 128 };
// -0.3 dBFS: a little room for what a later change of the sample rate adds between samples.
#define kLimiterCeiling 0.966f
// Where the gain holds the peaks: 2 dB over the ceiling. From the knee on, as far under the ceiling
// as this is over it (-2.9 dBFS), the output bends and reaches the ceiling level, with no corner.
#define kLimiterOver (kLimiterCeiling * 1.259f)
#define kLimiterKnee (2 * kLimiterCeiling - kLimiterOver)
// The gain comes back with this time constant.
#define kLimiterReleaseSeconds 0.02f

struct limiter {
  float delay[kLimiterFrames][2];
  float need[kLimiterFrames];  // the gain each frame in the delay asks for
  float held[kLimiterFrames];  // the gain after hold and release; its mean is what is applied
  uint32_t at;                 // the oldest frame, the next to go out
  uint32_t calm;               // frames in a row whose held gain is 1, up to kLimiterFrames
  float gain;                  // the last of `held`
  float release;
};

static inline void limiter_reset(struct limiter* l, double rate) {
  memset(l, 0, sizeof *l);
  for (int i = 0; i < kLimiterFrames; ++i) l->need[i] = l->held[i] = 1.0f;
  l->calm = kLimiterFrames;
  l->gain = 1.0f;
  l->release = 1.0f - expf(-1.0f / (kLimiterReleaseSeconds * (float)rate));
}

static inline float limiter_bend(float x) {
  float a = fabsf(x);
  if (a <= kLimiterKnee) return x;
  if (a > kLimiterOver) a = kLimiterOver;  // rounding in the gain only
  float past = a - kLimiterKnee, y = a - past * past / (4 * (kLimiterCeiling - kLimiterKnee));
  return x < 0 ? -y : y;
}

// Limits `frames` interleaved stereo frames in place; they come out kLimiterFrames - 1 frames late.
// Both sides get one gain, so the image does not move.
//
// The gain held at any time is no more than any frame in the delay asks for, and the gain applied
// to a frame is the mean of those held while it was in the delay: so no frame passes kLimiterOver.
static inline void limiter_run(struct limiter* l, float* io, uint32_t frames) {
  for (uint32_t i = 0; i < frames; ++i) {
    float* f = io + (size_t)i * 2;
    for (int c = 0; c < 2; ++c)
      if (!isfinite(f[c])) f[c] = 0.0f;
    float left = fabsf(f[0]), right = fabsf(f[1]), peak = left > right ? left : right;
    uint32_t at = l->at;
    l->delay[at][0] = f[0];
    l->delay[at][1] = f[1];
    l->need[at] = peak > kLimiterOver ? kLimiterOver / peak : 1.0f;
    float g;
    if (l->calm == kLimiterFrames && l->need[at] == 1.0f) {
      l->held[at] = g = 1.0f;  // nothing too loud in sight
    } else {
      float hold = 1.0f;
      for (int k = 0; k < kLimiterFrames; ++k)
        if (l->need[k] < hold) hold = l->need[k];
      float back = l->gain + (1.0f - l->gain) * l->release;
      if (back > 0.999f) back = 1.0f;  // 0.01 dB; nearer to 1 the steps get lost in a float
      l->gain = l->held[at] = hold < back ? hold : back;
      l->calm = l->gain < 1.0f ? 0 : l->calm < kLimiterFrames ? l->calm + 1 : l->calm;
      float sum = 0.0f;
      for (int k = 0; k < kLimiterFrames; ++k) sum += l->held[k];
      g = l->calm == kLimiterFrames ? 1.0f : sum / kLimiterFrames;
    }
    l->at = at = (at + 1) % kLimiterFrames;
    for (int c = 0; c < 2; ++c) f[c] = limiter_bend(l->delay[at][c] * g);
  }
}
