// TapeEngine: the audio core of the Tape looper.
//
// Plain C++ with no Teensy dependencies, so it can be unit tested on a
// desktop (see software/test/tape). Everything in here runs in the audio
// thread: the firmware wraps it in an AudioStream (AudioTapeDeck.h) and feeds
// it commands and MIDI clock events from the UI and core ISR.
//
// Model
// -----
// `now_` counts every frame processed. The transport moves each track's
// position while it runs. Each track is a stereo loop stored in its own region
// of PSRAM.
//
// Timing has two modes:
//  * MIDI clock locked: actions (record / stop / overdub) are quantised to the
//    clock grid (beat, bar, 2 or 4 bars). Loops are whole grid units long and
//    are pulled back into phase with the clock if they drift.
//  * Free: by default every loop is exactly as long as you recorded it, and
//    actions happen the moment you press. With "fit" lengths, the first loop
//    sets the master length, later loops are rounded to whole multiples of it
//    and, with quantise on, actions wait for the master loop to come round.
// Trigger inputs act immediately unless trigger quantise is on.
//
// Reverse, by default, stays in time: the tape itself keeps moving forward
// underneath and only the playback head runs backwards (gliding through zero
// with the motor), so going forward again lands back where the loop would have
// been. Overdubs made while reversed are written where you hear them. In
// "free" reverse mode the whole tape runs backwards instead, as on a real
// machine, and the loops drift.
//
// Reset brings everything back in line after varispeed has pulled loops
// apart: every playing loop jumps (crossfaded) either to its own start, or to
// where it would be "as played" relative to the first loop recorded. It fires
// from a CV input, every N bars of MIDI clock, and on MIDI Start.
// Either way, pressing slightly *after* a boundary (within the grace window)
// counts as on it: the audio since the boundary comes from a pre-roll buffer.
//
// Per-track cycle (Z on the selected track, or that track's trigger input):
//   EMPTY -> RECORDING -> PLAYING <-> OVERDUBBING
// RECORDING may pass through CLOSING when a free loop is rounded *up* to the
// next multiple of the master length.
//
// Varispeed: one motor drives every track, like a multitrack tape machine.
// Heads sit at fractional positions (32.32 fixed point); playback uses 4-point
// Hermite interpolation and recording/overdubbing write through the moving
// head with linear interpolation, so recording slowly and playing back at
// normal speed raises the pitch, as on tape. The motor glides to new speeds
// (inertia), passes through zero when reversing, and level drops as the tape
// slows to a stop. Clock-synced loops are pulled back into time, with a short
// crossfade, once the speed is back at exactly 1x.
//
// Tape character: wow and flutter move the *playback* head a little around
// the true tape position; per-track modifiers (Scramble, Stutter) move it
// further. The true position, which sync, quantise and overdubs use, is left
// alone. Any jump in where the playback head reads is crossfaded. Overdubs
// decay older layers (feedback), can dull them a little each pass
// (generation loss) and saturate softly instead of clipping. The output has
// a tone (lowpass) control, drive, hiss and random dropouts.
//
// Undo (one level, plus redo) covers the last overdub, new loop or clear:
//  * Overdub: before a chunk of the loop is first written, its old contents
//    are copied to the undo region (copy-on-write, tracked in a bitmap).
//    Undo swaps those chunks back a few per block; until a chunk is swapped,
//    playback reads it from the undo region, so the change is instant.
//    Redo swaps them again.
//  * New loop / clear: the track is hidden rather than erased. It keeps
//    running silently in phase, so redo brings it straight back.

#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

namespace tape {

static constexpr int kTracks = 4;
static constexpr int32_t kUnity = 32768;      // Q15 gain 1.0
static constexpr int32_t kRampStep = 512;     // Q15 per frame: 64-frame ramps
static constexpr uint32_t kSeamFade = 128;    // frames faded at each new loop's tail

static inline int16_t Sat16(int32_t x) {
  return x > 32767 ? 32767 : (x < -32768 ? -32768 : (int16_t)x);
}

// Soft knee above 0.75 full scale, so stacked overdubs saturate, not clip
static inline int16_t SoftLimit(int32_t x) {
  constexpr int32_t kKnee = 24576;
  const int32_t a = x < 0 ? -x : x;
  if (a <= kKnee) return (int16_t)x;
  const float over = (a - kKnee) * (1.0f / 8192.0f);
  int32_t y = kKnee + (int32_t)(8191.0f * over / (1.0f + over));
  if (y > 32767) y = 32767;
  return (int16_t)(x < 0 ? -y : y);
}

static inline int32_t Ramp(int32_t value, int32_t target) {
  if (value < target) return (target - value > kRampStep) ? value + kRampStep : target;
  if (value > target) return (value - target > kRampStep) ? value - kRampStep : target;
  return value;
}

enum TrackState : uint8_t {
  TRACK_EMPTY,
  TRACK_RECORDING,  // first pass, length not known yet
  TRACK_CLOSING,    // first pass, recording on to a rounded-up length
  TRACK_PLAYING,
  TRACK_OVERDUBBING,
};

enum Quantize : uint8_t { Q_OFF, Q_BEAT, Q_BAR, Q_2BARS, Q_4BARS, Q_COUNT };

// Per-track playback modifiers
enum TrackMod : uint8_t { MOD_NONE, MOD_SCRAMBLE, MOD_STUTTER, MOD_COUNT };
static constexpr int kSlices = 8;  // Scramble cuts the loop into this many

// Global tape effects, CMD_FX (track field = which), arg 0..1000
enum TapeFx : uint8_t {
  FX_WOW, FX_FLUTTER, FX_DRIVE, FX_TONE, FX_HISS, FX_DROPOUTS,
  FX_FEEDBACK, FX_GENLOSS, FX_BITS, FX_RATE, FX_COUNT
};

static constexpr int kStutterMaxShift = 6;  // windows of 1/2 .. 1/64 of the loop

// Modulation from CV, applied at the start of each block (see SetMods)
struct Mods {
  float speed_mul = 1.0f;                 // global speed multiplier
  int32_t fx_add[FX_COUNT] = {};          // added to each tape effect (0..1000 scale)
  int32_t level_add[kTracks] = {};        // added to track levels (Q15)
  float track_speed_mul[kTracks] = {1.0f, 1.0f, 1.0f, 1.0f};
  float stutter_pos_add[kTracks] = {};    // added to stutter position, in whole windows
  int32_t chance_add[kTracks] = {};       // added to scramble chance (Q15)
  int8_t mute[kTracks] = {};              // from a CV gate: 1 = mute, -1 = unmute, 0 = leave
};

struct Track {
  int16_t *buf = nullptr;  // interleaved L/R
  uint32_t capacity = 0;   // frames available
  uint32_t length = 0;     // loop length in frames (0 while recording)
  uint32_t pos = 0;        // current frame within the loop / recording
  uint32_t frac = 0;       // fractional part of the head position (Q32)
  uint32_t target = 0;     // CLOSING: length to stop at
  TrackState state = TRACK_EMPTY;
  bool muted = false;
  bool hidden = false;     // cleared or undone, but kept for redo
  int32_t level = kUnity;  // playback level, Q15
  int32_t play_gain = 0;   // ramped playback gain, Q15
  int32_t rec_gain = 0;    // ramped input gain while writing, Q15

  // clock sync: the loop started on clock tick `start_tick`; sync_offset
  // shifts where the clock says it should be (set by a reset)
  bool synced = false;
  int32_t start_tick = 0;
  int64_t sync_offset = 0;

  int64_t rec_start = 0;   // engine frame when recording began (for "as played" resets)

  // quantised action waiting for a boundary
  bool armed = false;
  bool arm_clock = false;  // waiting on the clock grid (else: master loop wrap)
  int64_t fire_frame = 0;  // clock: frame of the boundary
  int32_t fire_tick = 0;   // clock: boundary tick
  int8_t wrap_ref = 0;     // free: track whose loop wrap we wait for
  uint32_t wrap_last = 0;  // free: its master-loop position last frame

  // crossfade from an old head position after a jump
  int64_t xf_ph = 0;
  int32_t xf_n = 0;

  // playback head (true position + modifier + wow), for jump detection
  int64_t prev_rp = 0;
  bool rp_valid = false;

  // modifier
  TrackMod mod = MOD_NONE;
  int32_t mod_amt = kUnity / 2;  // Scramble chance, Q15
  int64_t read_off = 0;          // Scramble: offset of the current slice
  int32_t last_slice = -1;
  int64_t anchor = 0;            // Stutter: window start (-1: choose next frame)
  int8_t stutter_shift = 4;      // Stutter window = loop >> shift (1/2 .. 1/64)
  int8_t stutter_pos = -1;       // which window, or -1: the one playing when engaged
  int8_t auto_pos = 0;           // the window "auto" picked

  // own speed, multiplied with the global motor (sign = direction)
  float speed = 1.0f;            // set on the track page
  float speed_eff = 1.0f;        // x CV

  // in-time reverse: playback head direction (glides -1..1) and how far the
  // playback head has moved away from the tape position
  float dir = 1.0f;
  int64_t rev_off = 0;

  // overdub: generation-loss filter state
  int32_t lp[2] = {0, 0};
  bool dub_active = false;

  // for CV outs: playback envelope (Q15) and a count of loop wraps
  int32_t env = 0;
  int32_t block_peak = 0;
  uint32_t wraps = 0;

  bool has_audio() const { return state == TRACK_PLAYING || state == TRACK_OVERDUBBING; }
  bool visible() const { return state != TRACK_EMPTY && !hidden; }  // not "empty" to the player
  bool writing() const {
    return state == TRACK_RECORDING || state == TRACK_CLOSING || state == TRACK_OVERDUBBING;
  }
};

// Follows MIDI clock (24 ticks per quarter note). Tick times are estimated in
// frames; tempo is smoothed and the tick grid is phase-locked to them.
struct Clock {
  bool locked = false;       // tempo known
  bool start_pending = false;
  double period = 0;         // frames per tick
  double grid = 0;           // frame of tick `tick` (smoothed)
  double last_obs = 0;       // frame of the last tick as observed
  int32_t tick = 0;          // ticks since MIDI Start (or since we joined)
  int32_t seen = 0;
  int32_t n_avg = 0;
  double held = 0;           // tempo kept through a pause (frames per tick), 0 = none
  int32_t held_ok = 0;       // ticks since the pause that matched it

  static constexpr int kLockTicks = 12;

  void Reset() { *this = Clock(); }
  // the clock went quiet: free timing, but remember the tempo for its return
  void Pause() { const double p = locked ? period : held; Reset(); held = p; }

  // returns true when the tick grid was reset by a MIDI Start
  bool OnTick(double f) {
    const double dt = f - last_obs;
    const bool have_dt = seen > 0 && dt > 0;
    last_obs = f;
    ++seen;
    if (have_dt) {
      if (held > 0) {
        // back from a pause: two ticks at the old tempo and it's locked again
        if (fabs(dt - held) < 0.03 * held) {
          if (++held_ok >= 2) { period = held; locked = true; held = 0; }
        } else {
          held = 0;  // a new tempo: learn it
          n_avg = 1;
          period = dt;
        }
      } else if (locked && dt > 4.0 * period) {
        // a short pause (a stopped sequencer), not a tick: keep the tempo
      } else if (!locked) {
        ++n_avg;
        period = (n_avg == 1) ? dt : period + (dt - period) / n_avg;
        if (n_avg >= kLockTicks) locked = true;
      } else if (dt > 2.5 * period || dt < 0.4 * period) {
        // tempo jump: re-learn it
        locked = false;
        n_avg = 1;
        period = dt;
      } else {
        period += (dt - period) / 48.0;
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

  double TickPos(int64_t frame) const { return tick + ((double)frame - grid) / period; }
  double FrameOf(double t) const { return grid + (t - tick) * period; }
  float Bpm(uint32_t sample_rate) const {
    return period > 0 ? (float)(60.0 * sample_rate / (period * 24.0)) : 0.0f;
  }
};

// Commands sent from the UI. Applied at the start of an audio block.
enum CommandType : uint8_t {
  CMD_ACTION,       // advance the track's record/play cycle (quantised)
  CMD_CLEAR,        // erase a track
  CMD_MUTE,         // arg: 0/1
  CMD_LEVEL,        // arg: Q15 level
  CMD_TRANSPORT,    // arg: 0 = stop, 1 = play
  CMD_MONITOR,      // arg: 0/1 input monitoring
  CMD_QUANTIZE,     // arg: Quantize
  CMD_BEATS,        // arg: beats per bar
  CMD_FOLLOW,       // arg: 0/1 follow MIDI start/stop
  CMD_UNDO,         // undo the last change, or redo it if already undone
  CMD_SPEED,        // arg: speed x 1000, negative = reverse
  CMD_MOTOR,        // arg: motor slew in speed units per second x 1000 (0 = instant)
  CMD_FX,           // track = TapeFx, arg 0..1000
  CMD_MOD,          // arg: TrackMod
  CMD_MOD_AMOUNT,   // arg 0..1000
  CMD_LOCK,         // arg 0/1: while locked, record/play actions are ignored
  CMD_RESET_ALL,    // erase every track at once and forget undo (before a load)
  CMD_LOADED,       // a track's buffer has been filled: arg = length in frames
  CMD_FIT_LENGTH,   // arg 0/1: free loops are rounded to the first loop (else own length)
  CMD_TRIG_QUANTIZE,// arg 0/1: trigger inputs wait for the grid too (else immediate)
  CMD_TRACK_SPEED,  // arg: track speed x 1000, negative = reverse
  CMD_STUTTER_DIV,  // arg: 1..6 = window of 1/2 .. 1/64
  CMD_STUTTER_POS,  // arg: window index, or -1 = auto
  CMD_RESET_LOOPS,  // jump every playing loop back (see reset mode)
  CMD_RESET_MODE,   // arg: RESET_TO_TOP / RESET_AS_PLAYED
  CMD_RESTART_BARS, // arg: 0 = off, else reset every this many bars of MIDI clock
  CMD_REVERSE_MODE, // arg: 1 = reverse stays in time (default), 0 = free (tape runs backwards)
};

enum ResetMode : uint8_t { RESET_TO_TOP, RESET_AS_PLAYED };

enum UndoKind : uint8_t { UNDO_NONE, UNDO_OVERDUB, UNDO_RECORD, UNDO_CLEAR };

static constexpr int64_t kOne = 1ll << 32;     // 1.0 in head-position units
static constexpr int32_t kXfadeFrames = 64;
static constexpr float kMaxSpeed = 4.0f;

// 4-point, 3rd-order Hermite interpolation; x in [0, 1)
static inline int32_t Hermite(int32_t ym1, int32_t y0, int32_t y1, int32_t y2, float x) {
  const float c1 = 0.5f * (y1 - ym1);
  const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
  const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
  return (int32_t)lrintf(((c3 * x + c2) * x + c1) * x + y0);
}

static constexpr uint32_t kChunk = 16;          // frames per copy-on-write chunk
static constexpr uint32_t kSwapChunksPerBlock = 128;  // ~8 KB each way per block

struct Command {
  CommandType type;
  uint8_t track;
  int32_t arg;
};

class TapeEngine {
public:
  // Words of bitmap needed for undo with `frames_per_track`
  static uint32_t UndoBitmapWords(uint32_t frames_per_track) {
    return (frames_per_track / kChunk + 1 + 31) / 32;
  }

  // `mem`: kTracks + 1 regions of `frames_per_track` stereo frames (the last
  // one is the undo region; pass undo_bitmap = nullptr to disable undo).
  // `preroll`: stereo ring of `preroll_frames` for late (grace) presses.
  void Init(int16_t *mem, uint32_t frames_per_track,
            int16_t *preroll = nullptr, uint32_t preroll_frames = 0,
            uint32_t sample_rate = 48000, uint32_t *undo_bitmap = nullptr) {
    sample_rate_ = sample_rate;
    grace_frames_ = sample_rate * 15 / 100;  // 150 ms
    for (int i = 0; i < kTracks; ++i) {
      tracks_[i] = Track();
      tracks_[i].buf = mem ? mem + (size_t)i * frames_per_track * 2 : nullptr;
      tracks_[i].capacity = mem ? frames_per_track : 0;
    }
    preroll_ = preroll;
    preroll_len_ = preroll ? preroll_frames : 0;
    preroll_w_ = 0;
    if (preroll_) memset(preroll_, 0, (size_t)preroll_len_ * 4);
    undo_ = UndoRecord();
    undo_buf_ = (mem && undo_bitmap) ? mem + (size_t)kTracks * frames_per_track * 2 : nullptr;
    undo_bits_ = undo_bitmap;
    undo_words_ = undo_bitmap ? UndoBitmapWords(frames_per_track) : 0;
    if (undo_bits_) memset(undo_bits_, 0, undo_words_ * 4);
    master_length_ = 0;
    now_ = 0;
    running_ = true;
    speed_ = speed_set_ = 1.0f;
    out_gain_ = kUnity;
    prev_il_ = prev_ir_ = 0;
    monitor_ = true;
    clock_.Reset();
  }

  void Apply(const Command &c) {
    if (c.type == CMD_FX) {
      SetFx(c.track, c.arg);
      return;
    }
    if (c.type == CMD_LOCK) {
      locked_ = c.arg != 0;
      return;
    }
    if (c.type == CMD_RESET_ALL) {
      undo_ = UndoRecord();
      for (int k = 0; k < kTracks; ++k) Erase(k);
      master_length_ = 0;
      return;
    }
    if (c.track >= kTracks) return;
    Track &tr = tracks_[c.track];
    switch (c.type) {
      case CMD_ACTION: Request(c.track, c.arg != 0); break;
      case CMD_FIT_LENGTH: fit_length_ = c.arg != 0; break;
      case CMD_TRIG_QUANTIZE: trig_quantize_ = c.arg != 0; break;
      case CMD_TRACK_SPEED: {
        const float v = c.arg / 1000.0f;
        tr.speed = v > kMaxSpeed ? kMaxSpeed : (v < -kMaxSpeed ? -kMaxSpeed : v);
        UpdateTrackSpeed(c.track);
        break;
      }
      case CMD_RESET_LOOPS: ResetLoops(0); break;
      case CMD_REVERSE_MODE:
        rev_locked_ = c.arg != 0;
        for (int i = 0; i < kTracks; ++i) {
          tracks_[i].rev_off = 0;
          tracks_[i].dir = 1.0f;
        }
        dir_ = 1.0f;
        break;
      case CMD_RESET_MODE: reset_mode_ = c.arg ? RESET_AS_PLAYED : RESET_TO_TOP; break;
      case CMD_RESTART_BARS:
        restart_bars_ = c.arg < 0 ? 0 : (c.arg > 64 ? 64 : c.arg);
        restart_valid_ = false;
        break;
      case CMD_STUTTER_DIV:
        tr.stutter_shift = (int8_t)(c.arg < 1 ? 1 : (c.arg > kStutterMaxShift ? kStutterMaxShift : c.arg));
        tr.anchor = -1;
        break;
      case CMD_STUTTER_POS:
        tr.stutter_pos = (int8_t)(c.arg < -1 ? -1 : (c.arg > 63 ? 63 : c.arg));
        tr.anchor = -1;
        break;
      case CMD_CLEAR: Clear(c.track); break;
      case CMD_MUTE: tr.muted = c.arg != 0; break;
      case CMD_LEVEL: tr.level = c.arg < 0 ? 0 : (c.arg > kUnity ? kUnity : c.arg); break;
      case CMD_TRANSPORT: running_ = c.arg != 0; break;
      case CMD_MONITOR: monitor_ = c.arg != 0; break;
      case CMD_QUANTIZE: quantize_ = (Quantize)(c.arg >= 0 && c.arg < Q_COUNT ? c.arg : Q_OFF); break;
      case CMD_BEATS:
        beats_per_bar_ = c.arg < 1 ? 1 : (c.arg > 16 ? 16 : c.arg);
        restart_valid_ = false;
        break;
      case CMD_FOLLOW: follow_transport_ = c.arg != 0; break;
      case CMD_UNDO: Undo(); break;
      case CMD_SPEED: {
        float v = c.arg / 1000.0f;
        speed_set_ = v > kMaxSpeed ? kMaxSpeed : (v < -kMaxSpeed ? -kMaxSpeed : v);
        break;
      }
      case CMD_MOTOR: motor_slew_ = c.arg <= 0 ? 0.0f : (c.arg / 1000.0f) / sample_rate_; break;
      case CMD_FX: break;
      case CMD_MOD:
        tr.mod = (TrackMod)(c.arg >= 0 && c.arg < MOD_COUNT ? c.arg : MOD_NONE);
        tr.last_slice = -1;
        tr.read_off = 0;
        tr.anchor = -1;  // set on the next frame
        break;
      case CMD_LOADED: {
        if (tr.state != TRACK_EMPTY || c.arg <= 0 || (uint32_t)c.arg > tr.capacity) break;
        tr.state = TRACK_PLAYING;
        tr.length = (uint32_t)c.arg;
        tr.pos = 0;
        tr.frac = 0;
        tr.synced = false;
        tr.rp_valid = false;
        tr.anchor = -1;
        tr.last_slice = -1;
        tr.rev_off = 0;
        tr.rec_start = now_;  // loaded together: "as played" = all at the top
        if (!master_length_) master_length_ = tr.length;
        break;
      }
      case CMD_LOCK: case CMD_RESET_ALL: break;
      case CMD_MOD_AMOUNT:  // Scramble chance
        tr.mod_amt = (c.arg < 0 ? 0 : (c.arg > 1000 ? 1000 : c.arg)) * kUnity / 1000;
        break;
    }
  }

  // ---- CV modulation, set at block start (from the core ISR's readings).
  // speed_mul multiplies the set speed; fx_add is added to each tape effect
  // (0..1000 scale); level_add is added to each track's level (Q15).
  void SetMods(const Mods &m) {
    speed_mul_ = m.speed_mul;
    for (int i = 0; i < FX_COUNT; ++i) {
      if (m.fx_add[i] != fx_mod_[i]) {
        fx_mod_[i] = m.fx_add[i];
        RecalcFx(i);
      }
    }
    for (int k = 0; k < kTracks; ++k) {
      mute_force_[k] = m.mute[k];
      level_mod_[k] = m.level_add[k];
      chance_mod_[k] = m.chance_add[k];
      Track &tr = tracks_[k];
      if (m.track_speed_mul[k] != track_speed_cv_[k]) {
        track_speed_cv_[k] = m.track_speed_mul[k];
        UpdateTrackSpeed(k);
      }
      // stutter scrub: whole windows, wrapped into range
      const int n = 1 << tr.stutter_shift;
      const int base = tr.stutter_pos >= 0 ? tr.stutter_pos % n : tr.auto_pos % n;
      int idx = (base + (int)lroundf(m.stutter_pos_add[k] * n)) % n;
      if (idx < 0) idx += n;
      if (idx != stutter_idx_[k]) {
        stutter_idx_[k] = idx;
        if (tr.mod == MOD_STUTTER && tr.anchor >= 0 && tr.length) {
          tr.anchor = (((int64_t)tr.length << 32) >> tr.stutter_shift) * idx;
        }
      }
    }
  }

  // ---- MIDI clock, at block start. `frame` is the estimated frame (on the
  // now_ timeline) at which the message arrived; usually slightly in the past.
  void OnClockTick(double frame) {
    const double old_pos = (clock_.seen && clock_.period > 0) ? clock_.TickPos((int64_t)frame) : 0.0;
    const bool fresh = clock_.seen == 0;  // the first tick after a pause (or ever)
    const bool restart = clock_.OnTick(frame);
    if (fresh && !restart) {
      // back without a Start: the old tick grid is gone
      for (int k = 0; k < kTracks; ++k) tracks_[k].synced = false;
    }
    if (restart) {
      // MIDI Start: the grid restarts at this tick. Playing loops go back to
      // the top; anything recording or armed keeps its place in time.
      const int32_t shift = (int32_t)lround(old_pos);
      for (int k = 0; k < kTracks; ++k) {
        Track &tr = tracks_[k];
        if (tr.synced) tr.start_tick = tr.has_audio() ? 0 : tr.start_tick - shift;
        if (tr.armed && tr.arm_clock) tr.fire_tick -= shift;
      }
    }
    if (restart) {
      // every loop back to the top on the downbeat, free ones included
      for (int k = 0; k < kTracks; ++k) tracks_[k].sync_offset = 0;
      const int64_t since = now_ - (int64_t)llround(frame);
      ResetLoops(since > 0 ? (uint32_t)since : 0);
      restart_valid_ = false;
      if (start_at_) {
        // play from the downbeat, the motor already at speed (a spin-up would
        // leave the loops behind the clock)
        start_at_ = 0;
        running_ = true;
        speed_ = MotorTarget();
      }
    }
    if (!clock_.locked) return;
    for (int k = 0; k < kTracks; ++k) {
      Track &tr = tracks_[k];
      if (tr.armed && tr.arm_clock)
        tr.fire_frame = (int64_t)llround(clock_.FrameOf(tr.fire_tick));
    }
    if (restart_bars_) {
      const int32_t unit = 24 * beats_per_bar_ * restart_bars_;
      if (!restart_valid_) {
        restart_tick_ = ((int32_t)floor(clock_.TickPos(now_) / unit) + 1) * unit;
        restart_valid_ = true;
      }
      restart_frame_ = (int64_t)llround(clock_.FrameOf(restart_tick_));
    }
    CorrectDrift();
  }
  void OnClockStart() {
    clock_.start_pending = true;
    // starts on the first tick (the downbeat), or soon after if none comes
    if (follow_transport_) start_at_ = now_ + sample_rate_ / 10;
  }
  void OnClockContinue() { if (follow_transport_) running_ = true; }
  void OnClockStop() { if (follow_transport_) { running_ = false; start_at_ = 0; } }

  // Process one block of stereo audio. Inputs may be null (silence).
  void Process(const int16_t *in_l, const int16_t *in_r, int16_t *out_l, int16_t *out_r, int n) {
    if (start_at_ && now_ >= start_at_) {  // MIDI Start with no tick after it
      start_at_ = 0;
      running_ = true;
    }
    // clock gone quiet for 2 s: free timing. Loops stay marked as synced, and
    // the next tick decides: a MIDI Start re-anchors them, anything else not
    if (clock_.seen && (double)now_ - clock_.last_obs > 2.0 * sample_rate_) {
      clock_.Pause();
      restart_valid_ = false;
      for (int k = 0; k < kTracks; ++k)
        if (tracks_[k].armed && tracks_[k].arm_clock) tracks_[k].armed = false;
    }

    if (undo_.job) RunSwapJob();

    int32_t peak = 0;
    for (int i = 0; i < n; ++i) {
      const int32_t il = in_l ? in_l[i] : 0;
      const int32_t ir = in_r ? in_r[i] : 0;
      const int32_t a = il < 0 ? -il : il, b = ir < 0 ? -ir : ir;
      if (a > peak) peak = a;
      if (b > peak) peak = b;

      if (preroll_len_) {
        preroll_[2 * preroll_w_] = (int16_t)il;
        preroll_[2 * preroll_w_ + 1] = (int16_t)ir;
        if (++preroll_w_ >= preroll_len_) preroll_w_ = 0;
      }

      // restart every N bars
      if (restart_bars_ && restart_valid_ && clock_.locked && now_ >= restart_frame_) {
        ResetLoops((uint32_t)(now_ - restart_frame_));
        restart_tick_ += 24 * beats_per_bar_ * restart_bars_;
        restart_frame_ = (int64_t)llround(clock_.FrameOf(restart_tick_));
      }

      // quantised actions due on this frame
      for (int k = 0; k < kTracks; ++k) {
        Track &tr = tracks_[k];
        if (!tr.armed) continue;
        if (tr.arm_clock) {
          if (now_ >= tr.fire_frame) {
            tr.armed = false;
            DoAction(k, (uint32_t)(now_ - tr.fire_frame), clock_.locked ? tr.fire_tick : -1);
          }
        } else {
          // free: fire when the master loop comes round (in either direction)
          const Track &ref = tracks_[tr.wrap_ref];
          if (!ref.has_audio() || ref.hidden || !master_length_) {
            tr.armed = false;
            DoAction(k, 0, -1);
          } else {
            const uint32_t m = ref.pos % master_length_;
            const bool wrapped = (rev_locked_ || speed_ * ref.speed_eff >= 0) ? m < tr.wrap_last : m > tr.wrap_last;
            tr.wrap_last = m;
            if (wrapped) {
              tr.armed = false;
              DoAction(k, 0, -1);
            }
          }
        }
      }

      // the motor: glide toward the set speed (or to a stop)
      const float target = MotorTarget();
      if (rev_locked_) {
        // in time: the tape always runs forward; the direction only turns
        // the playback head round (gliding with the motor)
        const float dir_target = speed_set_ < 0 ? -1.0f : 1.0f;
        dir_ = Glide(dir_, dir_target);
      }
      if (motor_slew_ <= 0.0f) {
        speed_ = target;
      } else if (speed_ < target) {
        speed_ = (target - speed_ > motor_slew_) ? speed_ + motor_slew_ : target;
      } else if (speed_ > target) {
        speed_ = (speed_ - target > motor_slew_) ? speed_ - motor_slew_ : target;
      }
      const int64_t step = (speed_ == 1.0f) ? kOne : (int64_t)((double)speed_ * (double)kOne);
      // playback level falls away as the tape crawls to a stop
      const float as = speed_ < 0 ? -speed_ : speed_;
      out_gain_ = Ramp(out_gain_, as >= 0.05f ? kUnity : (int32_t)(as * 20.0f * kUnity));

      UpdateWow();

      int32_t mix_l = 0, mix_r = 0;
      bool any_tape = false;
      for (int k = 0; k < kTracks; ++k) {
        ProcessTrack(k, il, ir, step, mix_l, mix_r);
        any_tape |= tracks_[k].visible();
      }
      int32_t tape_l = (int32_t)(((int64_t)mix_l * out_gain_) >> 15);
      int32_t tape_r = (int32_t)(((int64_t)mix_r * out_gain_) >> 15);
      if (fx_active_) TapeColour(tape_l, tape_r, any_tape);

      out_l[i] = Sat16((monitor_ ? il : 0) + tape_l);
      out_r[i] = Sat16((monitor_ ? ir : 0) + tape_r);
      prev_il_ = il;
      prev_ir_ = ir;
      ++now_;
    }
    input_peak_ = peak;

    // envelope followers for the CV outs: instant attack, ~300 ms release
    for (int k = 0; k < kTracks; ++k) {
      Track &tr = tracks_[k];
      const int32_t decay = (int32_t)((int64_t)kUnity * n * 3 / sample_rate_);
      tr.env = tr.block_peak > tr.env - decay ? tr.block_peak : tr.env - decay;
      if (tr.env < 0) tr.env = 0;
      tr.block_peak = 0;
    }
  }

  // ---- status, read by the UI
  const Track &track(int i) const { return tracks_[i]; }
  bool locked() const { return locked_; }
  bool fit_length() const { return fit_length_; }
  ResetMode reset_mode() const { return reset_mode_; }
  uint32_t master_length() const { return master_length_; }
  int64_t now() const { return now_; }
  bool running() const { return running_; }
  float speed() const { return speed_; }         // actual motor speed
  // how fast and which way the playback heads are moving (for the reels)
  float playback_speed() const { return rev_locked_ ? speed_ * dir_ : speed_; }
  bool reverse_locked() const { return rev_locked_; }
  bool muted_now(int k) const {
    return mute_force_[k] > 0 ? true : mute_force_[k] < 0 ? false : tracks_[k].muted;
  }
  float speed_set() const { return speed_set_; } // where it's heading
  bool monitor() const { return monitor_; }
  int32_t input_peak() const { return input_peak_; }
  uint32_t capacity() const { return tracks_[0].capacity; }
  const Clock &clock() const { return clock_; }
  bool clock_locked() const { return clock_.locked; }
  Quantize quantize() const { return quantize_; }
  int beats_per_bar() const { return beats_per_bar_; }
  uint32_t grace_frames() const { return grace_frames_; }
  uint32_t sample_rate() const { return sample_rate_; }
  float bpm() const { return clock_.Bpm(sample_rate_); }
  bool follow_transport() const { return follow_transport_; }
  UndoKind undo_kind() const { return undo_.kind; }
  bool undo_undone() const { return undo_.undone; }
  bool undo_busy() const { return undo_.job; }
  int32_t fx(int which) const { return fx_[which]; }

  // Position in the master loop, 0..1 (for the reels)
  float master_phase() const {
    const int32_t p = MasterPos();
    if (p >= 0) return (float)p / (float)master_length_;
    for (int i = 0; i < kTracks; ++i) {  // own-length loops: follow the first one playing
      const Track &tr = tracks_[i];
      if (tr.has_audio() && !tr.hidden && tr.length) return (float)tr.pos / (float)tr.length;
    }
    return 0.0f;
  }

  int UnitTicks() const {
    switch (quantize_) {
      case Q_BEAT: return 24;
      case Q_BAR: return 24 * beats_per_bar_;
      case Q_2BARS: return 48 * beats_per_bar_;
      case Q_4BARS: return 96 * beats_per_bar_;
      default: return 0;
    }
  }

private:
  Track tracks_[kTracks];
  uint32_t master_length_ = 0;
  int64_t now_ = 0;
  bool running_ = true;
  int64_t start_at_ = 0;     // MIDI Start: play from here if no tick comes first
  bool monitor_ = true;
  bool follow_transport_ = true;
  Quantize quantize_ = Q_OFF;
  int32_t beats_per_bar_ = 4;
  uint32_t sample_rate_ = 48000;
  uint32_t grace_frames_ = 48000 * 15 / 100;  // 150 ms
  float speed_set_ = 1.0f;     // requested speed (sign = direction)
  float speed_ = 1.0f;         // actual motor speed
  float motor_slew_ = 0.0f;    // speed units per frame; 0 = instant
  int32_t out_gain_ = kUnity;  // playback level, follows the motor
  int32_t prev_il_ = 0, prev_ir_ = 0;  // last frame's input, for interpolated writes

  // ---- tape character
  int32_t fx_base_[FX_COUNT] = {0, 0, 0, 0, 0, 0, 1000, 0, 0, 0};  // settings, 0..1000
  int32_t fx_mod_[FX_COUNT] = {};                            // from CV
  int32_t fx_[FX_COUNT] = {0, 0, 0, 0, 0, 0, 1000, 0, 0, 0};      // effective
  float speed_mul_ = 1.0f;                                   // from CV
  float track_speed_cv_[kTracks] = {1.0f, 1.0f, 1.0f, 1.0f}; // from CV
  int32_t chance_mod_[kTracks] = {};                         // from CV, Q15
  int stutter_idx_[kTracks] = {-1, -1, -1, -1};             // current window (with CV)

  void UpdateTrackSpeed(int k) {
    Track &tr = tracks_[k];
    tr.speed_eff = tr.speed * track_speed_cv_[k];
    if (tr.speed_eff > kMaxSpeed) tr.speed_eff = kMaxSpeed;
    if (tr.speed_eff < -kMaxSpeed) tr.speed_eff = -kMaxSpeed;
  }
  bool locked_ = false;                                      // loading from SD
  bool fit_length_ = false;      // round free loops to multiples of the first
  bool rev_locked_ = true;       // reverse stays in time (see top of file)
  float dir_ = 1.0f;             // global playback direction, glides -1..1
  int8_t mute_force_[kTracks] = {};  // from CV gates

  // follow a direction change at the motor's pace
  float Glide(float v, float target) const {
    if (motor_slew_ <= 0.0f) return target;
    if (v < target) return (target - v > motor_slew_) ? v + motor_slew_ : target;
    if (v > target) return (v - target > motor_slew_) ? v - motor_slew_ : target;
    return v;
  }
  ResetMode reset_mode_ = RESET_TO_TOP;
  int32_t restart_bars_ = 0;     // reset every N bars of clock (0 = off)
  bool restart_valid_ = false;
  int32_t restart_tick_ = 0;
  int64_t restart_frame_ = 0;

  // Jump every playing loop back, as if the reset happened `elapsed` frames
  // ago: to its own start, or "as played" relative to the first loop recorded
  void ResetLoops(uint32_t elapsed) {
    int64_t ref_start = INT64_MAX;
    for (int k = 0; k < kTracks; ++k) {
      const Track &tr = tracks_[k];
      if (tr.has_audio() && !tr.hidden && tr.rec_start < ref_start) ref_start = tr.rec_start;
    }
    for (int k = 0; k < kTracks; ++k) {
      Track &tr = tracks_[k];
      if (!tr.has_audio() || !tr.length) continue;
      int64_t base = 0;
      if (reset_mode_ == RESET_AS_PLAYED && ref_start != INT64_MAX) base = ref_start - tr.rec_start;
      int64_t p = (base + (int64_t)elapsed) % (int64_t)tr.length;
      if (p < 0) p += tr.length;
      JumpTo(tr, (uint32_t)p);
      tr.rev_off = 0;  // a reversed loop carries on backwards from its new place
      if (tr.synced && clock_.locked) {
        // tell the clock follower this is where the loop now belongs
        const int64_t raw = (int64_t)llround((clock_.TickPos(now_) - tr.start_tick) * clock_.period);
        tr.sync_offset = raw - p;
      }
    }
  }
  bool trig_quantize_ = false;   // trigger inputs wait for the grid
  int32_t level_mod_[kTracks] = {};                          // from CV, Q15
  bool fx_active_ = false;       // any output colouring on
  int32_t feedback_ = kUnity;    // overdub: how much of the old layer stays
  int32_t gen_coef_ = kUnity;    // overdub: generation-loss lowpass (kUnity = off)
  int64_t wow_q32_ = 0;          // playback head offset this frame
  float wow_phase_ = 0, flutter_phase_ = 0, wow_rate_ = 0.5f, wow_drift_ = 0;
  float tone_a_ = 1.0f, tone_l1_ = 0, tone_l2_ = 0, tone_r1_ = 0, tone_r2_ = 0;
  float drive_ = 0;
  float wow_amp_ = 0, flutter_amp_ = 0;  // head offset in frames at full swing
  float crush_in_env_ = 0, crush_out_env_ = 0, crush_gain_ = 1.0f;  // Bits level match
  float crush_peak_ = 0;

  static int32_t Crush(int32_t x, float step) {
    const int32_t a = x < 0 ? -x : x;
    if (a < 8) return 0;  // silence stays silent
    const float q = (floorf(a / step) + 0.5f) * step;
    const int32_t y = q > 32767.0f ? 32767 : (int32_t)q;
    return x < 0 ? -y : y;
  }
  int crush_bits_ = 0;              // Bits: low bits discarded (0..15)
  float deci_step_ = 1.0f;          // Rate: 1 / hold length
  float deci_phase_ = 1.0f;
  int32_t deci_l_ = 0, deci_r_ = 0;
  float hiss_amp_ = 0, hiss_lp_ = 0;
  float drop_gain_ = 1.0f, drop_target_ = 1.0f;
  int32_t drop_left_ = 0;
  uint32_t rng_ = 0x2545F491u;

  uint32_t Rand() {  // xorshift32
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return rng_;
  }
  float RandUnit() { return (Rand() >> 8) * (1.0f / 16777216.0f); }  // [0, 1)

  void SetFx(int which, int32_t v) {
    if (which < 0 || which >= FX_COUNT) return;
    fx_base_[which] = v < 0 ? 0 : (v > 1000 ? 1000 : v);
    RecalcFx(which);
  }

  // effective value = setting + CV, then the derived coefficients
  void RecalcFx(int which) {
    int32_t v = fx_base_[which] + fx_mod_[which];
    v = v < 0 ? 0 : (v > 1000 ? 1000 : v);
    fx_[which] = v;
    const float x = v / 1000.0f;
    switch (which) {
      case FX_TONE: {
        // 0: open; 1000: ~1.2 kHz, like a tired cassette
        const float fc = 18000.0f * powf(1200.0f / 18000.0f, x);
        tone_a_ = v ? 1.0f - expf(-2.0f * 3.14159265f * fc / sample_rate_) : 1.0f;
        break;
      }
      case FX_DRIVE: drive_ = x; break;
      // pitch deviation D at rate f needs a head offset of D * fs / (2 pi f)
      case FX_WOW: wow_amp_ = 0.05f * x * x * sample_rate_ / (6.2831853f * 0.55f); break;
      case FX_FLUTTER: flutter_amp_ = 0.015f * x * x * sample_rate_ / (6.2831853f * 7.3f); break;
      case FX_BITS: crush_bits_ = (int)lroundf(x * 15.0f); break;    // bits thrown away
      case FX_RATE: deci_step_ = 1.0f / (1.0f + 15.0f * x); break;   // hold 1..16 samples
      case FX_HISS: hiss_amp_ = x * x * 600.0f; break;  // up to about -35 dBFS
      case FX_FEEDBACK: feedback_ = v * kUnity / 1000; break;
      case FX_GENLOSS: {
        const float fc = 16000.0f * powf(2000.0f / 16000.0f, x);
        gen_coef_ = v ? (int32_t)((1.0f - expf(-2.0f * 3.14159265f * fc / sample_rate_)) * kUnity) : kUnity;
        break;
      }
      default: break;
    }
    fx_active_ = fx_[FX_TONE] || fx_[FX_DRIVE] || fx_[FX_HISS] || fx_[FX_DROPOUTS] ||
                 fx_[FX_BITS] || fx_[FX_RATE];
  }

  // Wow (slow, wandering) and flutter (fast) as a playback-head offset.
  // Peak pitch deviation follows the control squared: subtle and tape-like
  // at the bottom, seasick at the top (wow up to 5%, flutter up to 1.5%).
  void UpdateWow() {
    if (wow_amp_ == 0.0f && flutter_amp_ == 0.0f) {
      wow_q32_ = 0;
      return;
    }
    constexpr float kTwoPi = 6.2831853f;
    // the wow rate wanders between ~0.3 and ~0.8 Hz
    wow_drift_ += (RandUnit() - 0.5f) * 0.0005f;
    wow_drift_ *= 0.9999f;
    wow_rate_ = 0.55f + wow_drift_;
    wow_phase_ += kTwoPi * wow_rate_ / sample_rate_;
    if (wow_phase_ > kTwoPi) wow_phase_ -= kTwoPi;
    flutter_phase_ += kTwoPi * 7.3f / sample_rate_;
    if (flutter_phase_ > kTwoPi) flutter_phase_ -= kTwoPi;
    const float frames = wow_amp_ * sinf(wow_phase_) + flutter_amp_ * sinf(flutter_phase_);
    wow_q32_ = (int64_t)(frames * 4294967296.0f);
  }

  // Tone, drive, dropouts and hiss on the tape's output
  void TapeColour(int32_t &l, int32_t &r, bool any_tape) {
    float fl = (float)l, fr = (float)r;
    if (fx_[FX_DROPOUTS]) {
      // now and then the tape loses contact with the head for a moment
      if (drop_left_ > 0) {
        if (--drop_left_ == 0) drop_target_ = 1.0f;
      } else if (RandUnit() < fx_[FX_DROPOUTS] * (2.5f / 1000.0f) / sample_rate_) {
        drop_left_ = (int32_t)((0.03f + 0.17f * RandUnit()) * sample_rate_);
        drop_target_ = 0.05f + 0.4f * RandUnit();
      }
      drop_gain_ += (drop_target_ - drop_gain_) * 0.004f;
      fl *= drop_gain_;
      fr *= drop_gain_;
    }
    if (tone_a_ < 1.0f) {  // two one-pole lowpasses
      tone_l1_ += (fl - tone_l1_) * tone_a_;
      tone_l2_ += (tone_l1_ - tone_l2_) * tone_a_;
      tone_r1_ += (fr - tone_r1_) * tone_a_;
      tone_r2_ += (tone_r1_ - tone_r2_) * tone_a_;
      fl = tone_l2_;
      fr = tone_r2_;
    }
    if (drive_ > 0.0f) {  // rational tanh: warm saturation, roughly level-matched
      const float g = 1.0f + 3.0f * drive_, make_up = 1.0f / (1.0f + 0.9f * drive_);
      float x = fl * (g / 32768.0f);
      x = x > 3.0f ? 3.0f : (x < -3.0f ? -3.0f : x);
      fl = x * (27.0f + x * x) / (27.0f + 9.0f * x * x) * 32768.0f * make_up;
      x = fr * (g / 32768.0f);
      x = x > 3.0f ? 3.0f : (x < -3.0f ? -3.0f : x);
      fr = x * (27.0f + x * x) / (27.0f + 9.0f * x * x) * 32768.0f * make_up;
    }
    if (deci_step_ < 1.0f || crush_bits_) {
      // Lo-fi, as in Phazerville's Glitch: sample-and-hold rate reduction
      // (fractional here, so sweeps are smooth) and bit-depth reduction
      deci_phase_ += deci_step_;
      if (deci_phase_ >= 1.0f) {
        deci_phase_ -= 1.0f;
        int32_t a = (int32_t)fl, b = (int32_t)fr;
        a = a > 32767 ? 32767 : (a < -32768 ? -32768 : a);
        b = b > 32767 ? 32767 : (b < -32768 ? -32768 : b);
        if (crush_bits_) {
          // 2^(16 - bits) levels spread across the loop's current peak, so
          // even 1-bit stays a square wave at the loop's own level instead of
          // vanishing; mid-rise, symmetric about zero, so no DC offset
          const float levels = (float)(1 << (16 - crush_bits_));
          const float step = 2.0f * (crush_peak_ > 64.0f ? crush_peak_ : 64.0f) / levels;
          a = Crush(a, step);
          b = Crush(b, step);
        }
        deci_l_ = a;
        deci_r_ = b;
      }
      if (crush_bits_) {
        {  // peak follower: instant attack, ~200 ms release
          const float pk = fabsf(fl) > fabsf(fr) ? fabsf(fl) : fabsf(fr);
          crush_peak_ = pk > crush_peak_ ? pk : crush_peak_ * 0.99990f;
        }
        // keep it level-matched: coarse steps turn waves into loud squares,
        // so follow the level going in and coming out and never be louder
        constexpr float kA = 0.0005f;  // ~40 ms
        const float in = fabsf(fl) + fabsf(fr);
        const float out = (float)((deci_l_ < 0 ? -deci_l_ : deci_l_) + (deci_r_ < 0 ? -deci_r_ : deci_r_));
        crush_in_env_ += (in - crush_in_env_) * kA;
        crush_out_env_ += (out - crush_out_env_) * kA;
        float g = crush_out_env_ > 1.0f ? crush_in_env_ / crush_out_env_ : 1.0f;
        g = g > 1.0f ? 1.0f : (g < 0.05f ? 0.05f : g);
        crush_gain_ += (g - crush_gain_) * 0.002f;
        fl = deci_l_ * crush_gain_;
        fr = deci_r_ * crush_gain_;
      } else {
        fl = (float)deci_l_;
        fr = (float)deci_r_;
      }
    }
    if (hiss_amp_ > 0.0f && any_tape) {
      const float n = (RandUnit() - 0.5f) * 2.0f;
      hiss_lp_ += (n - hiss_lp_) * 0.6f;  // takes the harshest top off
      const float h = hiss_lp_ * hiss_amp_ * (out_gain_ / (float)kUnity);
      fl += h;
      fr -= h;  // decorrelated enough for a stereo hiss
    }
    l = (int32_t)fl;
    r = (int32_t)fr;
  }

  // Overdub one sample: decay and dull the old layer, add the new, saturate
  inline int16_t Dub(Track &tr, int ch, int32_t old, int32_t add) {
    int32_t o = old;
    if (gen_coef_ != kUnity) {
      if (!tr.dub_active) tr.lp[ch] = o;
      tr.lp[ch] += ((o - tr.lp[ch]) * gen_coef_) >> 15;
      o = tr.lp[ch];
    }
    const int32_t efb = kUnity - (((kUnity - feedback_) * tr.rec_gain) >> 15);
    o = (o * efb) >> 15;
    return SoftLimit(o + add);
  }

  // Where the playback head reads this frame: true position, moved by the
  // track's modifier and the wow; crossfades if that jumps.
  int64_t PlaybackPos(Track &tr, int64_t ph, int64_t step) {
    const int64_t len = (int64_t)tr.length << 32;
    // `ph` is where the playback head would be without modifiers (the tape
    // position, moved by an in-time reverse); `step` is its movement per frame
    int64_t rp = ph;
    switch (tr.mod) {
      case MOD_SCRAMBLE: {
        // at each slice boundary, maybe play a different slice instead
        const int64_t sl = len / kSlices;
        int32_t cur = sl ? (int32_t)(ph / sl) : 0;
        if (cur >= kSlices) cur = kSlices - 1;
        if (cur != tr.last_slice) {
          tr.last_slice = cur;
          if ((int32_t)(Rand() & 0x7fff) < tr.mod_amt + chance_mod_[(int)(&tr - tracks_)]) {
            tr.read_off = (int64_t)((int32_t)(Rand() % kSlices) - cur) * sl;
          } else {
            tr.read_off = 0;
          }
        }
        rp = ph + tr.read_off;
        break;
      }
      case MOD_STUTTER: {
        // repeat one window of 1/2 .. 1/64 of the loop
        const int64_t w = len >> tr.stutter_shift;
        if (w <= 0) break;
        if (tr.anchor < 0) {
          const int n = 1 << tr.stutter_shift;
          int idx;
          if (tr.stutter_pos >= 0) {
            idx = tr.stutter_pos % n;
          } else {  // auto: the window playing right now
            tr.auto_pos = (int8_t)((ph / w) % n);
            idx = tr.auto_pos;
          }
          const int k = (int)(&tr - tracks_);
          stutter_idx_[k] = -1;  // let SetMods re-apply any CV offset
          tr.anchor = w * idx;
        }
        int64_t rel = (ph - tr.anchor) % w;
        if (rel < 0) rel += w;
        rp = tr.anchor + rel;
        break;
      }
      default: break;
    }
    if (wow_q32_) {
      int64_t off = wow_q32_;
      if (off > len / 4) off = len / 4;
      if (off < -len / 4) off = -len / 4;
      rp += off;
    }
    while (rp >= len) rp -= len;
    while (rp < 0) rp += len;
    // a jump of more than a few frames: crossfade from where we would have been
    if (tr.rp_valid) {
      const int64_t expected = WrapPh(tr.prev_rp + step, tr.length);
      int64_t d = rp - expected;
      if (d > len / 2) d -= len;
      if (d < -len / 2) d += len;
      if (d > (8ll << 32) || d < -(8ll << 32)) {
        tr.xf_ph = expected;
        tr.xf_n = kXfadeFrames;
      }
    }
    tr.prev_rp = rp;
    tr.rp_valid = true;
    return rp;
  }
  int32_t input_peak_ = 0;
  Clock clock_;
  int16_t *preroll_ = nullptr;
  uint32_t preroll_len_ = 0;
  uint32_t preroll_w_ = 0;  // next write index

  struct UndoRecord {
    UndoKind kind = UNDO_NONE;
    int track = 0;
    bool undone = false;
    uint32_t saved_master = 0;  // master length while a track is hidden
    bool job = false;           // swapping overdub chunks
    uint32_t job_chunk = 0;     // chunks below this have been swapped
  };
  UndoRecord undo_;
  int16_t *undo_buf_ = nullptr;
  uint32_t *undo_bits_ = nullptr;
  uint32_t undo_words_ = 0;

  bool ChunkSaved(uint32_t c) const { return undo_bits_[c >> 5] & (1u << (c & 31)); }

  // Copy-on-write: called before writing frame `idx` of track k
  inline void SaveForUndo(int k, uint32_t idx) {
    if (undo_.kind != UNDO_OVERDUB || undo_.track != k || undo_.undone || !undo_bits_) return;
    const uint32_t c = idx / kChunk;
    if (ChunkSaved(c)) return;
    const Track &tr = tracks_[k];
    const uint32_t first = c * kChunk;
    const uint32_t n = (tr.length - first) < kChunk ? (tr.length - first) : kChunk;
    memcpy(undo_buf_ + 2 * first, tr.buf + 2 * first, n * 4);
    undo_bits_[c >> 5] |= 1u << (c & 31);
  }

  // Where to read frame `idx` of track k from (undo region while a swap is
  // in progress and this chunk hasn't been swapped yet)
  inline const int16_t *ReadPtr(int k, uint32_t idx) const {
    const Track &tr = tracks_[k];
    if (undo_.job && undo_.track == k) {
      const uint32_t c = idx / kChunk;
      if (c >= undo_.job_chunk && ChunkSaved(c)) return undo_buf_ + 2 * idx;
    }
    return tr.buf + 2 * idx;
  }

  void RunSwapJob() {
    const Track &tr = tracks_[undo_.track];
    const uint32_t chunks = (tr.length + kChunk - 1) / kChunk;
    uint32_t done = 0;
    while (undo_.job_chunk < chunks && done < kSwapChunksPerBlock) {
      const uint32_t c = undo_.job_chunk;
      if (!(c & 31) && !undo_bits_[c >> 5]) {  // skip empty words fast
        undo_.job_chunk = c + 32;
        continue;
      }
      if (ChunkSaved(c)) {
        const uint32_t first = c * kChunk;
        const uint32_t n = (tr.length - first) < kChunk ? (tr.length - first) : kChunk;
        int16_t *a = tr.buf + 2 * first, *b = undo_buf_ + 2 * first;
        for (uint32_t i = 0; i < 2 * n; ++i) {
          const int16_t t = a[i];
          a[i] = b[i];
          b[i] = t;
        }
        ++done;
      }
      undo_.job_chunk = c + 1;
    }
    if (undo_.job_chunk >= chunks) undo_.job = false;
  }

  // Start a new undo record (the previous one can no longer be undone)
  void NewUndo(UndoKind kind, int k) {
    if (undo_.kind != UNDO_NONE && undo_.track != k && tracks_[undo_.track].hidden) {
      Erase(undo_.track);  // the old hidden loop is gone for good now
    }
    undo_ = UndoRecord();
    undo_.kind = kind;
    undo_.track = k;
    if (kind == UNDO_OVERDUB && undo_bits_) memset(undo_bits_, 0, undo_words_ * 4);
  }

  int VisibleTracks(int except = -1) const {
    int n = 0;
    for (int i = 0; i < kTracks; ++i) n += (i != except && tracks_[i].visible());
    return n;
  }

  void Hide(int k) {
    Track &tr = tracks_[k];
    tr.hidden = true;
    tr.armed = false;
    if (tr.state == TRACK_OVERDUBBING) tr.state = TRACK_PLAYING;
    if (!VisibleTracks(k)) {
      undo_.saved_master = master_length_;
      master_length_ = 0;
    }
  }

  void Unhide(int k) {
    Track &tr = tracks_[k];
    tr.hidden = false;
    if (!master_length_) master_length_ = undo_.saved_master ? undo_.saved_master : tr.length;
  }

  void Undo() {
    if (undo_.job) return;  // still swapping
    // undo during a first recording simply abandons it
    for (int k = 0; k < kTracks; ++k) {
      Track &tr = tracks_[k];
      if (tr.state == TRACK_RECORDING || tr.state == TRACK_CLOSING) {
        Erase(k);
        return;
      }
    }
    if (undo_.kind == UNDO_NONE) return;
    const int k = undo_.track;
    Track &tr = tracks_[k];
    switch (undo_.kind) {
      case UNDO_OVERDUB:
        if (tr.state == TRACK_OVERDUBBING) tr.state = TRACK_PLAYING;
        tr.rec_gain = 0;
        tr.armed = false;
        undo_.job = true;
        undo_.job_chunk = 0;
        undo_.undone = !undo_.undone;
        break;
      case UNDO_RECORD:  // undo hides the new loop, redo shows it
      case UNDO_CLEAR:   // undo shows the cleared loop, redo hides it
        undo_.undone = !undo_.undone;
        if (tr.hidden) Unhide(k); else Hide(k);
        break;
      default: break;
    }
  }

  // A playing track that's a whole number of master loops long, or -1
  int MasterRef() const {
    if (!master_length_) return -1;
    for (int i = 0; i < kTracks; ++i) {
      const Track &tr = tracks_[i];
      if (tr.has_audio() && !tr.hidden && tr.length >= master_length_ && tr.length % master_length_ == 0)
        return i;
    }
    return -1;
  }

  // Position within the master loop, or -1 if nothing is playing
  int32_t MasterPos() const {
    const int ref = MasterRef();
    return ref < 0 ? -1 : (int32_t)(tracks_[ref].pos % master_length_);
  }

  static inline int64_t Ph(const Track &tr) { return ((int64_t)tr.pos << 32) | tr.frac; }
  static inline void SetPh(Track &tr, int64_t ph) {
    tr.pos = (uint32_t)(ph >> 32);
    tr.frac = (uint32_t)ph;
  }
  static inline int64_t WrapPh(int64_t ph, uint32_t length) {
    const int64_t len = (int64_t)length << 32;
    if (ph >= len) ph -= len;
    else if (ph < 0) ph += len;
    return ph;
  }

  // Interpolated read of a playing track at head position `ph`
  inline void ReadAt(int k, int64_t ph, int32_t &l, int32_t &r) const {
    const Track &tr = tracks_[k];
    const uint32_t i0 = (uint32_t)(ph >> 32);
    const uint32_t f = (uint32_t)ph;
    const int16_t *p0 = ReadPtr(k, i0);
    if (!f) {
      l = p0[0];
      r = p0[1];
      return;
    }
    const uint32_t L = tr.length;
    const int16_t *pm = ReadPtr(k, i0 ? i0 - 1 : L - 1);
    const int16_t *p1 = ReadPtr(k, i0 + 1 < L ? i0 + 1 : i0 + 1 - L);
    const int16_t *p2 = ReadPtr(k, i0 + 2 < L ? i0 + 2 : i0 + 2 - L);
    const float x = f * (1.0f / 4294967296.0f);
    l = Hermite(pm[0], p0[0], p1[0], p2[0], x);
    r = Hermite(pm[1], p0[1], p1[1], p2[1], x);
  }

  // Write the input that passed under a head moving from ph0 to ph0 + step
  // (either direction) during this frame, interpolating between last frame's
  // input and this one. `add` overdubs; otherwise it replaces. `wrap` is the
  // loop length (0 = don't wrap). Returns false if it ran off the end.
  bool WriteSweep(int k, int64_t ph0, int64_t step, int32_t il, int32_t ir,
                  int32_t gain, bool add, uint32_t wrap) {
    Track &tr = tracks_[k];
    if (step == 0) return true;
    const int64_t ph1 = ph0 + step;
    const float inv = 1.0f / (float)((step < 0 ? -step : step) * (1.0 / 4294967296.0));
    int64_t i, last;
    int dir;
    if (step > 0) {  // integer positions in [ph0, ph1)
      i = (ph0 + kOne - 1) >> 32;
      last = ((ph1 + kOne - 1) >> 32) - 1;
      dir = 1;
    } else {         // integer positions in (ph1, ph0]
      i = ph0 >> 32;
      last = (ph1 >> 32) + 1;
      dir = -1;
    }
    for (; dir > 0 ? i <= last : i >= last; i += dir) {
      // how far through this frame's sweep the head reached position i
      const float t = (float)(((i << 32) - ph0) * dir) * (1.0f / 4294967296.0f) * inv;
      const int32_t vl = prev_il_ + (int32_t)(t * (il - prev_il_));
      const int32_t vr = prev_ir_ + (int32_t)(t * (ir - prev_ir_));
      int64_t idx = i;
      if (wrap) {
        idx %= (int64_t)wrap;
        if (idx < 0) idx += wrap;
      } else if (idx < 0 || idx >= (int64_t)tr.capacity) {
        return false;
      }
      if (add) SaveForUndo(k, (uint32_t)idx);
      int16_t *p = tr.buf + 2 * idx;
      const int32_t gl = (vl * gain) >> 15, gr = (vr * gain) >> 15;
      if (add) {
        p[0] = Dub(tr, 0, p[0], gl);
        p[1] = Dub(tr, 1, p[1], gr);
        tr.dub_active = true;
      } else {
        p[0] = Sat16(gl);
        p[1] = Sat16(gr);
      }
    }
    return true;
  }

  void ProcessTrack(int k, int32_t il, int32_t ir, int64_t global_step, int32_t &mix_l, int32_t &mix_r) {
    Track &tr = tracks_[k];
    if (!tr.buf) return;
    // this track's own speed rides on the global motor. In-time reverse: the
    // tape (`step`) always runs forward; the playback head (`read_step`) runs
    // whichever way the track's and the global direction say
    float mul = tr.speed_eff;
    float dir_eff = 1.0f;
    if (rev_locked_) {
      mul = mul < 0 ? -mul : mul;
      tr.dir = Glide(tr.dir, tr.speed_eff < 0 ? -1.0f : 1.0f);
      dir_eff = dir_ * tr.dir;
    }
    const int64_t step = mul == 1.0f ? global_step : (int64_t)((double)global_step * (double)mul);
    const int64_t read_step = dir_eff == 1.0f ? step : (int64_t)((double)step * (double)dir_eff);

    tr.rec_gain = Ramp(tr.rec_gain, tr.writing() ? kUnity : 0);
    int32_t level = tr.level + level_mod_[k];
    level = level < 0 ? 0 : (level > kUnity ? kUnity : level);
    {  // a playback head crawling to a stop fades out, like the whole tape does
      float as = tr.speed_eff < 0 ? -tr.speed_eff : tr.speed_eff;
      if (rev_locked_) as *= dir_eff < 0 ? -dir_eff : dir_eff;
      if (as < 0.05f) level = (int32_t)(level * as * 20.0f);
    }
    const bool muted = mute_force_[k] > 0 ? true : mute_force_[k] < 0 ? false : tr.muted;
    tr.play_gain = Ramp(tr.play_gain, (tr.has_audio() && !muted && !tr.hidden) ? level : 0);

    switch (tr.state) {
      case TRACK_EMPTY:
        return;

      case TRACK_RECORDING:
      case TRACK_CLOSING: {
        // the first pass always runs forward, at the motor's speed
        const int64_t fwd = step < 0 ? -step : step;
        if (fwd == kOne && !tr.frac) {
          int16_t *p = tr.buf + 2 * tr.pos;
          p[0] = Sat16((il * tr.rec_gain) >> 15);
          p[1] = Sat16((ir * tr.rec_gain) >> 15);
          ++tr.pos;
        } else {
          const int64_t ph = Ph(tr);
          WriteSweep(k, ph, fwd, il, ir, tr.rec_gain, false, 0);
          SetPh(tr, ph + fwd);
        }
        if (tr.state == TRACK_CLOSING && tr.pos >= tr.target) {
          FinishLoop(k, tr.target);
        } else if (tr.pos + 2 >= tr.capacity) {
          CloseRecording(k, tr.pos, -1, true);  // out of tape
        }
        return;
      }

      case TRACK_PLAYING:
      case TRACK_OVERDUBBING: {
        const int64_t ph = Ph(tr);
        // in-time reverse: the playback head drifts away from the tape while
        // reversed, and snaps back (crossfaded) once it's going forward again
        if (read_step == step && tr.rev_off) tr.rev_off = 0;
        const int64_t head = tr.rev_off ? WrapPh(ph + tr.rev_off, tr.length) : ph;
        if (read_step != step) {  // for the next frame
          tr.rev_off = (tr.rev_off + (read_step - step)) % ((int64_t)tr.length << 32);
        }
        const int64_t rp = PlaybackPos(tr, head, read_step);
        int32_t old_l, old_r;
        ReadAt(k, rp, old_l, old_r);
        if (tr.xf_n > 0) {  // crossfade out of the position we jumped from
          int32_t xl, xr;
          ReadAt(k, tr.xf_ph, xl, xr);
          const int32_t n = tr.xf_n;
          old_l = (old_l * (kXfadeFrames - n) + xl * n) / kXfadeFrames;
          old_r = (old_r * (kXfadeFrames - n) + xr * n) / kXfadeFrames;
          tr.xf_ph = WrapPh(tr.xf_ph + read_step, tr.length);
          --tr.xf_n;
        }
        const int32_t out_l = (old_l * tr.play_gain) >> 15, out_r = (old_r * tr.play_gain) >> 15;
        mix_l += out_l;
        mix_r += out_r;
        {
          const int32_t a = out_l < 0 ? -out_l : out_l, b = out_r < 0 ? -out_r : out_r;
          const int32_t m = a > b ? a : b;
          if (m > tr.block_peak) tr.block_peak = m;
        }
        if (step == kOne && read_step == kOne && !tr.frac && !tr.rev_off) {
          // normal speed: exact, sample-for-sample
          if (tr.rec_gain > 0) {
            SaveForUndo(k, tr.pos);
            int16_t *p = tr.buf + 2 * tr.pos;
            p[0] = Dub(tr, 0, p[0], (il * tr.rec_gain) >> 15);
            p[1] = Dub(tr, 1, p[1], (ir * tr.rec_gain) >> 15);
            tr.dub_active = true;
          } else {
            tr.dub_active = false;
          }
          if (++tr.pos >= tr.length) {
            tr.pos = 0;
            ++tr.wraps;
          }
        } else {
          // keep writing while the record ramp fades out after an overdub
          if (tr.rec_gain > 0) {
            // overdubs go where you hear them (backwards, if reversed in time)
            WriteSweep(k, head, read_step, il, ir, tr.rec_gain, true, tr.length);
          } else {
            tr.dub_active = false;
          }
          const int64_t next = WrapPh(ph + step, tr.length);
          if ((step > 0 && next < ph) || (step < 0 && next > ph)) ++tr.wraps;
          SetPh(tr, next);
        }
        return;
      }
    }
  }

  // Move a playing track's head, crossfading from where it was
  // (the playback-head jump detection crossfades it)
  void JumpTo(Track &tr, uint32_t pos) {
    tr.pos = pos;
    tr.frac = 0;
    tr.anchor = -1;
  }

  // An action was requested now: do it, or wait for the next boundary.
  // `trigger`: from a trigger input (immediate unless trig_quantize_)
  void Request(int k, bool trigger = false) {
    Track &tr = tracks_[k];
    if (!tr.buf || undo_.job || locked_) return;
    if (tr.hidden) {  // looks empty to the player: start afresh
      if (undo_.track == k) undo_ = UndoRecord();
      Erase(k);
    }
    if (tr.armed) {  // second press cancels
      tr.armed = false;
      return;
    }
    if (tr.state == TRACK_CLOSING) return;
    running_ = true;

    const bool quantize = quantize_ != Q_OFF && (!trigger || trig_quantize_);
    if (quantize && clock_.locked) {
      const int32_t unit = UnitTicks();
      const double p = clock_.TickPos(now_);
      const int32_t last = (int32_t)floor(p / unit) * unit;
      const double since = (p - last) * clock_.period;
      // a stop can't land on the boundary the recording started on
      const bool stop_at_start = tr.state == TRACK_RECORDING && tr.synced && last <= tr.start_tick;
      if (since <= grace_frames_ && !stop_at_start) {
        DoAction(k, (uint32_t)since, last);
        return;
      }
      int32_t next = last + unit;
      if (tr.state == TRACK_RECORDING && tr.synced && next <= tr.start_tick) next = tr.start_tick + unit;
      tr.fire_tick = next;
      tr.fire_frame = (int64_t)llround(clock_.FrameOf(next));
      tr.arm_clock = true;
      tr.armed = true;
      return;
    }

    if (quantize && fit_length_ && tr.state != TRACK_RECORDING) {
      const int ref = MasterRef();
      if (ref >= 0) {
        const uint32_t mpos = tracks_[ref].pos % master_length_;
        // just past the loop start (in the direction of travel): act now
        const uint32_t since = speed_ >= 0 ? mpos : master_length_ - 1 - mpos;
        if (since <= grace_frames_ && speed_ >= 0) {
          DoAction(k, mpos, -1);
        } else {
          tr.arm_clock = false;
          tr.wrap_ref = (int8_t)ref;
          tr.wrap_last = mpos;
          tr.armed = true;
        }
        return;
      }
    }
    DoAction(k, 0, -1);
  }

  // Perform the action as if it happened `late` frames ago (on a boundary).
  // `boundary_tick` >= 0 when the boundary is on the MIDI clock grid.
  void DoAction(int k, uint32_t late, int32_t boundary_tick) {
    Track &tr = tracks_[k];
    if (late > preroll_len_) late = preroll_len_;
    switch (tr.state) {
      case TRACK_EMPTY:
        tr.state = TRACK_RECORDING;
        tr.length = 0;
        tr.synced = boundary_tick >= 0;
        tr.start_tick = boundary_tick;
        tr.sync_offset = 0;
        tr.rec_start = now_ - late;
        tr.pos = 0;
        tr.frac = 0;
        tr.xf_n = 0;
        if (late) {
          CopyPreroll(tr, 0, late, false);
          tr.pos = late;
          tr.rec_gain = kUnity;
        } else {
          tr.rec_gain = 0;
        }
        break;
      case TRACK_RECORDING:
        CloseRecording(k, tr.pos - (late < tr.pos ? late : 0), boundary_tick, false);
        break;
      case TRACK_CLOSING:
        break;
      case TRACK_PLAYING:
        tr.state = TRACK_OVERDUBBING;
        NewUndo(UNDO_OVERDUB, k);  // each overdub pass is one undo step
        if (late && tr.length) {
          const uint32_t n = late < tr.length ? late : tr.length;
          const uint32_t from = (tr.pos + tr.length - n) % tr.length;
          CopyPreroll(tr, from, n, true);
          tr.rec_gain = kUnity;
        }
        break;
      case TRACK_OVERDUBBING:
        tr.state = TRACK_PLAYING;
        break;
    }
  }

  // Write the last `n` frames of input into the track starting at index `to`
  // (wrapping at the loop length when overdubbing), with a short fade-in.
  void CopyPreroll(Track &tr, uint32_t to, uint32_t n, bool add) {
    if (!preroll_len_ || !n) return;
    uint32_t r = (preroll_w_ + preroll_len_ - n) % preroll_len_;
    const uint32_t wrap = add ? tr.length : tr.capacity;
    for (uint32_t i = 0; i < n; ++i) {
      const int32_t g = i < 64 ? (int32_t)(i * (kUnity / 64)) : kUnity;
      const int32_t l = (preroll_[2 * r] * g) >> 15, rr = (preroll_[2 * r + 1] * g) >> 15;
      if (add) SaveForUndo((int)(&tr - tracks_), to);
      int16_t *p = tr.buf + 2 * to;
      p[0] = add ? Sat16(p[0] + l) : (int16_t)l;
      p[1] = add ? Sat16(p[1] + rr) : (int16_t)rr;
      if (++r >= preroll_len_) r = 0;
      if (++to >= wrap) to = 0;
    }
  }

  // End the first pass of a recording. `recorded`: frames up to the stop
  // point (the boundary). `stop_tick` >= 0 when stopped on the clock grid.
  void CloseRecording(int k, uint32_t recorded, int32_t stop_tick, bool out_of_tape) {
    Track &tr = tracks_[k];
    if (recorded < 64) {  // too short to be a loop
      Erase(k);
      return;
    }
    if (tr.synced && stop_tick > tr.start_tick && clock_.locked && !out_of_tape) {
      // clock grid: whole units long, using the smoothed tempo
      uint32_t length = (uint32_t)llround((stop_tick - tr.start_tick) * clock_.period);
      if (length > tr.pos) length = tr.pos;
      if (!master_length_) master_length_ = length;
      FinishLoop(k, length);
      return;
    }
    tr.synced = false;
    if (master_length_ == 0 || !fit_length_) {
      // its own length (the first loop still sets the reels' reference)
      if (master_length_ == 0) master_length_ = recorded;
      FinishLoop(k, recorded);
      return;
    }
    // round to the nearest whole number of master loops
    const uint32_t L = master_length_;
    uint32_t loops = (recorded + L / 2) / L;
    if (loops < 1) loops = 1;
    const uint32_t max_loops = tr.capacity / L;
    if (loops > max_loops) loops = max_loops;
    if (loops == 0) {  // master longer than this track can hold
      Erase(k);
      return;
    }
    const uint32_t target = loops * L;
    if (target <= tr.pos || out_of_tape) {
      FinishLoop(k, target);
    } else {
      tr.state = TRACK_CLOSING;
      tr.target = target;
    }
  }

  // Loop is complete at `length` frames; start playing it in phase.
  void FinishLoop(int k, uint32_t length) {
    Track &tr = tracks_[k];
    NewUndo(UNDO_RECORD, k);
    const uint32_t played = tr.pos;  // frames since the recording started
    tr.length = length;
    tr.state = TRACK_PLAYING;
    tr.rec_gain = 0;
    tr.rp_valid = false;
    tr.rev_off = 0;
    tr.anchor = -1;
    tr.last_slice = -1;
    tr.pos = played % length;
    // fade the tail into the seam so the loop point doesn't click
    const uint32_t n = length < kSeamFade ? length : kSeamFade;
    for (uint32_t i = 0; i < n; ++i) {
      int16_t *p = tr.buf + 2 * (length - n + i);
      const int32_t g = (int32_t)((n - i) * kUnity / n);
      p[0] = (int16_t)((p[0] * g) >> 15);
      p[1] = (int16_t)((p[1] * g) >> 15);
    }
  }

  // the speed the motor glides toward (0 when stopped)
  float MotorTarget() const {
    float t = running_ ? speed_set_ * speed_mul_ : 0.0f;
    t = t > kMaxSpeed ? kMaxSpeed : (t < -kMaxSpeed ? -kMaxSpeed : t);
    if (rev_locked_ && t < 0) t = -t;  // in time the tape always runs forward
    return t;
  }

  // Pull synced loops back into phase with the clock if they have drifted.
  void CorrectDrift() {
    // only while the motor is settled at normal speed
    const float set = rev_locked_ && speed_set_ < 0 ? -speed_set_ : speed_set_;
    if (!running_ || speed_ != 1.0f || set != 1.0f || speed_mul_ != 1.0f) return;
    const double p = clock_.TickPos(now_);
    for (int k = 0; k < kTracks; ++k) {
      Track &tr = tracks_[k];
      const float ts = rev_locked_ && tr.speed_eff < 0 ? -tr.speed_eff : tr.speed_eff;
      if (!tr.synced || !tr.has_audio() || !tr.length || ts != 1.0f) continue;
      const double frames = (p - tr.start_tick) * clock_.period - (double)tr.sync_offset;
      int64_t expected = (int64_t)llround(frames) % (int64_t)tr.length;
      if (expected < 0) expected += tr.length;
      int64_t err = (int64_t)tr.pos - expected;
      const int64_t half = tr.length / 2;
      if (err > half) err -= tr.length;
      if (err < -half) err += tr.length;
      if (err > 64 || err < -64) JumpTo(tr, (uint32_t)expected);
    }
  }

  void Clear(int k) {
    Track &tr = tracks_[k];
    tr.armed = false;
    if (undo_.job) return;
    if (tr.has_audio() && !tr.hidden) {
      NewUndo(UNDO_CLEAR, k);
      Hide(k);  // fades out; undo brings it back
    } else if (tr.state == TRACK_RECORDING || tr.state == TRACK_CLOSING) {
      Erase(k);
    }
  }

  void Erase(int k) {
    Track &tr = tracks_[k];
    tr.hidden = false;
    tr.armed = false;
    tr.synced = false;
    tr.state = TRACK_EMPTY;
    tr.length = 0;
    tr.pos = 0;
    tr.frac = 0;
    tr.xf_n = 0;
    tr.rp_valid = false;
    tr.rev_off = 0;
    tr.rec_gain = 0;
    tr.play_gain = 0;
    if (!VisibleTracks()) {
      bool recording = false;
      for (int i = 0; i < kTracks; ++i)
        recording |= tracks_[i].state == TRACK_RECORDING || tracks_[i].state == TRACK_CLOSING;
      if (!recording) master_length_ = 0;
    }
  }
};

}  // namespace tape
