// BreakStretch: keyframe time stretching for samples held in memory.
//
// A port of the extrema-sampling engine from Capicola by Matthew Nielsen /
// heavylight industries (https://github.com/heavylight-industries/capicola,
// lib/Analyzer.h, lib/Granule.h, lib/KeyframeRecorder.h), described in
// "Keyframe Time Stretching via Extrema Sampling" (DAFx26).
//
// Copyright (C) 2026 Matthew Nielsen (the method and the original code)
// Copyright (C) 2026 the port's authors
//
// This file is free software: you can redistribute it and/or modify it under
// the terms of the GNU Affero General Public License as published by the Free
// Software Foundation, either version 3 of the License, or (at your option)
// any later version. It is distributed WITHOUT ANY WARRANTY; see
// <https://www.gnu.org/licenses/>.
//
// How it works here
// -----------------
// Capicola stretches a live input held in a ring. A sampler has the whole
// sample, so this port analyses it once when it loads and the reader needs no
// fences:
//  * Keyframes (Analyze): the local peaks and valleys of the sample's mono mix,
//    found from the derivative of a B-spline front end, kept only when they
//    differ from the last by more than a threshold. Silences are pinned with
//    keyframes, and long gaps get guard keyframes. Only their times are kept:
//    the audio is always read from the PCM itself (Capicola's "top of Quality"
//    mode), so the keyframes only steer the grains.
//  * The grid ("ideal") is where the sample should be read right now. The
//    caller sets it every frame from the tempo, so it can move at any speed,
//    either way, or jump.
//  * The head ("actual") reads at speed +/-1 (pitch kept). When it is more
//    than `leash` keyframes from the grid (or, in sparse material, further than
//    the sparse leash allows), it crossfades back onto the grid over the span
//    of `leash` keyframes: busy material gets short grains, sparse material
//    long ones, so beats and tones survive.
//  * Two such voices trade places when the grid jumps (Punch): the new one is
//    seated at the grid and fades in while the old one fades out. After a
//    punch the splice is held off briefly, so an attack plays through.
// In repitch mode the head simply follows the grid, like a varispeed.
//
// Plain C++ with no Teensy dependencies (host tests in software/test/breaks).

#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

namespace breaks {

// ---- keyframe analysis ------------------------------------------------------

// Sample times of the keyframes of one sample, ascending. Owned by the caller.
struct Keyframes {
  uint32_t *time = nullptr;   // frames
  uint32_t count = 0;
  uint32_t capacity = 0;
};

// Finds keyframes in an int16 buffer (mono or interleaved stereo), a slice at
// a time (Step), so a long sample can be analysed from loop() without
// stalling the screen. With out->time null it only counts them, so the exact
// storage can be allocated before a second pass.
class KeyframeAnalyzer {
public:
  static constexpr float kThreshold = 0.001f;        // Capicola's default Quality
  static constexpr int kSilenceSamples = 512;
  static constexpr float kSilenceFloor = 0.001f;
  static constexpr uint32_t kMaxGap = 1200;          // guard keyframe: 25 ms

  void Begin(const int16_t *pcm, uint32_t frames, int channels, Keyframes *out) {
    pcm_ = pcm;
    frames_ = frames;
    channels_ = channels == 1 ? 1 : 2;
    out_ = out;
    out_->count = 0;
    pos_ = 0;
    for (float &r : ring_) r = 0.0f;
    older_v_ = older_d1_ = 0.0f;
    prev_v_ = 0.0f;
    quiet_ = silent_ = false;
    quiet_start_ = 0;
    last_value_ = 0.0f;
  }

  bool done() const { return pos_ >= frames_ + 3; }
  uint32_t progress_frames() const { return pos_ < frames_ ? pos_ : frames_; }

  // Analyse up to `n` more frames; returns true when finished
  bool Step(uint32_t n) {
    for (; n > 0 && !done(); --n) {
      float x = 0.0f;
      if (pos_ < frames_) {
        x = channels_ == 1 ? pcm_[pos_] * (1.0f / 32768.0f)
                           : (pcm_[2 * pos_] + pcm_[2 * pos_ + 1]) * (0.5f / 32768.0f);
      }
      Analyze(x);
      ++pos_;
    }
    if (done()) {
      // a closing keyframe at the end, so every frame is bracketed
      if (frames_ && (!out_->count || last_t_ < frames_ - 1)) Push(frames_ - 1, 0.0f);
    }
    return done();
  }

private:
  const int16_t *pcm_ = nullptr;
  uint32_t frames_ = 0;
  int channels_ = 2;
  Keyframes *out_ = nullptr;
  uint32_t pos_ = 0;
  float ring_[4];
  float older_v_, older_d1_;
  float prev_v_;
  bool quiet_, silent_;
  uint32_t quiet_start_;
  float last_value_;
  uint32_t last_t_ = 0;

  void Push(uint32_t t, float v) {
    if (t >= frames_) return;  // (the front end runs a few frames past the end)
    if (out_->count && t <= last_t_) return;
    if (out_->time) {
      if (out_->count >= out_->capacity) return;
      out_->time[out_->count] = t;
    }
    ++out_->count;
    last_t_ = t;
    last_value_ = v;
  }

  // One sample in. The front end is a cubic B-spline at a whole delay: its
  // value and slope at the sample two behind the newest.
  void Analyze(float x) {
    ring_[3] = ring_[2];
    ring_[2] = ring_[1];
    ring_[1] = ring_[0];
    ring_[0] = x;
    const float v = (ring_[0] + 4.0f * ring_[1] + ring_[2]) * (1.0f / 6.0f);
    const float d1 = (ring_[2] - ring_[0]) * 0.5f;
    const bool first = pos_ == 0;
    const float ov = older_v_, od1 = older_d1_;
    older_v_ = v;
    older_d1_ = d1;
    if (pos_ < 2) {
      if (first) Push(0, 0.0f);
      return;
    }
    const uint32_t t = pos_ - 1;  // the front end's sample

    // silences: pinned with a zero keyframe where they start and end
    const float a = v < 0 ? -v : v;
    if (a < kSilenceFloor) {
      if (!quiet_) { quiet_ = true; quiet_start_ = t; }
      else if (!silent_ && t - quiet_start_ >= (uint32_t)kSilenceSamples) {
        silent_ = true;
        Push(quiet_start_, 0.0f);
      }
    } else if (!silent_ || a >= 2.0f * kSilenceFloor) {
      if (silent_ && t > 0) Push(t - 1, 0.0f);
      quiet_ = silent_ = false;
    }
    prev_v_ = v;

    // an extremum: the slope crosses zero, and it differs enough from the last
    const bool crossed = (od1 > 0.0f && d1 <= 0.0f) || (od1 < 0.0f && d1 >= 0.0f);
    const float diff = v - last_value_;
    if (crossed && (diff < 0 ? -diff : diff) > kThreshold) {
      const float sum = (od1 < 0 ? -od1 : od1) + (d1 < 0 ? -d1 : d1);
      const float alpha = sum > 0.0f ? (od1 < 0 ? -od1 : od1) / sum : 0.0f;
      Push(pos_ - 2 + (alpha >= 0.5f ? 1 : 0), alpha >= 0.5f ? v : ov);
    } else if (out_->count && t - last_t_ > kMaxGap) {
      Push(t, silent_ ? 0.0f : v);  // guard keyframe
    }
  }
};

// ---- the reader -------------------------------------------------------------

// A sample to read: int16 PCM (mono, or interleaved stereo) and its
// keyframes. Reads wrap around the sample (a loop of the whole sample is
// seamless at the reader). Mono reads come out on both sides.
struct Source {
  const int16_t *pcm = nullptr;
  int channels = 2;
  uint32_t frames = 0;
  const Keyframes *kf = nullptr;
  float rate = 1.0f;   // the file's sample rate / the output's
  bool valid() const { return pcm && frames >= 4 && kf && kf->count >= 2; }
};

// A position on an unwrapped timeline (frames; lap n of the sample starts at
// n * frames), with the index of the keyframe at or after it, also unwrapped
// (lap n's keyframes are n * count + i).
struct Cursor {
  double pos = 0;
  int64_t k = 0;
};

class Stretcher {
public:
  static constexpr double kDistPerK = 48.0;      // c: the sparse leash's spacing (1 ms)
  static constexpr double kSparseMin = 516.0;
  static constexpr float kSparseFadeMin = 256.0f;
  static constexpr float kMinFade = 48.0f;       // never a click
  static constexpr int kAttackHold = 1024;       // frames with no splice after a punch
  static constexpr float kFenceGuard = 96.0f;    // frames: how close a head may get to the fence

  void Init() {
    for (Voice &v : voice_) v = Voice();
    live_ = 0;
    gain_ = 1.0f;
    step_ = 0.0f;
  }

  void SetLeash(int k) { leash_ = k < 2 ? 2 : k; }
  void SetPunchFade(float frames) { punch_fade_ = frames < 1.0f ? 1.0f : frames; }
  void SetRepitch(bool on) { repitch_ = on; }
  int leash() const { return leash_; }

  // Splices taken since Init (for tests and the debug page)
  uint32_t splices() const { return splices_; }
  uint32_t punches() const { return punches_; }
  bool fading() const { return gain_ < 1.0f; }

  // Where the live voice's head is, in frames into its sample (for the screen)
  double head() const {
    const Voice &v = voice_[live_];
    if (!v.src.valid()) return 0;
    double p = fmod(v.actual.pos, (double)v.src.frames);
    return p < 0 ? p + v.src.frames : p;
  }

  // Jump: the other voice starts reading `src` at `pos`, moving `dir`, and
  // fades in while the current one fades out.
  void Punch(const Source &src, double pos, int dir, bool attack = true) {
    live_ ^= 1;
    Voice &v = voice_[live_];
    v.src = src;
    v.Seat(pos);
    v.dir = dir < 0 ? -1 : 1;
    v.splicing = false;
    v.hold = attack ? (int)punch_fade_ + kAttackHold : 0;
    gain_ = 0.0f;
    step_ = 1.0f / punch_fade_;
    ++punches_;
  }

  // Stop reading a sample that is about to be overwritten
  void Forget(const int16_t *pcm) {
    for (Voice &v : voice_)
      if (v.src.pcm == pcm) v.src = Source();
  }

  // Output one stereo frame. `grid` is where the live voice's sample should be
  // read now (frames, unwrapped), `speed` how fast the grid moves (frames per
  // output frame, signed). `fence` is where the slice being played ends (the
  // next slice's attack), in the same frames: a head running ahead of the grid
  // is spliced back before it gets there. The outgoing voice keeps its own
  // grid moving at the speed it had.
  void Render(double grid, float speed, double fence, float &l, float &r) {
    Voice &in = voice_[live_];
    in.speed = speed;
    in.grid_target = grid;
    in.fence = fence;
    in.fenced = true;
    float il = 0, ir = 0;
    Read(in, true, il, ir);
    if (gain_ >= 1.0f) {
      l = il;
      r = ir;
      return;
    }
    Voice &out = voice_[live_ ^ 1];
    float ol = 0, orr = 0;
    out.grid_target += out.speed;
    out.fenced = false;
    Read(out, false, ol, orr);
    const float w = SmoothStep(gain_);
    l = il * w + ol * (1.0f - w);
    r = ir * w + orr * (1.0f - w);
    gain_ += step_;
    if (gain_ > 1.0f) gain_ = 1.0f;
  }

  static float SmoothStep(float p) { return p * p * (3.0f - 2.0f * p); }

private:
  struct Voice {
    Source src;
    Cursor ideal, actual, temp;
    double grid_target = 0;
    double fence = 0;
    bool fenced = false;
    float speed = 1.0f;
    int dir = 1;
    bool splicing = false;
    float phase = 0, inc = 0;
    int hold = 0;

    void Seat(double pos) {
      ideal.pos = actual.pos = temp.pos = grid_target = pos;
      ideal.k = actual.k = temp.k = Find(pos);
    }

    // keyframe time by unwrapped index
    double T(int64_t k) const {
      const int64_t n = src.kf->count;
      int64_t lap = k / n, i = k % n;
      if (i < 0) { i += n; --lap; }
      return (double)lap * src.frames + src.kf->time[i];
    }

    // index of the first keyframe at or after `pos` (binary search)
    int64_t Find(double pos) const {
      if (!src.valid()) return 0;
      const double f = src.frames;
      double lapf = floor(pos / f);
      const double in = pos - lapf * f;
      const uint32_t *t = src.kf->time;
      uint32_t lo = 0, hi = src.kf->count;
      while (lo < hi) {
        const uint32_t mid = (lo + hi) >> 1;
        if (t[mid] < in) lo = mid + 1; else hi = mid;
      }
      return (int64_t)lapf * src.kf->count + lo;
    }

    // keep k bracketing pos as it moves a little
    void Step(Cursor &c) const {
      int guard = 64;
      while (T(c.k) < c.pos && guard--) ++c.k;
      while (T(c.k - 1) >= c.pos && guard--) --c.k;
      if (guard <= 0) c.k = Find(c.pos);
    }

    // stereo read at a fractional, unwrapped position (Catmull-Rom, as PcmRing)
    void ReadPcm(double pos, float &l, float &r) const {
      const double f = src.frames;
      double p = pos;
      if (p < 0 || p >= f) p = pos - floor(pos / f) * f;  // (a divide only when it wraps)
      int32_t i = (int32_t)p;
      const float fr = (float)(p - i);
      const int32_t n = (int32_t)src.frames;
      const int32_t im = i == 0 ? n - 1 : i - 1;
      const int32_t i1 = i + 1 >= n ? i + 1 - n : i + 1;
      const int32_t i2 = i1 + 1 >= n ? i1 + 1 - n : i1 + 1;
      const int16_t *s = src.pcm;
      if (src.channels == 1) {
        l = r = Hermite(s[im], s[i], s[i1], s[i2], fr);
        return;
      }
      l = Hermite(s[2 * im], s[2 * i], s[2 * i1], s[2 * i2], fr);
      r = Hermite(s[2 * im + 1], s[2 * i + 1], s[2 * i1 + 1], s[2 * i2 + 1], fr);
    }

    static float Hermite(float xm, float x0, float x1, float x2, float f) {
      const float c1 = 0.5f * (x1 - xm);
      const float c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
      const float c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
      return ((c3 * f + c2) * f + c1) * f + x0;
    }
  };

  Voice voice_[2];
  int live_ = 0;
  float gain_ = 1.0f, step_ = 0.0f;
  int leash_ = 64;
  float punch_fade_ = 48.0f;
  bool repitch_ = false;
  uint32_t splices_ = 0, punches_ = 0;

  // The grain size for keyframes spanning `span` frames: the span itself, or
  // in sparse material the sparse leash's K c^2 / spacing (Granule::Grain)
  float Grain(double span) const {
    const double kc = (double)leash_ * kDistPerK;
    return (float)((span > kc) ? kc * kc / span : span);
  }

  void Read(Voice &v, bool live, float &l, float &r) {
    if (!v.src.valid()) { l = r = 0; return; }
    v.ideal.pos = v.grid_target;
    // only the live voice tracks keyframes (to plan splices): an outgoing one
    // just fades, and Punch re-seats a voice before it's live again
    if (live) v.Step(v.ideal);

    if (repitch_) {
      // varispeed: the head is the grid
      v.actual = v.ideal;
      v.splicing = false;
      v.ReadPcm(v.actual.pos, l, r);
      return;
    }

    if (live) {
      v.Step(v.actual);
      if (v.splicing) v.Step(v.temp);
    }

    // the leash: a splice back onto the grid once the head has drifted
    if (!v.splicing && live) {
      const int64_t dk = v.actual.k - v.ideal.k;
      const int64_t lead = dk < 0 ? -dk : dk;
      const double du = v.actual.pos - v.ideal.pos;
      const double ds = du < 0 ? -du : du;
      bool go = lead > leash_;
      if (ds > kSparseMin && ds * ds > (double)leash_ * kDistPerK * kDistPerK * (double)(lead < 1 ? 1 : lead))
        go = true;
      if (v.hold > 0) { --v.hold; go = false; }
      // the fence: a head ahead of the grid about to reach the next slice
      bool guard = false;
      if (v.fenced && du * v.dir > 0.0) {
        const double room = (v.fence - v.actual.pos) * v.dir;
        guard = room < (double)kFenceGuard * v.src.rate;
      }
      if (guard && live && !go) {
        v.temp = v.ideal;
        v.phase = 0.0f;
        v.inc = 1.0f / kMinFade;
        v.splicing = true;
        ++splices_;
      } else if (go && live) {
        // budget: the span of `leash` keyframes on the side the grid is heading
        // into (behind when the head lags or the grid runs backwards)
        const int64_t k = v.ideal.k;
        double span;
        if (du * v.dir < 0 || v.speed * v.dir < 0)
          span = v.T(k - 1) - v.T(k - leash_);
        else
          span = v.T(k + leash_ - 1) - v.T(k - 1);
        float fade = Grain(span);
        const float lo = (float)span < kSparseFadeMin ? (float)span : kSparseFadeMin;
        if (fade < lo) fade = lo;
        // a head ahead of the grid must land before the fence (90% of the room)
        if (v.fenced && du * v.dir > 0.0) {
          const float room = (float)((v.fence - v.actual.pos) * v.dir / v.src.rate);
          if (fade > 0.9f * room) fade = 0.9f * room;
        }
        if (fade < kMinFade) fade = kMinFade;
        v.temp = v.ideal;
        v.phase = 0.0f;
        v.inc = 1.0f / fade;
        v.splicing = true;
        ++splices_;
      }
    } else {
      if (v.hold > 0) --v.hold;
      // a fade in flight whose outgoing head would cross the fence: finish it first
      if (v.fenced && (v.actual.pos - v.temp.pos) * v.dir > 0.0) {
        const double room = (v.fence - v.actual.pos) * v.dir / v.src.rate;
        const float need = (float)(1.0 - v.phase) / (float)(room > 1.0 ? room : 1.0);
        if (need > v.inc) v.inc = need;
      }
    }

    const double step = v.dir * v.src.rate;
    if (v.splicing) {
      float il, ir, ol, orr;
      v.ReadPcm(v.temp.pos, il, ir);
      v.ReadPcm(v.actual.pos, ol, orr);
      const float w = SmoothStep(v.phase);
      l = il * w + ol * (1.0f - w);
      r = ir * w + orr * (1.0f - w);
      v.temp.pos += step;
      v.actual.pos += step;
      v.phase += v.inc;
      if (v.phase >= 1.0f) {
        v.actual = v.temp;
        v.splicing = false;
      }
      return;
    }
    v.ReadPcm(v.actual.pos, l, r);
    v.actual.pos += step;
  }
};

}  // namespace breaks
