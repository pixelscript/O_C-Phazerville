#pragma once
// Shared by the standalone images (Tape, Breaks): a tempo-synced LFO, used as
// a CV source after CV1-8. Its phase comes from the app's beat position, so a
// 1-bar LFO always starts on the downbeat.

#include <math.h>
#include <stdint.h>

namespace sa {

enum LfoShape : uint8_t { LFO_SINE, LFO_TRI, LFO_SAW_UP, LFO_SAW_DOWN, LFO_SQUARE, LFO_RANDOM, LFO_SHAPES };

// -1..+1 at `phase` (cycles); `cycle` seeds the random shape
inline float Lfo(int shape, double phase, int64_t cycle) {
  const float p = (float)(phase - floor(phase));
  switch (shape) {
    case LFO_TRI: return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p;
    case LFO_SAW_UP: return 2.0f * p - 1.0f;
    case LFO_SAW_DOWN: return 1.0f - 2.0f * p;
    case LFO_SQUARE: return p < 0.5f ? 1.0f : -1.0f;
    case LFO_RANDOM: {
      // a new value each cycle (sample and hold)
      uint32_t h = (uint32_t)cycle * 0x9E3779B1u + 0x7F4A7C15u;
      h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13;
      return (h >> 8) * (2.0f / 16777216.0f) - 1.0f;
    }
    default: return sinf(6.2831853f * p);
  }
}

// rates, in beats per cycle
static constexpr int kLfoRates = 8;
static constexpr float kLfoBeats[kLfoRates] = {0.25f, 0.5f, 1, 2, 4, 8, 16, 32};
static constexpr int kLfoDefaultRate = 4;  // 1 bar (of 4)

inline const char *LfoRateName(int r) {
  static const char *const n[kLfoRates] = {"1/16", "1/8", "1/4", "1/2", "1 bar", "2 bars", "4 bars", "8 bars"};
  return n[r < 0 ? 0 : r >= kLfoRates ? kLfoRates - 1 : r];
}
inline const char *LfoShapeName(int s) {
  static const char *const n[LFO_SHAPES] = {"sine", "triangle", "saw up", "saw down", "square", "random"};
  return n[s < 0 ? 0 : s >= LFO_SHAPES ? LFO_SHAPES - 1 : s];
}

// the LFO as a CV, -5..+5 V, at `beat` (beats since the app's origin)
inline float LfoVolts(int shape, int rate, double beat) {
  const double c = beat / kLfoBeats[rate < 0 ? 0 : rate >= kLfoRates ? kLfoRates - 1 : rate];
  return 5.0f * Lfo(shape, c, (int64_t)floor(c));
}

}  // namespace sa
