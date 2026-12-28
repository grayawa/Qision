// SPDX-License-Identifier: GPL-3.0-or-later

// The audio link carries stereo; a speaker DSP graph with four outputs is folded to two here,
// iPad's in PCM16 and visionOS's in Float32. Shared by the driver (idroid_audio.c) and its host-side test (downmix_test.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

// Which outputs of a four-channel graph make up each side of the link.
enum downmix4_layout {
  // iPad: stereo on outputs 0/1 (and their partner drivers on 2/3, or zeros on 2-speaker
  // iPads). Left = 0 + 2, right = 1 + 3, summed with saturation: full level where 2/3 are
  // silent, woofer and tweeter combined where they are not.
  DOWNMIX4_PAIRS_INTERLEAVED,
  // visionOS (speaker_general): the graph splits the stereo input and joins it as
  // [L, L, R, R], each side's two outputs a driver of that side. Left = (0 + 1) / 2,
  // right = (2 + 3) / 2: a graph that copies each side to both its outputs reads back at the
  // level it was given, and a side split across two drivers by a crossover is put back together
  // at -6 dB (summed, it could clip).
  DOWNMIX4_SIDES_ADJACENT,
};

static inline int16_t downmix_clamp_s16(int32_t v) {
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return (int16_t)v;
}

// Folds `frames` interleaved four-channel frames of `in` into interleaved stereo in `out`.
static inline void downmix4_to_stereo(enum downmix4_layout layout, const int16_t* in, int16_t* out,
                                      uint32_t frames) {
  for (uint32_t i = 0; i < frames; ++i) {
    const int16_t* f = in + (size_t)i * 4;
    if (layout == DOWNMIX4_SIDES_ADJACENT) {
      // An arithmetic shift rounds toward negative infinity: never out of range.
      out[i * 2 + 0] = (int16_t)(((int32_t)f[0] + f[1]) >> 1);
      out[i * 2 + 1] = (int16_t)(((int32_t)f[2] + f[3]) >> 1);
    } else {
      out[i * 2 + 0] = downmix_clamp_s16((int32_t)f[0] + f[2]);
      out[i * 2 + 1] = downmix_clamp_s16((int32_t)f[1] + f[3]);
    }
  }
}

// DOWNMIX4_SIDES_ADJACENT for a Float32 stream: nothing is cut off, a sample may pass full scale.
static inline void downmix4_sides_f32(const float* in, float* out, uint32_t frames) {
  for (uint32_t i = 0; i < frames; ++i) {
    const float* f = in + (size_t)i * 4;
    out[i * 2 + 0] = (f[0] + f[1]) * 0.5f;
    out[i * 2 + 1] = (f[2] + f[3]) * 0.5f;
  }
}
