#pragma once
// Shared by the standalone images (Tape, Breaks): follows a pulse clock
// (MIDI: 24 ticks a beat). Tick times are estimated in frames; the tempo is
// smoothed and the tick grid phase-locked to them. A pause (a stopped
// sequencer) keeps the tempo, so the clock is in time again as soon as it's back.

#include <math.h>
#include <stdint.h>

namespace sa {

// pulse clock choices (pulses a beat), the same in every app
static constexpr int kPulsePpqns[] = {1, 2, 4, 8, 24};
static constexpr int kNumPulsePpqns = 5;

struct MidiClock {
  bool locked = false;       // tempo known
  bool start_pending = false;
  bool gap = false;          // ticks came back after a short pause (the user clears it)
  double period = 0;         // frames per tick
  double grid = 0;           // frame of tick `tick` (smoothed)
  double last_obs = 0;       // frame of the last tick as observed
  int32_t tick = 0;          // ticks since MIDI Start (or since we joined)
  int32_t seen = 0;
  int32_t n_avg = 0;
  double held = 0;           // tempo kept through a Pause() (frames per tick), 0 = none
  int32_t held_ok = 0;       // ticks since then that matched it
  int tpb = 24;              // ticks per beat

  int LockTicks() const { return tpb >= 12 ? 12 : 3; }
  void Reset() { const int t = tpb; *this = MidiClock(); tpb = t; }
  // gone quiet: not locked any more, but the tempo is kept for its return
  void Pause() { const double p = locked ? period : held; Reset(); held = p; }

  // returns true when a MIDI Start reset the tick grid here
  bool OnTick(double f) {
    const double dt = f - last_obs;
    const bool have_dt = seen > 0 && dt > 0;
    last_obs = f;
    ++seen;
    if (have_dt) {
      if (held > 0) {
        // back from a Pause: two ticks at the old tempo and it's locked again
        if (fabs(dt - held) < 0.03 * held) {
          if (++held_ok >= 2) { period = held; locked = true; held = 0; }
        } else {
          held = 0;  // a new tempo: learn it
          n_avg = 1;
          period = dt;
        }
      } else if (period > 0 && dt > 4.0 * period) {
        gap = true;  // a short pause, not a tick: keep the tempo
      } else if (!locked) {
        ++n_avg;
        period = (n_avg == 1) ? dt : period + (dt - period) / n_avg;
        if (n_avg >= LockTicks()) locked = true;
      } else if (dt > 2.5 * period || dt < 0.4 * period) {
        locked = false;  // tempo jump: re-learn it
        n_avg = 1;
        period = dt;
      } else {
        period += (dt - period) / (tpb >= 12 ? 48.0 : 6.0);
      }
    }
    if (start_pending || seen == 1) {
      const bool was_start = start_pending;
      start_pending = false;
      tick = 0;
      grid = f;
      return was_start;
    }
    ++tick;
    const double pred = grid + period;
    grid = locked ? pred + (f - pred) * 0.1 : f;
    return false;
  }

  // followed while ticks keep coming (a few missed are fine)
  bool Live(double now) const { return locked && now - last_obs < 4.0 * period * (tpb >= 12 ? 6 : 1) + 2400; }
  double TickPos(double frame) const { return tick + (frame - grid) / period; }
  double FrameOf(double t) const { return grid + (t - tick) * period; }
  double BeatPos(double frame) const { return TickPos(frame) / tpb; }
  float Bpm(float sample_rate) const { return period > 0 ? (float)(60.0 * sample_rate / (period * tpb)) : 0.0f; }
};

}  // namespace sa
