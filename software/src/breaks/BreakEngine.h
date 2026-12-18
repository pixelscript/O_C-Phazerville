// BreakEngine: the audio core of the Breaks firmware.
//
// Plain C++ with no Teensy dependencies, so it can be unit tested on a
// desktop (see software/test/breaks). It runs in the audio thread: the
// firmware wraps it in an AudioStream (AudioBreakDeck.h) and feeds it
// commands, triggers and clock events.
//
// Model
// -----
// Four sample slots (A B X Y), each a layer with its own reader and
// sequencer. In switch mode one plays at a time; in layer mode any of them
// play together, muted and unmuted on the beat or bar. Each sample knows its
// own tempo (from its file name) and length in beats, so it can be cut into
// slices on the beat grid and stretched to the current tempo.
//
// Tempo comes from, in order (Tempo setting "auto"): MIDI clock, a pulse
// clock on a gate input, the time between loop triggers, or the internal BPM.
// The engine keeps a beat position (`beat_`) that follows the chosen clock.
//
// The loop: a window `length` beats long, starting `start` beats into the
// sample. A loop trigger restarts it. The time between two triggers sets the
// loop length when a clock gives the tempo (rounded to 1/4 .. 64 beats), or
// sets the tempo when nothing else does (the loop length stays as set).
// In layer mode each layer keeps its own length: with Length "whole" and no
// trigger each loops its own sample; otherwise that length is a cycle they all
// restart on, a longer layer playing its first part and a shorter one looping
// inside it.
//
// Every slice (1/4, 1/8 or 1/16 note) the sequencer picks what plays:
//  * Shuffle, slice mode: each slice may be swapped for another slice of the
//    sample; the amount is the chance. Same seed, more shuffle: more swaps,
//    the earlier swaps kept. The seed changes every loop ("reroll") or only
//    when asked.
//  * Shuffle, window mode: the knob moves the loop window through the sample.
//  * Reverse: the chance a slice plays backwards.
//  * Beat repeat: the chance a beat repeats its first 1/8 .. 1/64, or held by a
//    gate / the left push, repeating from where it was engaged.
// The sequencer turns this into a read position in the sample, frame by
// frame, and BreakStretch reads it there: stretched (pitch kept) or repitched.
// Any jump in that position is a crossfaded punch.
//
// Output: volume, DJ filter, bit crush, compressor, then a limiter that never
// adds latency (instant attack, 50 ms hold, ~150 ms release).

#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>
#include "BreakStretch.h"

namespace breaks {

static constexpr int kSlots = 4;

static inline int16_t Sat16(int32_t x) {
  return x > 32767 ? 32767 : (x < -32768 ? -32768 : (int16_t)x);
}

// Follows a pulse clock (MIDI: 24 per beat). Tick times are estimated in
// frames; tempo is smoothed and the tick grid is phase-locked to them.
struct Clock {
  bool locked = false;
  bool start_pending = false;
  bool gap = false;      // set when ticks resumed after a pause (the user clears it)
  double period = 0;     // frames per tick
  double grid = 0;       // frame of tick `tick` (smoothed)
  double last_obs = -1e18;
  int32_t tick = 0;
  int32_t seen = 0;
  int32_t n_avg = 0;
  int tpb = 24;          // ticks per beat

  int LockTicks() const { return tpb >= 12 ? 12 : 3; }
  void Reset() { const int t = tpb; *this = Clock(); tpb = t; }

  // returns true when the grid was reset (MIDI Start, or the first tick)
  bool OnTick(double f) {
    const double dt = f - last_obs;
    const bool have_dt = seen > 0 && dt > 0;
    last_obs = f;
    ++seen;
    if (have_dt) {
      if (period > 0 && dt > 4.0 * period) {
        gap = true;  // a pause (a stopped sequencer), not a tick: keep the tempo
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
      const bool was = start_pending || seen == 1;
      start_pending = false;
      tick = 0;
      grid = f;
      return was;
    }
    ++tick;
    const double pred = grid + period;
    grid = locked ? pred + (f - pred) * 0.1 : f;
    return false;
  }

  // a clock that has gone quiet for a few ticks is no longer followed
  bool Live(double now) const { return locked && now - last_obs < 4.0 * period * (tpb >= 12 ? 6 : 1) + 2400; }
  double BeatPos(double frame) const { return (tick + (frame - grid) / period) / tpb; }
  float Bpm(float sample_rate) const { return period > 0 ? (float)(60.0 * sample_rate / (period * tpb)) : 0.0f; }
};

// One sample slot. The UI fills in a slot that is not ready (the audio thread
// ignores it), then posts CMD_SLOT_READY. Its memory is allocated per load.
struct Slot {
  int16_t *pcm = nullptr;      // int16, `channels` interleaved
  int channels = 2;
  Keyframes kf;
  uint32_t frames = 0;
  double loop_frames = 0;      // frames the beats span (less than `frames` when there's a tail), 0 = all
  float bpm = 120.0f;          // the sample's own tempo
  float beats = 4.0f;          // its loop in beats (a whole number)
  float rate = 1.0f;           // file sample rate / output rate
  float gain = 1.0f;           // normalisation
  volatile bool ready = false;

  // frames of the file per beat
  double fpb() const { return (loop_frames > 0 ? loop_frames : (double)frames) / beats; }
  Source source() const {
    Source s;
    s.pcm = pcm;
    s.channels = channels;
    s.frames = frames;
    s.kf = &kf;
    s.rate = rate;
    return s;
  }
};

enum Param : uint8_t {
  P_VOLUME,        // 0..1000
  P_SHUFFLE,       // 0..1000
  P_REPEAT,        // 0..1000 chance per beat
  P_REVERSE,       // 0..1000 chance per slice
  P_FILTER,        // -1000 (low pass) .. +1000 (high pass)
  P_BITS,          // 0..1000
  P_RATE,          // 0..1000
  P_COMP,          // 0..1000
  P_MOD_COUNT,     // ---- the above can be modulated by CV
  P_REPEAT_DIV = P_MOD_COUNT,  // 0..3: 1/8 1/16 1/32 1/64
  P_SHUFFLE_MODE,  // 0 slices, 1 window
  P_REROLL,        // 0 fixed, 1 every loop
  P_SLICE,         // 0 1/4, 1 1/8, 2 1/16
  P_SWITCH,        // 0 bar, 1 beat, 2 instant
  P_REPITCH,       // 0 stretch, 1 repitch
  P_GRAIN,         // leash, keyframes
  P_BEATS_PER_BAR,
  P_LENGTH,        // loop length in quarter beats, 0 = the whole sample
  P_TEMPO_SRC,     // TempoSrc
  P_BPM,           // internal tempo x10; 0 = the sample's own
  P_FOLLOW,        // MIDI start/stop runs the transport
  P_PPQN,          // pulse clock: pulses per beat
  P_LEVEL_A,       // 0..1000, one per slot (A B X Y)
  P_LEVEL_B,
  P_LEVEL_X,
  P_LEVEL_Y,
  P_LAYER,         // 0 switch (one slot plays), 1 layer (any play together)
  P_COUNT
};

enum TempoSrc : uint8_t { TEMPO_AUTO, TEMPO_MIDI, TEMPO_CLOCK, TEMPO_TRIG, TEMPO_INTERNAL, TEMPO_SRC_COUNT };

enum CommandType : uint8_t {
  CMD_PARAM,        // track = param, arg = value
  CMD_SELECT,       // arg = slot (switches as the Switch setting says)
  CMD_SLOT_CLEAR,   // arg = slot: stop reading it (the UI is about to load it)
  CMD_SLOT_READY,   // arg = slot
  CMD_TRANSPORT,    // arg = run
  CMD_RESTART,      // as a loop trigger, from the UI
  CMD_REROLL,       // a new shuffle seed now
  CMD_REPEAT_HOLD,  // arg = held
  CMD_CLEAR_LENGTH, // forget the length the triggers set
  CMD_TOGGLE,       // arg = slot: layer mode, mute / unmute (as the Switch setting says)
  CMD_FOCUS,        // arg = slot: the one the screen and CV outs follow (layer mode)
  CMD_WAIT_START,   // stop, and start on the first MIDI Start, clock tick or loop trigger
  CMD_SET_ON,       // arg = mask: layer mode, the slots that play (a session's)
};

struct Command {
  CommandType type;
  uint8_t track;
  int32_t arg;
};

// CV modulation, set from the core ISR (added to P_VOLUME .. P_COMP and the
// slot levels, in their own units), plus a slot chosen by CV (-1 = none)
struct Mods {
  int32_t add[P_MOD_COUNT] = {};
  int32_t level_add[kSlots] = {};
  int32_t repeat_div_add = 0;  // steps added to P_REPEAT_DIV
  int8_t slot = -1;
};

// An LFO, -1..+1 at `phase` (0..1) of cycle `cycle`
enum LfoShape : uint8_t { LFO_SINE, LFO_TRI, LFO_SAW_UP, LFO_SAW_DOWN, LFO_SQUARE, LFO_RANDOM, LFO_SHAPES };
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

class BreakEngine {
public:
  static constexpr int kDefaultSampleRate = 48000;
  static constexpr float kPunchFade = 48.0f;  // frames: the crossfade at each jump

  void Init(Slot *slots, uint32_t sample_rate) {
    slots_ = slots;
    sr_ = (float)sample_rate;
    for (Layer &ly : layers_) {
      ly.st.Init();
      ly.st.SetLeash(params_[P_GRAIN]);
      ly.st.SetPunchFade(kPunchFade);
    }
    midi_.Reset();
    midi_.tpb = 24;
    pulse_.Reset();
    pulse_.tpb = params_[P_PPQN];
    rel_ = expf(-1.0f / (0.150f * sr_ / 4.0f));
    hold_frames_ = (int32_t)(0.050f * sr_);
    comp_att_ = expf(-1.0f / (0.005f * sr_));
    comp_rel_ = expf(-1.0f / (0.120f * sr_));
    env_coef_ = expf(-1.0f / (0.010f * sr_));
    layer_step_ = 1.0f / kPunchFade;
    UpdateFilter();
    UpdateCrush();
  }

  // ---- commands, at the start of a block
  void Apply(const Command &c) {
    const bool slot_ok = c.arg >= 0 && c.arg < kSlots;
    switch (c.type) {
      case CMD_PARAM: SetParam(c.track, c.arg); break;
      case CMD_SELECT:
        if (!slot_ok) break;
        if (Layered()) { focus_ = c.arg; break; }
        pending_slot_ = c.arg;
        if (params_[P_SWITCH] == 2 || !running_ || !playing_) SwitchNow();
        break;
      case CMD_TOGGLE:
        if (!slot_ok) break;
        focus_ = c.arg;
        if (!Layered()) { Apply(Command{CMD_SELECT, 0, c.arg}); break; }
        pending_toggle_ ^= 1u << c.arg;
        if (params_[P_SWITCH] == 2 || !running_ || !playing_) ApplyToggles();
        break;
      case CMD_FOCUS:
        if (slot_ok) focus_ = c.arg;
        break;
      case CMD_SLOT_CLEAR:
        ++clears_;  // (the loader frees the slot's memory once it sees this)
        if (slot_ok) {
          slots_[c.arg].ready = false;
          for (Layer &ly : layers_) ly.st.Forget(slots_[c.arg].pcm);
        }
        break;
      case CMD_SLOT_READY:
        if (slot_ok && slots_[c.arg].frames >= 64 && slots_[c.arg].kf.count >= 2) {
          slots_[c.arg].ready = true;
          layers_[c.arg].Replan();
          // the first sample in plays; in layer mode every new one does
          if (Layered()) { on_ |= 1u << c.arg; focus_ = c.arg; }
          else if (!slots_[slot_].ready || c.arg == slot_) { slot_ = focus_ = c.arg; pending_slot_ = -1; }
        }
        break;
      case CMD_TRANSPORT:
        running_ = c.arg != 0;
        waiting_ = false;
        start_at_ = 0;
        trig_fresh_ = true;
        if (running_) ReplanAll();
        break;
      case CMD_SET_ON:
        on_ = (uint32_t)c.arg & ((1u << kSlots) - 1);
        pending_toggle_ = 0;
        for (int k = 0; k < kSlots; ++k)
          if ((on_ >> k) & 1) layers_[k].Replan();
        break;
      case CMD_WAIT_START:
        running_ = false;
        waiting_ = true;
        trig_fresh_ = true;
        break;
      case CMD_RESTART: Restart(); break;
      case CMD_REROLL: seed_ = Hash(seed_, 0x5eed); break;
      case CMD_REPEAT_HOLD: repeat_hold_ui_ = c.arg != 0; break;
      case CMD_CLEAR_LENGTH: trig_len_ = 0; break;
    }
  }

  void SetMods(const Mods &m) {
    mods_ = m;
    UpdateFilter();
    UpdateCrush();
    if (m.slot >= 0 && m.slot < kSlots && m.slot != cv_slot_) {
      cv_slot_ = m.slot;
      Apply(Command{CMD_SELECT, 0, m.slot});
    }
    if (m.slot < 0) cv_slot_ = -1;
  }

  // ---- triggers and clocks (frames are on the now() timeline)
  void OnLoopTrigger(double frame) {
    const double dt = frame - last_trig_;
    last_trig_ = frame;
    if (waiting_) StartNow();
    // the first trigger after a stop or a clock pause only marks the top:
    // the length (and tempo) it set before stands until a full loop is measured
    if (trig_fresh_) {
      trig_fresh_ = false;
    } else if (dt > 0.05 * sr_ && dt < 16.0 * sr_) {
      trig_dt_ = dt;
      trig_valid_ = true;
      if (Source() != TEMPO_TRIG) {
        // a clock gives the tempo: the gap sets the loop length
        const double beats = dt * bpm_ / (60.0 * sr_);
        trig_len_ = QuantiseLength(beats);
      }
    }
    Restart();
  }
  void OnRepeatGate(bool high) { repeat_hold_gate_ = high; }
  void OnNextSlot(int dir) {
    for (int i = 1; i <= kSlots; ++i) {
      const int s = (CurrentOrPending() + (dir < 0 ? kSlots - i : i)) % kSlots;
      if (slots_[s].ready) { Apply(Command{CMD_SELECT, 0, s}); return; }
    }
  }
  void OnRandomSlot() {
    const int s = (int)(Hash(seed_, (uint32_t)now_) % kSlots);
    if (slots_[s].ready) Apply(Command{CMD_SELECT, 0, s});
  }

  void OnMidiTick(double frame) {
    const bool restart = midi_.OnTick(frame);
    if (midi_.gap) { midi_.gap = false; trig_fresh_ = true; }
    if (restart && midi_start_) {
      // MIDI Start: back to the top on the downbeat, and play from there
      if (src_ != TEMPO_CLOCK) clock_origin_ = 0.0;
      if (start_at_) { running_ = true; start_at_ = 0; }
      Restart(0.0);
    }
    midi_start_ = false;
    if (waiting_) StartNow();
  }
  void OnMidiStart() {
    midi_.start_pending = true;
    midi_start_ = true;
    trig_fresh_ = true;
    if (params_[P_FOLLOW] || waiting_) {
      // starts on the first tick (the downbeat), or soon after if none comes
      waiting_ = false;
      start_at_ = now_ + (uint64_t)(0.1 * sr_);
    }
  }
  void OnMidiContinue() {
    trig_fresh_ = true;
    if (params_[P_FOLLOW] || waiting_) { waiting_ = false; running_ = true; }
  }
  void OnMidiStop() {
    trig_fresh_ = true;
    if (params_[P_FOLLOW]) { running_ = false; start_at_ = 0; }
  }
  void OnClockPulse(double frame) {
    pulse_.OnTick(frame);
    if (pulse_.gap) { pulse_.gap = false; trig_fresh_ = true; }
    if (waiting_) StartNow();
  }

  // ---- audio: int16 out (host tests), or float, full scale +/-1 (the codec on
  // main-dev: no 16-bit rounding after the effects)
  void Process(int16_t *out_l, int16_t *out_r, int n) {
    Run(n, [&](int i, float l, float r) {
      out_l[i] = Sat16((int32_t)lrintf(l));
      out_r[i] = Sat16((int32_t)lrintf(r));
    });
  }
  void Process(float *out_l, float *out_r, int n) {
    Run(n, [&](int i, float l, float r) {
      out_l[i] = l * (1.0f / 32768.0f);
      out_r[i] = r * (1.0f / 32768.0f);
    });
  }

  template <typename Store> void Run(int n, Store store) {
    if (start_at_ && now_ >= start_at_) {  // MIDI Start with no tick after it
      start_at_ = 0;
      running_ = true;
      Restart();
    }
    UpdateTempo(n);
    const double dbeat = bpm_ / (60.0 * sr_);
    const float vol = Clamp01((params_[P_VOLUME] + mods_.add[P_VOLUME]) * 0.001f);
    float lvl[kSlots];
    for (int k = 0; k < kSlots; ++k)
      lvl[k] = Clamp01((params_[P_LEVEL_A + k] + mods_.level_add[k]) * 0.001f) * slots_[k].gain;
    for (int i = 0; i < n; ++i) {
      const bool any = AnyAudible();
      const bool play = running_ && any;
      // a short fade in and out with the transport: keep playing while it fades
      if (play) run_gain_ = 1.0f;  // (the punch's own fade covers a start)
      else run_gain_ *= 0.995f;
      if (!play && run_gain_ < 1e-4f) run_gain_ = 0.0f;
      float l = 0, r = 0;
      if (any && (play || run_gain_ > 0.0f)) {
        Clock_();
        const double ahead = kPunchFade * dbeat;
        for (int k = 0; k < kSlots; ++k) {
          Layer &ly = layers_[k];
          const bool want = slots_[k].ready && Wanted(k);
          // each layer fades in and out over a punch fade
          if (want) ly.gain = ly.gain + layer_step_ > 1.0f ? 1.0f : ly.gain + layer_step_;
          else ly.gain = ly.gain - layer_step_ < 0.0f ? 0.0f : ly.gain - layer_step_;
          if (!slots_[k].ready) { ly.gain = 0; ly.Replan(); continue; }
          if (ly.gain <= 0.0f) { ly.Replan(); continue; }  // (silent: picks up where it should be)
          Sequence(k, ahead);
          float a, b;
          ly.st.Render(ly.grid, ly.grid_speed, ly.fence, a, b);
          const float g = lvl[k] * ly.gain;
          l += a * g;
          r += b * g;
        }
        beat_ += dbeat + beat_trim_;
      }
      playing_ = play;
      l *= vol * run_gain_;
      r *= vol * run_gain_;
      Effects(l, r);
      Limit(l, r);
      store(i, l, r);
    }
    now_ += n;
  }

  // ---- status, for the UI (single words: read without locking)
  uint64_t now() const { return now_; }
  uint32_t clears() const { return clears_; }      // slot clears done
  bool layered() const { return Layered(); }
  int slot() const { return focus_; }              // the one playing (switch) or last touched (layer)
  int pending_slot() const { return pending_slot_; }
  bool layer_on(int s) const { return Layered() ? (on_ >> s) & 1 : s == slot_; }
  bool toggle_pending(int s) const { return (pending_toggle_ >> s) & 1; }
  uint32_t on_mask() const { return on_; }         // layer mode: the slots that play
  bool running() const { return running_; }
  bool waiting() const { return waiting_ || start_at_; }  // stopped until a start comes
  bool playing() const { return playing_; }
  float bpm() const { return (float)bpm_; }
  TempoSrc tempo_source() const { return src_; }
  double beat() const { return beat_; }            // beats since the loop origin
  float trig_length() const { return (float)trig_len_; }
  // per slot (the focus slot by default)
  float loop_start(int s = -1) const { return (float)L(s).start; }  // beats into the sample
  float loop_length(int s = -1) const { return (float)L(s).len; }
  double head(int s = -1) const { return L(s).st.head(); }          // frames into the sample
  bool repeating(int s = -1) const { return L(s).rep_active; }
  bool reversed(int s = -1) const { return L(s).rev; }
  int step_in_loop(int s = -1) const { return L(s).step_in_loop; }
  int steps_per_loop(int s = -1) const { return L(s).steps_per_loop; }
  const Stretcher &stretcher(int s = -1) const { return L(s).st; }
  // counters for the CV outs: loop and slice starts of the focus slot, beats, bars
  uint32_t loops() const { return layers_[focus_].loops; }
  uint32_t steps() const { return layers_[focus_].steps; }
  uint32_t beats_count() const { return beat_count_; }
  uint32_t bars_count() const { return bar_count_; }
  float step_beats() const { return (float)SliceBeats(); }
  float envelope() const { return env_; }             // output level, 0..1
  float gain_reduction() const { return gr_db_; }     // compressor, dB
  bool limiting() const { return lim_gain_ < 0.999f; }
  int32_t param(int p) const { return params_[p]; }
  const Slot &slot_info(int s) const { return slots_[s]; }

  // Loop length a trigger gap of `beats` rounds to: 1/4 .. 64 beats, in powers
  // of two, nearest on a log scale
  static double QuantiseLength(double beats) {
    double best = 0.25;
    for (double q = 0.25; q <= 64.0; q *= 2.0)
      if (fabs(log2(beats / q)) < fabs(log2(beats / best))) best = q;
    return best;
  }

  static uint32_t Hash(uint32_t a, uint32_t b) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u + (a << 6) + (a >> 2));
    h ^= h >> 16; h *= 0x85EBCA6Bu;
    h ^= h >> 13; h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
  }
  static float Hash01(uint32_t a, uint32_t b) { return (Hash(a, b) >> 8) * (1.0f / 16777216.0f); }

private:
  // One slot's reader and sequencer
  struct Layer {
    Stretcher st;
    float gain = 0.0f;          // fades with mutes and switches
    // sequencer
    int64_t loop_key = -1;      // which pass of its loop (and of the cycle)
    int step = -1;              // slice in its loop
    int steps_per_loop = 1, step_in_loop = 0;
    double len = 4;             // its loop, beats
    double start = 0;           // window start, beats into the sample
    double src = 0;             // this slice's start in the sample, beats
    bool rev = false;
    uint32_t seed = 0;
    uint32_t loops = 0, steps = 0;
    // beat repeat
    bool rep_active = false;
    double rep_from = 0, rep_src = 0, rep_len = 0.25;
    double rep_begin = 0;       // where it started (rep_from moves when the size changes)
    int64_t rep_n = -1;
    // reader
    double grid = 0;            // unwrapped read position, frames
    float grid_speed = 1.0f;
    double last_target = 0;
    double fence = 0;
    bool punch = true;

    void Replan() { loop_key = -1; step = -1; rep_active = false; punch = true; }
  };

  Slot *slots_ = nullptr;
  float sr_ = kDefaultSampleRate;
  uint64_t now_ = 0;
  volatile uint32_t clears_ = 0;
  Layer layers_[kSlots];
  float layer_step_ = 1.0f / 48.0f;
  Mods mods_;
  int cv_slot_ = -1;

  int32_t params_[P_COUNT] = {
    800, 0, 0, 0, 0, 0, 0, 0,   // volume .. comp
    1,      // repeat 1/16
    0, 1,   // slices, reroll every loop
    1,      // 1/8 slices
    0, 0,   // switch on the bar, stretch
    64,     // grain
    4, 0,   // 4/4, whole sample
    TEMPO_AUTO, 0, 1, 4,
    1000, 1000, 1000, 1000,  // slot levels
    0       // switch mode
  };

  // transport and tempo
  bool running_ = true;
  bool playing_ = false;
  float run_gain_ = 0.0f;
  double bpm_ = 120.0;
  double beat_ = 0;          // beats since the loop origin
  double beat_trim_ = 0;     // per-frame correction toward the clock
  double clock_origin_ = 0;  // clock beat at the loop origin
  TempoSrc src_ = TEMPO_INTERNAL;
  Clock midi_, pulse_;
  bool midi_start_ = false;
  bool waiting_ = false;     // stopped until a MIDI Start, clock tick or loop trigger
  uint64_t start_at_ = 0;    // MIDI Start: play from here if no tick comes first
  double last_trig_ = -1e18, trig_dt_ = 0;
  bool trig_valid_ = false;
  bool trig_fresh_ = true;   // the next loop trigger only marks the top (no measure)
  double trig_len_ = 0;      // loop length from triggers (beats), 0 = none

  // slots
  int slot_ = 0;             // switch mode: the one playing
  int focus_ = 0;            // the one the screen follows
  int pending_slot_ = -1;
  uint32_t on_ = 1;          // layer mode: the ones playing
  uint32_t pending_toggle_ = 0;
  uint32_t seed_ = 0x1234567u;
  uint32_t beat_count_ = 0, bar_count_ = 0;
  int64_t beat_abs_ = -1;
  // beat repeat, held
  bool rep_hold_ = false;
  bool repeat_hold_ui_ = false, repeat_hold_gate_ = false;

  // output
  float flt_g_ = 0, flt_k_ = 1.4f;
  int flt_mode_ = 0;         // 0 off, 1 low pass, 2 high pass
  float s1l_ = 0, s2l_ = 0, s1r_ = 0, s2r_ = 0;
  float crush_step_ = 0;     // quantiser step, 0 = off
  float deci_inc_ = 1.0f, deci_ph_ = 1.0f, deci_l_ = 0, deci_r_ = 0;
  float comp_att_ = 0, comp_rel_ = 0, comp_env_db_ = -120.0f, gr_db_ = 0;
  float env_ = 0, env_coef_ = 0;
  float lim_gain_ = 1.0f, rel_ = 0;
  int32_t hold_frames_ = 0, hold_ = 0;
  int rel_count_ = 0;

  static float Clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }

  const Layer &L(int s) const { return layers_[s < 0 ? focus_ : s]; }
  bool Layered() const { return params_[P_LAYER] != 0; }
  bool Wanted(int k) const { return Layered() ? ((on_ >> k) & 1) : k == slot_; }
  bool AnyAudible() const {
    for (int k = 0; k < kSlots; ++k)
      if (slots_[k].ready && (Wanted(k) || layers_[k].gain > 0.0f)) return true;
    return false;
  }
  void ReplanAll() { for (Layer &ly : layers_) ly.Replan(); }

  int CurrentOrPending() const { return pending_slot_ >= 0 ? pending_slot_ : slot_; }

  void SetParam(int p, int32_t v) {
    if (p < 0 || p >= P_COUNT) return;
    params_[p] = v;
    switch (p) {
      case P_GRAIN: for (Layer &ly : layers_) ly.st.SetLeash(v); break;
      case P_REPITCH: for (Layer &ly : layers_) ly.st.SetRepitch(v != 0); break;
      case P_PPQN: pulse_.tpb = v < 1 ? 1 : v; pulse_.Reset(); break;
      case P_LENGTH: trig_len_ = 0; ReplanAll(); break;
      case P_FILTER: UpdateFilter(); break;
      case P_BITS: case P_RATE: UpdateCrush(); break;
      case P_SLICE: case P_SHUFFLE_MODE: ReplanAll(); break;
      case P_LAYER:
        // into layer mode: every loaded slot plays; back to switch mode: the focus slot
        if (v) {
          on_ = 0;
          for (int k = 0; k < kSlots; ++k)
            if (slots_[k].ready) { on_ |= 1u << k; if (k != slot_) layers_[k].Replan(); }
        } else if (slots_[focus_].ready) {
          slot_ = focus_;
        }
        pending_slot_ = -1;
        pending_toggle_ = 0;
        break;
      default: break;
    }
  }

  // ---- tempo
  TempoSrc Source() const {
    const double now = (double)now_;
    const int s = params_[P_TEMPO_SRC];
    if (s == TEMPO_MIDI || (s == TEMPO_AUTO && midi_.Live(now))) return TEMPO_MIDI;
    if (s == TEMPO_CLOCK || (s == TEMPO_AUTO && pulse_.Live(now))) return TEMPO_CLOCK;
    if (s == TEMPO_TRIG || (s == TEMPO_AUTO && trig_valid_ && now - last_trig_ < 3.0 * trig_dt_)) return TEMPO_TRIG;
    return TEMPO_INTERNAL;
  }

  // the slot the tempo follows when nothing else gives it
  int TempoSlot() const { return slots_[focus_].ready ? focus_ : slot_; }

  // The cycle every layer restarts on (beats), or 0 for none (layer mode,
  // whole samples, no trigger)
  double Cycle() const {
    if (trig_len_ > 0) return trig_len_;
    const int q = params_[P_LENGTH];
    if (q > 0) return q * 0.25;
    if (Layered()) return 0;
    return slots_[slot_].ready ? slots_[slot_].beats : 4.0;
  }

  void UpdateTempo(int n) {
    src_ = Source();
    beat_trim_ = 0;
    const Clock *clk = src_ == TEMPO_MIDI ? &midi_ : src_ == TEMPO_CLOCK ? &pulse_ : nullptr;
    if (clk && clk->locked) {
      bpm_ = clk->Bpm(sr_);
      // follow the clock's beat: nudge within a block, jump if far out
      const double e = clk->BeatPos((double)now_) - clock_origin_ - beat_;
      if (fabs(e) > 0.125) {
        beat_ += e;
        ReplanAll();  // a jump
      } else {
        beat_trim_ = e / n * 0.5;
      }
    } else if (src_ == TEMPO_TRIG && trig_dt_ > 0) {
      // the gap between triggers is the loop (or the focus sample, if whole)
      const double c = Cycle();
      const int t = TempoSlot();
      bpm_ = (c > 0 ? c : (slots_[t].ready ? slots_[t].beats : 4.0)) * 60.0 * sr_ / trig_dt_;
    } else if (src_ == TEMPO_INTERNAL) {
      const int b = params_[P_BPM];
      const int t = TempoSlot();
      bpm_ = b > 0 ? b * 0.1 : (slots_[t].ready ? slots_[t].bpm : 120.0);
    }
    if (bpm_ < 20.0) bpm_ = 20.0;
    if (bpm_ > 400.0) bpm_ = 400.0;
  }

  // the first start after CMD_WAIT_START
  void StartNow() {
    waiting_ = false;
    running_ = true;
    Restart();
  }

  // ---- loop and slices
  void Restart(double at_beat = -1.0) {
    const Clock *clk = src_ == TEMPO_MIDI ? &midi_ : src_ == TEMPO_CLOCK ? &pulse_ : nullptr;
    if (clk && clk->locked) clock_origin_ = at_beat >= 0 ? at_beat : clk->BeatPos((double)now_);
    beat_ = 0;
    beat_abs_ = -1;
    ReplanAll();
  }

  void SwitchNow() {
    if (pending_slot_ >= 0 && slots_[pending_slot_].ready) {
      slot_ = focus_ = pending_slot_;
      layers_[slot_].Replan();
    }
    pending_slot_ = -1;
  }

  void ApplyToggles() {
    for (int k = 0; k < kSlots; ++k) {
      if (!((pending_toggle_ >> k) & 1)) continue;
      on_ ^= 1u << k;
      if ((on_ >> k) & 1) layers_[k].Replan();
    }
    pending_toggle_ = 0;
  }

  double SliceBeats() const {
    static const double kSlice[] = {1.0, 0.5, 0.25};
    const int s = params_[P_SLICE];
    return kSlice[s < 0 ? 0 : s > 2 ? 2 : s];
  }

  int ModParam(int p, int lo, int hi) const {
    int v = params_[p] + mods_.add[p];
    return v < lo ? lo : v > hi ? hi : v;
  }

  double RepeatLen() const {
    static const double kDiv[] = {0.5, 0.25, 0.125, 0.0625};
    const int d = params_[P_REPEAT_DIV] + mods_.repeat_div_add;
    return kDiv[d < 0 ? 0 : d > 3 ? 3 : d];
  }

  // Once a frame, before the layers: beats, bars, and what waits for them
  // (slot switches, mutes), a punch lead early as in Sequence
  void Clock_() {
    const double b = beat_ + kPunchFade * bpm_ / (60.0 * sr_);
    const int64_t ba = (int64_t)floor(b + 1e-9);
    if (ba == beat_abs_) return;
    const int bpb = params_[P_BEATS_PER_BAR] > 0 ? params_[P_BEATS_PER_BAR] : 4;
    const bool bar = ba % bpb == 0;
    beat_abs_ = ba;
    ++beat_count_;
    if (bar) ++bar_count_;
    const bool now = params_[P_SWITCH] == 1 || ba % bpb == 0;
    if (now && pending_slot_ >= 0) SwitchNow();
    if (now && pending_toggle_) ApplyToggles();
  }

  // Where slot k's sample should be read now. Each slice (and each repeat)
  // starts with a new grain, seated a punch fade early so that it is at full
  // level exactly on the slice start: `ahead` is that lead, in beats.
  void Sequence(int k, double ahead) {
    Layer &ly = layers_[k];
    const Slot &s = slots_[k];
    const double step = SliceBeats();
    const double b = beat_ + ahead;

    // its loop: its own length, inside the cycle (switch mode: the cycle)
    const double cyc = Cycle();
    double len = Layered() ? (cyc > 0 && cyc < s.beats ? cyc : s.beats) : cyc;
    if (len < step) len = step;
    const int64_t ci = cyc > 0 ? (int64_t)floor(b / cyc + 1e-9) : 0;
    const double bc = b - ci * cyc;                 // beats into the cycle
    const int64_t lap = (int64_t)floor(bc / len + 1e-9);
    const double bl = bc - lap * len;               // beats into its loop
    const int64_t key = ci * 4096 + lap;
    const int i = (int)floor(bl / step + 1e-9);
    const int64_t g = (int64_t)floor(b / step + 1e-9);  // the shared slice grid
    bool jump = ly.punch;
    ly.punch = false;

    if (key != ly.loop_key || i != ly.step) {
      if (key != ly.loop_key) {
        ly.loop_key = key;
        ++ly.loops;
        ly.seed = params_[P_REROLL] ? Hash(seed_, (uint32_t)key) : seed_;
      }
      ly.len = len;
      ly.steps_per_loop = (int)(len / step + 0.5) > 0 ? (int)(len / step + 0.5) : 1;
      // window mode: the knob picks where in the sample the loop sits (whole beats)
      const double room = s.beats - len;
      const int shuffle = ModParam(P_SHUFFLE, 0, 1000);
      ly.start = (params_[P_SHUFFLE_MODE] == 1 && room > 0) ? floor(room * shuffle * 0.001 + 0.5) : 0.0;
      ly.step = i;
      ly.step_in_loop = i;
      ++ly.steps;
      ly.src = SliceSource(k, i);
      // reverse and repeat are decided on the shared grid, so layers move together
      const int rev = ModParam(P_REVERSE, 0, 1000);
      ly.rev = rev > 0 && Hash01(seed_ ^ 0xA5A5u, (uint32_t)g) * 1000.0f < rev;
      if (!rep_hold_) {
        const double gb = g * step;
        if (fabs(gb - floor(gb + 1e-9)) < 1e-6) {  // on the beat
          const int ch = ModParam(P_REPEAT, 0, 1000);
          ly.rep_active = false;
          if (ch > 0 && Hash01(seed_ ^ 0x5A5Au, (uint32_t)(g * 7)) * 1000.0f < ch)
            StartRepeat(ly, b - bl + i * step, k);
        } else if (ly.rep_active && b - ly.rep_begin >= 1.0 - 1e-9) {
          ly.rep_active = false;
        }
      }
      jump = true;
    }

    // beat repeat held (gate / left push): from the next repeat boundary
    const bool hold = repeat_hold_ui_ || repeat_hold_gate_;
    if (hold && !rep_hold_) rep_hold_ = true;
    if (!hold && rep_hold_) {
      rep_hold_ = false;
      for (Layer &o : layers_) if (o.rep_active) { o.rep_active = false; o.punch = true; }
      jump = true;
    }
    if (rep_hold_ && !ly.rep_active) {
      const double rl = RepeatLen();
      StartRepeat(ly, ceil(b / rl - 1e-9) * rl, k);
    }

    double pos_beats, left;  // left: beats of the source to the end of this slice
    int dir = 1;
    if (ly.rep_active && b >= ly.rep_from) {
      int64_t n = (int64_t)floor((b - ly.rep_from) / ly.rep_len + 1e-9);
      if (n != ly.rep_n) {
        // a new repetition: take up a changed size (CV, the LFO) from here
        const double nl = RepeatLen();
        if (n > 0 && fabs(nl - ly.rep_len) > 1e-9) {
          ly.rep_from += n * ly.rep_len;
          ly.rep_len = nl;
          n = 0;
        }
        ly.rep_n = n;
        jump = true;
      }
      const double o = beat_ - ly.rep_from - n * ly.rep_len;
      pos_beats = ly.rep_src + o;
      left = ly.rep_len - o;
    } else {
      const double o = (bl - ahead) - i * step;  // (from -ahead, just before the slice)
      if (ly.rev) { pos_beats = ly.src + step - o; dir = -1; }
      else pos_beats = ly.src + o;
      left = step - o;
    }

    const double fpb = s.fpb();
    const double flen = s.frames;
    double target = fmod(pos_beats * fpb, flen);
    if (target < 0) target += flen;
    const float speed = (float)((bpm_ / (60.0 * sr_)) * fpb) * dir;
    ly.grid_speed = speed;

    // continuous unless the position jumped (wrap-aware)
    double d = target - ly.last_target;
    if (d > flen * 0.5) d -= flen;
    if (d < -flen * 0.5) d += flen;
    ly.last_target = target;
    if (!jump && fabs(d - speed) > 4.0 + fabs(speed) * 2.0) jump = true;
    if (jump) {
      ly.grid = target;
      ly.st.Punch(s.source(), target, dir);
    } else {
      ly.grid += d;
    }
    ly.fence = ly.grid + dir * left * fpb;
  }

  // Start a layer repeating the material at beat `from` (on the beat_ timeline)
  void StartRepeat(Layer &ly, double from, int k) {
    ly.rep_len = RepeatLen();
    ly.rep_from = ly.rep_begin = from;
    ly.rep_n = -1;
    // what this layer plays at `from` (forwards)
    const double step = SliceBeats();
    const double cyc = Cycle();
    const int64_t ci = cyc > 0 ? (int64_t)floor(from / cyc + 1e-9) : 0;
    const double bc = from - ci * cyc;
    const double bl = bc - floor(bc / ly.len + 1e-9) * ly.len;
    const int i = (int)floor(bl / step + 1e-9);
    ly.rep_src = (i == ly.step ? ly.src : SliceSource(k, i)) + (bl - i * step);
    ly.rep_active = true;
  }

  // The slice of slot k's sample that loop slice i plays (beats into the sample)
  double SliceSource(int k, int i) const {
    const Layer &ly = layers_[k];
    const Slot &s = slots_[k];
    const double step = SliceBeats();
    const int total = (int)(s.beats / step + 0.5) > 0 ? (int)(s.beats / step + 0.5) : 1;
    int64_t j;
    if (params_[P_SHUFFLE_MODE] == 1) {
      j = (int64_t)floor(ly.start / step + 0.5) + i;
    } else {
      j = i;
      const int shuffle = ModParam(P_SHUFFLE, 0, 1000);
      if (Hash01(ly.seed, (uint32_t)i * 3u + 1u) * 1000.0f < shuffle)
        j = Hash(ly.seed, (uint32_t)i * 3u + 2u) % (uint32_t)total;
    }
    j %= total;
    return j * step;
  }

  // ---- output
  void UpdateFilter() {
    const int f = params_[P_FILTER] + mods_.add[P_FILTER];
    const int a = f < 0 ? -f : f;
    if (a < 20) { flt_mode_ = 0; return; }
    const float x = (a > 1000 ? 1000 : a) * 0.001f;
    float fc;
    if (f < 0) { flt_mode_ = 1; fc = 18000.0f * powf(80.0f / 18000.0f, x); }   // low pass: down to 80 Hz
    else { flt_mode_ = 2; fc = 20.0f * powf(6000.0f / 20.0f, x); }             // high pass: up to 6 kHz
    flt_g_ = tanf(3.14159265f * fc / sr_);
    flt_k_ = 1.2f;  // a little resonance
  }

  void UpdateCrush() {
    const int b = params_[P_BITS] + mods_.add[P_BITS];
    if (b <= 0) crush_step_ = 0;
    else {
      const float bits = 16.0f - 13.0f * Clamp01(b * 0.001f);  // 16 .. 3 bits
      crush_step_ = 65536.0f / powf(2.0f, bits);
    }
    const int rt = params_[P_RATE] + mods_.add[P_RATE];
    deci_inc_ = rt <= 0 ? 1.0f : powf(1.0f / 32.0f, Clamp01(rt * 0.001f));  // hold up to 32 frames
  }

  inline void Svf(float x, float &s1, float &s2, float &y) const {
    // TPT state variable filter (Zavalishin)
    const float g = flt_g_, k = flt_k_;
    const float hp = (x - (2.0f * 0.5f * k + g) * s1 - s2) / (1.0f + g * (g + k));
    const float bp = g * hp + s1;
    s1 = g * hp + bp;
    const float lp = g * bp + s2;
    s2 = g * bp + lp;
    y = flt_mode_ == 1 ? lp : hp;
  }

  void Effects(float &l, float &r) {
    if (flt_mode_) {
      Svf(l, s1l_, s2l_, l);
      Svf(r, s1r_, s2r_, r);
    }
    if (deci_inc_ < 1.0f) {
      deci_ph_ += deci_inc_;
      if (deci_ph_ >= 1.0f) { deci_ph_ -= 1.0f; deci_l_ = l; deci_r_ = r; }
      l = deci_l_;
      r = deci_r_;
    }
    if (crush_step_ > 0) {
      l = floorf(l / crush_step_ + 0.5f) * crush_step_;
      r = floorf(r / crush_step_ + 0.5f) * crush_step_;
    }
    // compressor: stereo-linked, peak detector in dB, 4:1, auto make-up
    const int c = ModParam(P_COMP, 0, 1000);
    if (c > 0) {
      const float amt = c * 0.001f;
      const float thr = -30.0f * amt;              // dBFS
      const float al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
      const float pk = (al > ar ? al : ar) * (1.0f / 32768.0f);
      const float db = pk > 1e-6f ? 20.0f * log10f(pk) : -120.0f;
      const float coef = db > comp_env_db_ ? comp_att_ : comp_rel_;
      comp_env_db_ = db + (comp_env_db_ - db) * coef;
      const float over = comp_env_db_ - thr;
      gr_db_ = over > 0 ? over * (1.0f - 1.0f / 4.0f) : 0.0f;
      const float makeup = -thr * 0.5f * (1.0f - 1.0f / 4.0f);
      const float g = powf(10.0f, (makeup - gr_db_) * 0.05f);
      l *= g;
      r *= g;
    } else {
      gr_db_ = 0;
    }
    const float a = (l < 0 ? -l : l) + (r < 0 ? -r : r);
    env_ = a * (0.5f / 32768.0f) + (env_ - a * (0.5f / 32768.0f)) * env_coef_;
  }

  // Output limiter: instant attack, hold, release; exact when nothing is over
  void Limit(float &l, float &r) {
    constexpr float kCeil = 32000.0f;
    const float al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
    const float pk = al > ar ? al : ar;
    if (pk * lim_gain_ > kCeil) {
      lim_gain_ = kCeil / pk;
      hold_ = hold_frames_;
    } else if (hold_ > 0) {
      --hold_;
    } else if (lim_gain_ < 1.0f) {
      if (++rel_count_ >= 4) {
        rel_count_ = 0;
        lim_gain_ = 1.0f - (1.0f - lim_gain_) * rel_;
        if (lim_gain_ > 0.99999f) lim_gain_ = 1.0f;
        if (pk * lim_gain_ > kCeil) lim_gain_ = kCeil / pk;
      }
    }
    if (lim_gain_ < 1.0f) {
      l *= lim_gain_;
      r *= lim_gain_;
    }
  }
};

}  // namespace breaks
