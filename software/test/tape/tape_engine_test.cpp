// Host-side tests for src/tape/TapeEngine.h
//   cd software/test/tape && make
#include "../../src/tape/TapeEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace tape;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); \
  if (_a != _b) { std::printf("FAIL %s:%d  %s == %s  (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, _a, _b); ++failures; } } while (0)

static constexpr uint32_t kCap = 20000;  // frames per track
static constexpr uint32_t kPreroll = 11025;

struct Rig {
  std::vector<int16_t> mem;
  std::vector<int16_t> pre = std::vector<int16_t>(kPreroll * 2, 0);
  std::vector<uint32_t> bits;
  TapeEngine e;
  uint32_t clock = 0;            // frames processed (== e.now())
  std::vector<int16_t> outL, outR;

  // MIDI clock simulation
  bool clocked = false;
  bool pulses = false;           // a pulse clock (OnPulse) instead of MIDI ticks
  double tick_period = 0;        // frames per tick
  double next_tick = 0;          // frame of the next tick
  int jitter = 0;                // +/- frames of delivery jitter
  unsigned rng = 12345;

  explicit Rig(uint32_t cap = kCap)
      : mem((size_t)(kTracks + 1) * cap * 2, 0), bits(TapeEngine::UndoBitmapWords(cap)) {
    e.Init(mem.data(), cap, pre.data(), kPreroll, 44100, bits.data());
    e.Apply({CMD_MONITOR, 0, 0});
  }
  void StartClock(double bpm, int jit = 0, bool send_start = true) {
    clocked = true;
    tick_period = 44100.0 * 60.0 / bpm / 24.0;
    next_tick = clock;
    jitter = jit;
    if (send_start) e.OnClockStart();
  }
  void StartPulses(double bpm, int ppqn) {
    Do(CMD_PULSE, 0, ppqn);
    clocked = pulses = true;
    tick_period = 44100.0 * 60.0 / bpm / ppqn;
    next_tick = clock;
  }
  int Jit() {
    if (!jitter) return 0;
    rng = rng * 1103515245u + 12345u;
    return (int)((rng >> 16) % (2 * jitter + 1)) - jitter;
  }
  // input signal: a deterministic function of absolute time and a "voice"
  static int16_t Sig(uint32_t t, int voice) {
    if (voice == kDC) return 1000;
    if (voice == kLoud) return 30000;
    if (voice == kNyquist) return (t & 1) ? 10000 : -10000;
    if (voice == kNoise) { uint32_t h = t * 2654435761u; h ^= h >> 15; return (int16_t)((h % 20000) - 10000); }
    if (voice == kSine) return (int16_t)lrint(10000.0 * std::sin(2.0 * M_PI * t / 200.0));
    return (int16_t)(((t * 7 + voice * 1000) % 2000) - 1000);
  }
  static constexpr int kDC = 100, kSine = 200, kLoud = 300, kNyquist = 400, kNoise = 500;

  // run n frames, feeding signal `voice` (or silence if voice < 0)
  void Run(uint32_t n, int voice = -1) {
    std::vector<int16_t> il(n), ir(n);
    for (uint32_t i = 0; i < n; ++i) {
      il[i] = voice < 0 ? 0 : Sig(clock + i, voice);
      ir[i] = voice < 0 ? 0 : (int16_t)-Sig(clock + i, voice);
    }
    outL.assign(n, 0); outR.assign(n, 0);
    // in blocks of 128 like the Teensy audio library
    for (uint32_t i = 0; i < n; i += 128) {
      const int m = (int)((n - i) < 128 ? (n - i) : 128);
      // deliver ticks that happened before the end of this block
      while (clocked && next_tick < clock + i + m) {
        if (pulses) e.OnPulse(next_tick + Jit());
        else e.OnClockTick(next_tick + Jit());
        next_tick += tick_period;
      }
      e.Process(il.data() + i, ir.data() + i, outL.data() + i, outR.data() + i, m);
    }
    clock += n;
  }
  void Do(CommandType c, int track, int32_t arg = 0) { e.Apply({c, (uint8_t)track, arg}); }
};

static void TestFirstLoopSetsMaster() {
  Rig r;
  r.Run(100);
  const uint32_t start = r.clock;
  r.Do(CMD_ACTION, 0);         // record
  CHECK_EQ(r.e.track(0).state, TRACK_RECORDING);
  r.Run(1000, 0);
  r.Do(CMD_ACTION, 0);         // close
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  CHECK_EQ(r.e.track(0).length, 1000);
  CHECK_EQ(r.e.master_length(), 1000);

  // one full pass of playback, input silent: output == recording
  r.Run(1000);
  int mismatches = 0;
  for (uint32_t i = 100; i < 1000 - kSeamFade; ++i) {  // skip ramps/fades
    if (r.outL[i] != Rig::Sig(start + i, 0)) ++mismatches;
    if (r.outR[i] != -Rig::Sig(start + i, 0)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
  // the seam is faded: last sample of the loop is (nearly) silent
  CHECK(std::abs(r.outL[999]) < 20);
}

static void TestRoundDownKeepsPhase() {
  Rig r;
  r.Do(CMD_FIT_LENGTH, 0, 1);         // rounding to the first loop
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);  // master = 1000
  r.Run(250);
  const uint32_t start = r.clock;
  r.Do(CMD_ACTION, 1);
  r.Run(2300, 1);                 // a bit late: rounds to 2 loops
  r.Do(CMD_ACTION, 1);
  CHECK_EQ(r.e.track(1).state, TRACK_PLAYING);
  CHECK_EQ(r.e.track(1).length, 2000);
  CHECK_EQ(r.e.track(1).pos, 300);  // carries on where the tape is

  // mute track 0, listen to track 1 for a full loop: each sample plays at
  // the same phase it was recorded at
  r.Do(CMD_MUTE, 0, 1);
  r.Run(200);                     // let the mute ramp finish
  r.Run(2000);
  int mismatches = 0;
  for (uint32_t i = 0; i < 2000; ++i) {
    const uint32_t t = r.clock - 2000 + i;
    const uint32_t idx = (t - start) % 2000;
    if (idx < 100 || idx >= 2000 - kSeamFade) continue;
    if (r.outL[i] != Rig::Sig(start + idx, 1)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
}

static void TestRoundUpRecordsToTheLine() {
  Rig r;
  r.Do(CMD_FIT_LENGTH, 0, 1);         // rounding to the first loop
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_ACTION, 2);
  r.Run(1700, 2);                 // early: rounds up to 2 loops
  r.Do(CMD_ACTION, 2);
  CHECK_EQ(r.e.track(2).state, TRACK_CLOSING);
  r.Run(299, 2);
  CHECK_EQ(r.e.track(2).state, TRACK_CLOSING);
  r.Run(1, 2);
  CHECK_EQ(r.e.track(2).state, TRACK_PLAYING);
  CHECK_EQ(r.e.track(2).length, 2000);
  CHECK_EQ(r.e.track(2).pos, 0);
}

static void TestOverdubAdds() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  const int16_t before = r.mem[2 * 500];
  r.Do(CMD_ACTION, 0);            // overdub
  CHECK_EQ(r.e.track(0).state, TRACK_OVERDUBBING);
  const uint32_t od_start = r.clock;
  r.Run(1000, 3);
  r.Do(CMD_ACTION, 0);            // back to play
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  // sample 500 of the loop was written at od_start + 500 (pos was 0)
  const int expected = before + Rig::Sig(od_start + 500, 3);
  CHECK_EQ(r.mem[2 * 500], expected);
}

static void TestClearFadesThenResetsMaster() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Run(500);
  r.Do(CMD_CLEAR, 0);
  CHECK(!r.e.track(0).visible());
  CHECK_EQ(r.e.master_length(), 0);
  r.Run(128);
  CHECK_EQ(r.e.track(0).play_gain, 0);   // faded out
}

static void TestOutOfTapeClosesLoop() {
  Rig r;
  r.Do(CMD_ACTION, 0);
  r.Run(kCap + 500, 0);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  CHECK(r.e.track(0).length + 2 >= kCap && r.e.track(0).length <= kCap);
}

static void TestMonitorAndTransport() {
  Rig r;
  r.Do(CMD_MONITOR, 0, 1);
  r.Run(10, 0);
  CHECK_EQ(r.outL[5], Rig::Sig(r.clock - 10 + 5, 0));
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_TRANSPORT, 0, 0);
  r.Run(200);
  const uint32_t pos = r.e.track(0).pos;
  r.Run(200);
  CHECK_EQ(r.e.track(0).pos, pos);  // tape stopped
  CHECK_EQ(r.outL[100], 0);
}


// ---------- Phase 2: sync ----------


static void TestClockLocks() {
  Rig r;
  r.StartClock(120.0, 40);
  r.Run(44100);
  CHECK(r.e.clock_locked());
  const float bpm = r.e.bpm();
  CHECK(bpm > 119.5f && bpm < 120.5f);
}

static void TestQuantisedRecordStartsAndStopsOnBeats() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 40);
  r.Run(44100);                        // 2 beats: locked, at beat 2.0
  r.Run(10000);                        // well past the grace window
  r.Do(CMD_ACTION, 0);
  CHECK(r.e.track(0).armed);
  CHECK_EQ(r.e.track(0).state, TRACK_EMPTY);
  r.Run(20000);                        // beat 3 passes at frame 66150
  CHECK_EQ(r.e.track(0).state, TRACK_RECORDING);
  const long long started = (long long)r.clock - r.e.track(0).pos;
  CHECK(std::llabs(started - 66150) <= 8);

  r.Run(30000);                        // into beat 4
  r.Do(CMD_ACTION, 0);                 // stop: lands on beat 5 (frame 110250)
  CHECK(r.e.track(0).armed);
  r.Run(20000);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  CHECK(std::llabs((long long)r.e.track(0).length - 44100) <= 8);   // 2 beats
  CHECK(r.e.track(0).synced);
}

static void TestGraceWindowRecordsFromTheBeat() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 0);
  r.Run(44100 + 1000);                 // 1000 frames after beat 2
  const uint32_t beat = 44100;
  r.Do(CMD_ACTION, 0);
  r.Run(1, 5);
  CHECK_EQ(r.e.track(0).state, TRACK_RECORDING);
  CHECK(std::llabs((long long)r.e.track(0).pos - 1001) <= 4);
  // the start of the take is the audio from the beat (pre-roll), after the
  // 64-frame fade-in. The rig fed silence before, so record a known signal:
  Rig q(200000);
  q.Do(CMD_QUANTIZE, 0, Q_BEAT);
  q.StartClock(120.0, 0);
  q.Run(beat + 1000, 7);               // signal 7 playing the whole time
  q.Do(CMD_ACTION, 0);
  q.Run(128, 7);
  int mismatches = 0;
  const long long start = (long long)q.clock - q.e.track(0).pos;
  for (uint32_t i = 64; i < 900; ++i) {
    if (q.mem[2 * i] != Rig::Sig((uint32_t)(start + i), 7)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
  CHECK(std::llabs(start - (long long)beat) <= 4);
}

static void TestSyncedLoopStaysInPhase() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 60);
  r.Run(44100);
  r.Do(CMD_ACTION, 0);                 // within grace of beat 2
  r.Run(30000, 2);
  r.Do(CMD_ACTION, 0);                 // stop on beat 4
  r.Run(20000, 2);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  // run 40 beats with jittered clock; position must track the clock
  int worst = 0;
  for (int b = 0; b < 40; ++b) {
    r.Run(22050);
    const double p = r.e.clock().TickPos(r.e.now());
    const double frames = (p - r.e.track(0).start_tick) * r.e.clock().period;
    long long expected = llround(frames) % r.e.track(0).length;
    long long err = (long long)r.e.track(0).pos - expected;
    if (err > (long long)r.e.track(0).length / 2) err -= r.e.track(0).length;
    if (err < -(long long)r.e.track(0).length / 2) err += r.e.track(0).length;
    if (std::llabs(err) > worst) worst = (int)std::llabs(err);
  }
  CHECK(worst <= 130);
}

static void TestMidiStartRestartsLoops() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 0);
  r.Run(44100);
  r.Do(CMD_ACTION, 0); r.Run(30000, 2); r.Do(CMD_ACTION, 0); r.Run(20000);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  r.Run(12345);
  r.e.OnClockStart();                  // DAW hits play again
  r.next_tick = r.clock;               // next tick is the downbeat
  r.Run(256);
  CHECK(r.e.track(0).pos < 400);
}

static void TestClockLossFallsBackToFree() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 0);
  r.Run(44100);
  CHECK(r.e.clock_locked());
  r.clocked = false;                   // cable pulled
  r.Run(3 * 44100);
  CHECK(!r.e.clock_locked());
}

static void TestFreeQuantiseWaitsForMasterLoop() {
  Rig r;
  r.Do(CMD_FIT_LENGTH, 0, 1);         // rounding to the first loop
  r.Do(CMD_QUANTIZE, 0, Q_BAR);
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);  // master 1000, immediate
  CHECK_EQ(r.e.master_length(), 1000);
  r.Run(500);                          // master at 500: outside grace? (grace 6615 > 1000)
  // grace is 150 ms, longer than this tiny loop, so it acts immediately as
  // if on the loop start: pos == frames since the loop came round
  r.Do(CMD_ACTION, 1);
  CHECK_EQ(r.e.track(1).state, TRACK_RECORDING);
  CHECK_EQ(r.e.track(1).pos, 500);
}

static void TestFreeQuantiseArmsForLongLoops() {
  Rig r(200000);
  r.Do(CMD_FIT_LENGTH, 0, 1);         // rounding to the first loop
  r.Do(CMD_QUANTIZE, 0, Q_BAR);
  r.Do(CMD_ACTION, 0); r.Run(40000, 0); r.Do(CMD_ACTION, 0);  // master 40000
  r.Run(20000);
  r.Do(CMD_ACTION, 1);
  CHECK(r.e.track(1).armed);
  r.Run(19999);
  CHECK_EQ(r.e.track(1).state, TRACK_EMPTY);
  r.Run(2);
  CHECK_EQ(r.e.track(1).state, TRACK_RECORDING);
  CHECK(r.e.track(1).pos <= 2);
}

// ---------- Phase 3: undo ----------

// copy of track 0's loop audio
static std::vector<int16_t> Snapshot(const Rig &r, int k = 0) {
  const uint32_t len = r.e.track(k).length;
  const int16_t *b = r.e.track(k).buf;
  return std::vector<int16_t>(b, b + 2 * len);
}

// what the track sounds like for one loop (other tracks muted by caller)
static std::vector<int16_t> Listen(Rig &r, int k = 0) {
  const uint32_t len = r.e.track(k).length;
  const uint32_t start_pos = r.e.track(k).pos;
  r.Run(len);
  std::vector<int16_t> heard(2 * len);
  for (uint32_t i = 0; i < len; ++i) {
    const uint32_t idx = (start_pos + i) % len;
    heard[2 * idx] = r.outL[i];
    heard[2 * idx + 1] = r.outR[i];
  }
  return heard;
}

static void TestUndoOverdubIsInstantAndRedoable() {
  // long enough that the swap takes many blocks (40000 frames = 2500 chunks)
  Rig r(50000);
  r.Do(CMD_ACTION, 0); r.Run(40000, 0); r.Do(CMD_ACTION, 0);
  r.Run(20000);
  const std::vector<int16_t> original = Snapshot(r);
  const std::vector<int16_t> heard_before = Listen(r);

  r.Do(CMD_ACTION, 0);                  // overdub 1.5 passes
  r.Run(50000, 3);
  r.Do(CMD_ACTION, 0);
  r.Run(200);                           // ramp out
  CHECK(r.e.track(0).pos > 30000);      // playing far ahead of the swap cursor
  const std::vector<int16_t> dubbed = Snapshot(r);
  CHECK(dubbed != original);

  r.Do(CMD_UNDO, 0);
  // straight after undo, before the swap finishes, playback is the original
  const std::vector<int16_t> heard_undo = Listen(r);
  CHECK(heard_undo == heard_before);
  CHECK(!r.e.undo_busy());
  CHECK(Snapshot(r) == original);

  r.Do(CMD_UNDO, 0);                    // redo
  const std::vector<int16_t> heard_redo = Listen(r);
  CHECK(Snapshot(r) == dubbed);
  int diffs = 0;  // what we hear after redo is the dubbed loop
  for (size_t i = 0; i < dubbed.size(); ++i) diffs += heard_redo[i] != dubbed[i];
  CHECK(diffs < 300);                   // allow the seam fade region
}

static void TestUndoNewLoopAndRedo() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_ACTION, 1); r.Run(2000, 1); r.Do(CMD_ACTION, 1);
  CHECK(r.e.track(1).visible());
  r.Do(CMD_UNDO, 0);
  CHECK(!r.e.track(1).visible());
  CHECK_EQ(r.e.master_length(), 1000);  // track 0 still sets the length
  r.Run(777);
  r.Do(CMD_UNDO, 0);                    // redo: back, and still in phase
  CHECK(r.e.track(1).visible());
  CHECK_EQ(r.e.track(1).pos % 1000, r.e.track(0).pos);
}

static void TestUndoClearRestoresMaster() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_CLEAR, 0);
  CHECK_EQ(r.e.master_length(), 0);
  r.Do(CMD_UNDO, 0);
  CHECK(r.e.track(0).visible());
  CHECK_EQ(r.e.master_length(), 1000);
}

static void TestNewRecordingOverHiddenLoop() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_CLEAR, 0);
  r.Do(CMD_ACTION, 0);                  // a cleared track records afresh
  CHECK_EQ(r.e.track(0).state, TRACK_RECORDING);
  r.Run(3000, 1);
  r.Do(CMD_ACTION, 0);
  CHECK_EQ(r.e.track(0).length, 3000);  // free: new master
  CHECK_EQ(r.e.master_length(), 3000);
}

static void TestUndoDuringRecordingAbandonsIt() {
  Rig r;
  r.Do(CMD_ACTION, 2); r.Run(500, 0);
  r.Do(CMD_UNDO, 0);
  CHECK_EQ(r.e.track(2).state, TRACK_EMPTY);
}

static void TestClearingAnotherTrackDropsOldUndo() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_ACTION, 1); r.Run(1000, 1); r.Do(CMD_ACTION, 1);
  r.Do(CMD_CLEAR, 0);
  r.Do(CMD_CLEAR, 1);                   // clearing B forgets A for good
  CHECK_EQ(r.e.track(0).state, TRACK_EMPTY);
  r.Do(CMD_UNDO, 0);
  CHECK(r.e.track(1).visible());
  CHECK(!r.e.track(0).visible());
}

// ---------- Phase 4: varispeed ----------

static double SineAt(double x) { return 10000.0 * std::sin(2.0 * M_PI * x / 200.0); }

// record a 2000-frame sine loop on track 0, recording started at frame 0
static void RecordSine(Rig &r) {
  r.Do(CMD_ACTION, 0); r.Run(2000, Rig::kSine); r.Do(CMD_ACTION, 0);
}

static void TestHalfSpeedPlaybackInterpolates() {
  Rig r;
  RecordSine(r);
  r.Run(500);                          // past the 64-frame fade-in
  r.Do(CMD_SPEED, 0, 500);
  const uint32_t p0 = r.e.track(0).pos;
  r.Run(1000);
  CHECK_EQ(r.e.track(0).pos, (p0 + 500) % 2000);
  double worst = 0;
  for (int j = 0; j < 1000; ++j) {
    const double x = p0 + j * 0.5;      // loop index being played
    if (std::fmod(x, 2000.0) > 1800) continue;  // seam fade
    worst = std::max(worst, std::fabs(r.outL[j] - SineAt(x)));
  }
  CHECK(worst < 150);                  // Hermite on a 200-frame sine
}

static void TestReversePlaysBackwards() {
  Rig r;
  r.Do(CMD_REVERSE_MODE, 0, 0);        // free: the whole tape runs backwards
  RecordSine(r);
  r.Run(500);
  r.Do(CMD_SPEED, 0, -1000);
  const uint32_t p0 = r.e.track(0).pos;
  r.Run(300);
  CHECK_EQ(r.e.track(0).pos, (p0 + 2000 - 300) % 2000);
  int mismatches = 0;
  for (int j = 0; j < 300; ++j) {
    const int idx = ((int)p0 - j + 2000) % 2000;
    if (idx < 64 || idx > 1872) continue;
    if (r.outL[j] != Rig::Sig(idx, Rig::kSine)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
}

static void TestRecordAtHalfSpeedRaisesPitch() {
  Rig r;
  r.Do(CMD_SPEED, 0, 500);
  r.Do(CMD_ACTION, 0); r.Run(4000, Rig::kSine); r.Do(CMD_ACTION, 0);
  CHECK(r.e.track(0).length >= 1999 && r.e.track(0).length <= 2001);
  // played back at 1x the 200-frame sine now has a 100-frame period
  double worst = 0;
  for (uint32_t i = 100; i < 1800; ++i) {
    const double expect = SineAt(2.0 * i);
    worst = std::max(worst, std::fabs(r.mem[2 * i] - expect));
  }
  CHECK(worst < 1500);                 // linear-interpolated write of a fast sine
}

static void TestOverdubAtSpeedLeavesNoGaps() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(3000); r.Do(CMD_ACTION, 0);  // silent loop
  r.Do(CMD_SPEED, 0, 1500);
  r.Do(CMD_ACTION, 0);                 // overdub DC at 1.5x
  r.Run(2500, Rig::kDC);               // > one pass of the loop
  r.Do(CMD_ACTION, 0);
  r.Run(100);
  int gaps = 0;
  for (uint32_t i = 0; i < 3000; ++i) {
    const int v = r.mem[2 * i];
    if (v < 900 || v > 2100) ++gaps;   // 1000, or 2000 where the passes overlap
  }
  CHECK(gaps < 80);                    // only the ramp-in / ramp-out
}

static void TestMotorGlidesAndStops() {
  Rig r;
  RecordSine(r);
  r.Do(CMD_MOTOR, 0, 2000);            // 2 speed units per second
  r.Do(CMD_TRANSPORT, 0, 0);           // tape stop
  r.Run(11025);                        // 0.25 s
  CHECK(std::fabs(r.e.speed() - 0.5f) < 0.01f);
  r.Run(22050);
  CHECK_EQ(r.e.speed(), 0.0f);
  const uint32_t pos = r.e.track(0).pos;
  r.Run(500);
  CHECK_EQ(r.e.track(0).pos, pos);
  CHECK_EQ(r.outL[499], 0);            // silent when stopped
  r.Do(CMD_TRANSPORT, 0, 1);
  r.Run(22050);
  CHECK_EQ(r.e.speed(), 1.0f);
}

static void TestFreeQuantiseInReverse() {
  Rig r(200000);
  r.Do(CMD_REVERSE_MODE, 0, 0);
  r.Do(CMD_FIT_LENGTH, 0, 1);         // rounding to the first loop
  r.Do(CMD_QUANTIZE, 0, Q_BAR);
  r.Do(CMD_ACTION, 0); r.Run(40000, 0); r.Do(CMD_ACTION, 0);
  r.Run(20000);
  r.Do(CMD_SPEED, 0, -1000);
  r.Do(CMD_ACTION, 0);                 // overdub, armed for the loop start
  CHECK(r.e.track(0).armed);
  r.Run(19000);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  r.Run(2000);                         // passes 0 going backwards
  CHECK_EQ(r.e.track(0).state, TRACK_OVERDUBBING);
}

static void TestSyncedLoopResyncsAfterVarispeed() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 0);
  r.Run(44100);
  r.Do(CMD_ACTION, 0); r.Run(30000, 2); r.Do(CMD_ACTION, 0); r.Run(20000);
  CHECK(r.e.track(0).synced);
  r.Do(CMD_SPEED, 0, 900);
  r.Run(30000);                        // drifts out of phase
  r.Do(CMD_SPEED, 0, 1000);
  r.Run(2000);                         // a couple of ticks
  const double p = r.e.clock().TickPos(r.e.now());
  long long expected = llround((p - r.e.track(0).start_tick) * r.e.clock().period) % r.e.track(0).length;
  long long err = (long long)r.e.track(0).pos - expected;
  if (err > 22050) err -= 44100;
  if (err < -22050) err += 44100;
  CHECK(std::llabs(err) <= 64);
}

// ---------- Phase 5: tape character ----------

static void TestFeedbackDecaysOldLayer() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(3000, Rig::kDC); r.Do(CMD_ACTION, 0);
  r.e.Apply({CMD_FX, FX_FEEDBACK, 500});
  r.Do(CMD_ACTION, 0);                 // overdub silence for one pass
  r.Run(3000);
  r.Do(CMD_ACTION, 0);
  r.Run(200);
  CHECK(std::abs(r.mem[2 * 1500] - 500) <= 2);
}

static void TestStackedOverdubsSaturateNotWrap() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(3000, Rig::kLoud); r.Do(CMD_ACTION, 0);
  r.Do(CMD_ACTION, 0); r.Run(3000, Rig::kLoud); r.Do(CMD_ACTION, 0);
  r.Run(200);
  const int v = r.mem[2 * 1500];
  CHECK(v > 30000 && v < 32000);       // soft-compressed toward full scale, not clipped
}

static void TestWowMovesPlaybackNotTape() {
  Rig plain, wow;
  wow.e.Apply({CMD_FX, FX_WOW, 1000});
  for (Rig *r : {&plain, &wow}) {
    r->Do(CMD_ACTION, 0); r->Run(20000 - 100, Rig::kSine); r->Do(CMD_ACTION, 0);
    r->Run(30000);
  }
  CHECK_EQ(plain.e.track(0).pos, wow.e.track(0).pos);  // tape position untouched
  int diffs = 0;
  for (uint32_t i = 0; i < 30000; ++i) diffs += std::abs(plain.outL[i] - wow.outL[i]) > 200;
  CHECK(diffs > 1000);                 // but it sounds different
}

static void TestScrambleCrossfadesAndKeepsTapePosition() {
  Rig r;
  RecordSine(r);
  r.Do(CMD_MOD, 0, MOD_SCRAMBLE);
  r.Do(CMD_MOD_AMOUNT, 0, 1000);       // always pick a random slice
  int jumps = 0;
  for (int i = 0; i < 4000; ++i) {
    r.Run(1);
    jumps += r.e.track(0).xf_n == kXfadeFrames - 1;
  }
  CHECK(jumps >= 4);                   // crossfaded jumps at slice boundaries
  CHECK_EQ(r.e.track(0).pos, (2000 + 4000) % 2000 + 0);  // true position unchanged
}

static void TestStutterRepeatsAWindow() {
  Rig r(50000);
  r.Do(CMD_ACTION, 0); r.Run(32000, Rig::kNoise); r.Do(CMD_ACTION, 0);  // no repeats
  r.Do(CMD_MOD, 0, MOD_STUTTER);
  r.Do(CMD_STUTTER_DIV, 0, 4);         // 1/16 of the loop = 2000 frames
  r.Run(3000);                         // settle into the window
  r.Run(4000);
  int diffs = 0;
  for (int j = 100; j < 1900; ++j) diffs += r.outL[j] != r.outL[j + 2000];
  CHECK_EQ(diffs, 0);                  // the same 2000 frames, again
}

static void TestToneDullsTheTop() {
  Rig plain, dull;
  dull.e.Apply({CMD_FX, FX_TONE, 1000});
  long long e_plain = 0, e_dull = 0;
  for (Rig *r : {&plain, &dull}) {
    r->Do(CMD_ACTION, 0); r->Run(3000, Rig::kNyquist); r->Do(CMD_ACTION, 0);
    r->Run(2000);
  }
  for (uint32_t i = 500; i < 1500; ++i) {
    e_plain += std::llabs(plain.outL[i]);
    e_dull += std::llabs(dull.outL[i]);
  }
  CHECK(e_dull * 20 < e_plain);        // > 26 dB down at Nyquist
}

static void TestGenerationLossDullsOldLayers() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(3000, Rig::kNyquist); r.Do(CMD_ACTION, 0);
  r.e.Apply({CMD_FX, FX_GENLOSS, 1000});
  r.Do(CMD_ACTION, 0); r.Run(3000); r.Do(CMD_ACTION, 0);   // one silent pass
  r.Run(200);
  CHECK(std::abs(r.mem[2 * 1500]) < 3000);  // was +/-10000
}

static void TestHissOnlyWithTape() {
  Rig r;
  r.e.Apply({CMD_FX, FX_HISS, 1000});
  r.Run(1000);
  int loud = 0;
  for (int j = 0; j < 1000; ++j) loud += r.outL[j] != 0;
  CHECK_EQ(loud, 0);                   // no tape, no hiss
  r.Do(CMD_ACTION, 0); r.Run(2000); r.Do(CMD_ACTION, 0);   // silent loop
  r.Run(1000);
  for (int j = 0; j < 1000; ++j) loud += r.outL[j] != 0;
  CHECK(loud > 500);
}

// ---------- Phase 6: CV ----------

static void TestCvSpeedIsVoltPerOctave() {
  Rig r;
  RecordSine(r);
  Mods m;
  m.speed_mul = 0.5f;                  // -1 V
  r.e.SetMods(m);
  const uint32_t p0 = r.e.track(0).pos;
  r.Run(1000);
  CHECK_EQ(r.e.track(0).pos, (p0 + 500) % 2000);
}

static void TestCvLevelAndFx() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(3000, Rig::kDC); r.Do(CMD_ACTION, 0);
  r.Run(3000);
  Mods m;
  m.level_add[0] = -kUnity / 2;
  r.e.SetMods(m);
  r.Run(500);
  CHECK(std::abs(r.outL[400] - 500) <= 2);  // half level
  Mods m2;
  m2.fx_add[FX_TONE] = 1000;
  r.e.SetMods(m2);
  CHECK_EQ(r.e.fx(FX_TONE), 1000);
}

static void TestEnvelopeAndWrapsForCvOuts() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, Rig::kLoud); r.Do(CMD_ACTION, 0);
  r.Run(512);
  CHECK(r.e.track(0).env > 25000);
  const uint32_t w = r.e.track(0).wraps;
  r.Run(2000);
  CHECK_EQ(r.e.track(0).wraps, w + 2);
  r.Do(CMD_MUTE, 0, 1);
  r.Run(44100);
  CHECK(r.e.track(0).env < 100);       // released
}

// ---------- Phase 7: loading ----------

static void TestResetLoadAndLock() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_LOCK, 0, 1);
  r.Do(CMD_RESET_ALL, 0);
  CHECK_EQ(r.e.track(0).state, TRACK_EMPTY);
  r.Do(CMD_ACTION, 1);                 // locked: ignored
  CHECK_EQ(r.e.track(1).state, TRACK_EMPTY);
  for (int i = 0; i < 500; ++i) { r.mem[2 * i] = 777; r.mem[2 * kCap * 2 + 2 * i] = 555; }
  r.Do(CMD_LOADED, 0, 500);
  r.Do(CMD_LOADED, 2, 1000);
  r.Do(CMD_LOCK, 0, 0);
  CHECK_EQ(r.e.master_length(), 500);
  r.Do(CMD_MUTE, 2, 1);
  r.Run(300);
  CHECK_EQ(r.outL[200], 777);
  CHECK_EQ(r.e.track(0).pos, r.e.track(2).pos);  // started together
  CHECK_EQ(r.e.undo_kind(), UNDO_NONE);
}

// ---------- own lengths, immediate triggers ----------

static void TestEachTrackKeepsItsOwnLength() {
  Rig r;
  r.Do(CMD_QUANTIZE, 0, Q_BAR);        // no clock: still immediate
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Run(333);
  r.Do(CMD_ACTION, 1);
  CHECK_EQ(r.e.track(1).state, TRACK_RECORDING);
  r.Run(2345, 1);
  r.Do(CMD_ACTION, 1);
  CHECK_EQ(r.e.track(1).state, TRACK_PLAYING);
  CHECK_EQ(r.e.track(1).length, 2345);
  CHECK_EQ(r.e.track(0).length, 1000);
  CHECK_EQ(r.e.track(1).pos, 0);
}

static void TestTriggersAreImmediateUnderClock() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BAR);
  r.StartClock(120.0, 0);
  r.Run(44100 + 10000);
  r.e.Apply({CMD_ACTION, 0, 1});       // from TR1
  CHECK_EQ(r.e.track(0).state, TRACK_RECORDING);
  r.Run(12345, 0);
  r.e.Apply({CMD_ACTION, 0, 1});
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  CHECK_EQ(r.e.track(0).length, 12345);
  r.Do(CMD_ACTION, 1);                 // Z still waits for the bar
  CHECK(r.e.track(1).armed);
  r.Do(CMD_TRIG_QUANTIZE, 0, 1);
  r.e.Apply({CMD_ACTION, 2, 1});       // and triggers can too
  CHECK(r.e.track(2).armed);
}

// ---------- crusher, stutter position, track speed ----------

static void TestBitsAndRateCrush() {
  Rig plain, crushed;
  crushed.e.Apply({CMD_FX, FX_BITS, 1000});  // 15 bits gone
  for (Rig *r : {&plain, &crushed}) {
    r->Do(CMD_ACTION, 0); r->Run(4000, Rig::kSine); r->Do(CMD_ACTION, 0);
    r->Run(20000);
  }
  double p2 = 0, c2 = 0, mean = 0;
  int differ = 0;
  for (int j = 10000; j < 20000; ++j) {
    p2 += (double)plain.outL[j] * plain.outL[j];
    c2 += (double)crushed.outL[j] * crushed.outL[j];
    mean += crushed.outL[j];
    differ += std::abs(plain.outL[j] - crushed.outL[j]) > 1000;
  }
  CHECK(differ > 2000);                // it's crushed
  CHECK(c2 <= p2 * 1.2);               // but no louder (level matched)
  CHECK(c2 >= p2 * 0.2);               // and not silent
  CHECK(std::fabs(mean / 10000) < 300);  // and no DC offset

  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(4000, Rig::kSine); r.Do(CMD_ACTION, 0);
  r.e.Apply({CMD_FX, FX_RATE, 1000});  // hold each sample 16x
  r.Run(1000);
  int changes = 0;
  for (int j = 1; j < 1000; ++j) changes += r.outL[j] != r.outL[j - 1];
  CHECK(changes <= 1000 / 16 + 2);
  CHECK(changes >= 1000 / 16 - 2);
}

static void TestWowAtFullIsSeasick() {
  // at 100% the playback head swings by hundreds of frames (~5% pitch)
  Rig r(100000);
  r.e.Apply({CMD_FX, FX_WOW, 1000});
  r.Do(CMD_ACTION, 0); r.Run(90000, Rig::kSine); r.Do(CMD_ACTION, 0);
  long long most = 0;
  for (int i = 0; i < 48000; i += 64) {
    r.Run(64);
    const long long d = (long long)(r.e.track(0).prev_rp >> 32) - (long long)r.e.track(0).pos;
    most = std::max(most, std::llabs(d));
  }
  CHECK(most > 500);
}

static void TestStutterPositionPicksTheWindow() {
  Rig r(70000);
  r.Do(CMD_ACTION, 0); r.Run(64000, Rig::kNoise); r.Do(CMD_ACTION, 0);
  const uint32_t start = 0;  // recording started at frame 0: loop index i = input at i
  r.Do(CMD_MOD, 0, MOD_STUTTER);
  r.Do(CMD_STUTTER_DIV, 0, 6);         // 1/64 = 1000 frames
  r.Do(CMD_STUTTER_POS, 0, 37);        // window 37: loop frames 37000..37999
  r.Run(3000);
  int mismatches = 0;
  for (int j = 0; j < 3000; ++j) {
    const uint32_t ph = (r.e.track(0).pos + 64000 - 3000 + j) % 64000;
    const uint32_t idx = 37000 + ph % 1000;
    const int rel = ph % 1000;
    if (rel < 100 || rel > 900 || j < 100) continue;   // crossfades at the wrap
    if (r.outL[j] != Rig::Sig(start + idx, Rig::kNoise)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
}

static void TestCvScrubsTheStutterWindow() {
  Rig r(70000);
  r.Do(CMD_ACTION, 0); r.Run(64000, Rig::kNoise); r.Do(CMD_ACTION, 0);
  r.Do(CMD_MOD, 0, MOD_STUTTER);
  r.Do(CMD_STUTTER_DIV, 0, 3);         // 1/8 = 8000 frames
  r.Do(CMD_STUTTER_POS, 0, 1);
  r.Run(128);
  CHECK_EQ(r.e.track(0).anchor >> 32, 8000);
  Mods m;
  m.stutter_pos_add[0] = 0.5f;         // half the loop further on: window 5
  r.e.SetMods(m);
  CHECK_EQ(r.e.track(0).anchor >> 32, 40000);
}

static void TestTrackSpeedRidesOnGlobal() {
  Rig r;
  r.Do(CMD_REVERSE_MODE, 0, 0);        // free reverse: positions run backwards
  r.Do(CMD_ACTION, 0); r.Run(2000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_ACTION, 1); r.Run(2000, 1); r.Do(CMD_ACTION, 1);
  r.Do(CMD_TRACK_SPEED, 1, 500);       // B at half speed
  const uint32_t a0 = r.e.track(0).pos, b0 = r.e.track(1).pos;
  r.Run(1000);
  CHECK_EQ(r.e.track(0).pos, (a0 + 1000) % 2000);
  CHECK_EQ(r.e.track(1).pos, (b0 + 500) % 2000);
  r.Do(CMD_SPEED, 0, 2000);            // global 2x: A at 2x, B at 1x
  const uint32_t a1 = r.e.track(0).pos, b1 = r.e.track(1).pos;
  r.Run(1000);
  CHECK_EQ(r.e.track(0).pos, (a1 + 2000) % 2000);
  CHECK_EQ(r.e.track(1).pos, (b1 + 1000) % 2000);
  r.Do(CMD_TRACK_SPEED, 1, -1000);     // B reversed
  const uint32_t b2 = r.e.track(1).pos;
  r.Run(100);
  CHECK_EQ(r.e.track(1).pos, (b2 + 2000 - 200) % 2000);
  Mods m;
  m.track_speed_mul[0] = 0.5f;         // CV halves A
  r.e.SetMods(m);
  const uint32_t a3 = r.e.track(0).pos;
  r.Run(100);
  CHECK_EQ(r.e.track(0).pos, (a3 + 100) % 2000);
}

static void TestRecordingFollowsTrackSpeed() {
  Rig r;
  r.Do(CMD_TRACK_SPEED, 2, 500);
  r.Do(CMD_ACTION, 2); r.Run(4000, Rig::kSine); r.Do(CMD_ACTION, 2);
  CHECK(r.e.track(2).length >= 1999 && r.e.track(2).length <= 2001);
}

// ---------- reset ----------

static void TestResetToTop() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);
  r.Run(300);
  r.Do(CMD_ACTION, 1); r.Run(1500, 1); r.Do(CMD_ACTION, 1);
  r.Run(777);
  CHECK(r.e.track(0).pos != 0 && r.e.track(1).pos != 0);
  r.Do(CMD_RESET_LOOPS, 0);
  CHECK_EQ(r.e.track(0).pos, 0);
  CHECK_EQ(r.e.track(1).pos, 0);
  r.Run(1);
  CHECK(r.e.track(0).xf_n > 0);        // crossfaded, not cut
}

static void TestResetAsPlayed() {
  Rig r;
  r.Do(CMD_RESET_MODE, 0, RESET_AS_PLAYED);
  r.Do(CMD_ACTION, 0); r.Run(1000, 0); r.Do(CMD_ACTION, 0);   // A started at 0
  r.Run(300);
  r.Do(CMD_ACTION, 1); r.Run(700, 1); r.Do(CMD_ACTION, 1);    // B started 1300 later
  r.Run(4321);
  r.Do(CMD_RESET_LOOPS, 0);
  CHECK_EQ(r.e.track(0).pos, 0);
  CHECK_EQ(r.e.track(1).pos, 100);     // -1300 mod 700: where B is when A is at the top
}

static void TestRestartEveryBarWithClock() {
  Rig r(200000);
  r.Do(CMD_RESTART_BARS, 0, 1);
  r.StartClock(120.0, 0);              // bar = 88200 frames at 44.1k
  r.Run(1000);
  r.Do(CMD_ACTION, 0); r.Run(1234, 0); r.Do(CMD_ACTION, 0);   // free loop, own length
  r.Do(CMD_SPEED, 0, 730);             // drift it off
  r.Run(88200 - r.clock + 50);         // 50 frames past the bar line
  CHECK(r.e.track(0).pos <= 50);       // restarted on the bar (then ran 50 frames at 0.73x)
  CHECK(r.e.track(0).pos >= 30);
}

static void TestMidiStartRestartsFreeLoops() {
  Rig r(200000);
  r.Do(CMD_ACTION, 0); r.Run(5000, 0); r.Do(CMD_ACTION, 0);   // free loop
  r.Do(CMD_TRACK_SPEED, 0, 1300);
  r.Run(3333);
  r.StartClock(120.0, 0);              // MIDI Start, then clock
  r.Run(256);
  CHECK(r.e.track(0).pos < 400);
}

static void TestResetKeepsSyncedLoopWhereItWasPut() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.Do(CMD_RESET_MODE, 0, RESET_AS_PLAYED);
  r.StartClock(120.0, 0);
  r.Run(44100);
  r.Do(CMD_ACTION, 0); r.Run(30000, 2); r.Do(CMD_ACTION, 0); r.Run(20000);
  r.Do(CMD_ACTION, 1); r.Run(30000, 3); r.Do(CMD_ACTION, 1); r.Run(20000);
  CHECK(r.e.track(0).synced && r.e.track(1).synced);
  r.Run(12345);
  r.Do(CMD_RESET_LOOPS, 0);
  const uint32_t p0 = r.e.track(0).pos;
  r.Run(22050);                        // many clock ticks: drift correction mustn't undo it
  CHECK(std::llabs((long long)r.e.track(0).pos - (long long)((p0 + 22050) % r.e.track(0).length)) <= 64);
}

// ---------- in-time reverse, CV mutes ----------

static void TestReverseStaysInTime() {
  Rig r(50000);
  r.Do(CMD_ACTION, 0); r.Run(32000, Rig::kNoise); r.Do(CMD_ACTION, 0);  // loop index i = input at i
  r.Run(5000);
  const uint32_t p0 = r.e.track(0).pos;  // 5000
  r.Do(CMD_SPEED, 0, -1000);           // reverse (instant motor)
  r.Run(3000);
  CHECK_EQ(r.e.track(0).pos, p0 + 3000);  // the tape kept going forward
  int mismatches = 0;                   // ...but we heard it backwards from p0
  for (int j = 200; j < 3000; ++j) {
    const uint32_t idx = (p0 - j + 32000) % 32000;
    if (r.outL[j] != Rig::Sig(idx, Rig::kNoise)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
  r.Do(CMD_SPEED, 0, 1000);            // forward again
  r.Run(300);
  CHECK_EQ(r.e.track(0).rev_off, 0);
  mismatches = 0;                       // back in time: hearing the tape position
  for (int j = 100; j < 300; ++j) {     // (after the crossfade)
    const uint32_t idx = (p0 + 3000 + j) % 32000;
    if (r.outL[j] != Rig::Sig(idx, Rig::kNoise)) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
}

static void TestReverseGlideKeepsTapeSpeed() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(2000, 0); r.Do(CMD_ACTION, 0);
  r.Do(CMD_MOTOR, 0, 2000);            // the head takes ~1 s to turn round
  const uint32_t p0 = r.e.track(0).pos;
  r.Do(CMD_SPEED, 0, -1000);
  r.Run(20000);
  CHECK_EQ(r.e.speed(), 1.0f);         // the tape itself never slowed
  CHECK_EQ(r.e.track(0).pos, (p0 + 20000) % 2000);
  CHECK(r.e.playback_speed() < 0.2f);  // the head is mid-turn
}

static void TestSyncedLoopStaysLockedWhileReversed() {
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 40);
  r.Run(44100);
  r.Do(CMD_ACTION, 0); r.Run(30000, 2); r.Do(CMD_ACTION, 0); r.Run(20000);
  r.Do(CMD_SPEED, 0, -1000);
  r.Run(66150);                        // three beats reversed
  r.Do(CMD_SPEED, 0, 1000);
  r.Run(2000);
  const double p = r.e.clock().TickPos(r.e.now());
  long long expected = llround((p - r.e.track(0).start_tick) * r.e.clock().period) % r.e.track(0).length;
  long long err = (long long)r.e.track(0).pos - expected;
  if (err > 22050) err -= 44100;
  if (err < -22050) err += 44100;
  CHECK(std::llabs(err) <= 64);
  CHECK_EQ(r.e.track(0).rev_off, 0);
}

static void TestOverdubWhileReversedGoesWhereYouHearIt() {
  Rig r(50000);
  r.Do(CMD_ACTION, 0); r.Run(32000); r.Do(CMD_ACTION, 0);   // silent loop
  r.Run(10000);                         // tape at 10000
  r.Do(CMD_SPEED, 0, -1000);
  r.Do(CMD_ACTION, 0);                 // overdub DC while reversed
  r.Run(4000, Rig::kDC);
  r.Do(CMD_ACTION, 0);
  r.Do(CMD_SPEED, 0, 1000);
  r.Run(200);
  CHECK(r.mem[2 * 8000] > 900);        // written backwards from 10000...
  CHECK(r.mem[2 * 7000] > 900);
  CHECK_EQ(r.mem[2 * 12000], 0);       // ...not forwards where the tape went
}

static void TestCvMuteGate() {
  Rig r;
  r.Do(CMD_ACTION, 0); r.Run(2000, Rig::kDC); r.Do(CMD_ACTION, 0);
  r.Run(2000);
  Mods m;
  m.mute[0] = 1;                        // gate high: mute
  r.e.SetMods(m);
  r.Run(500);
  CHECK_EQ(r.outL[400], 0);
  CHECK(r.e.muted_now(0));
  r.Do(CMD_MUTE, 0, 1);                 // muted by hand...
  m.mute[0] = -1;                       // ...an inverted gate opens it
  r.e.SetMods(m);
  r.Run(500);
  CHECK_EQ(r.outL[400], 1000);
  m.mute[0] = 0;                        // gate low: the hand mute again
  r.e.SetMods(m);
  r.Run(500);
  CHECK_EQ(r.outL[400], 0);
}


// how far track 0 is from where the clock says it should be (frames)
static long long SyncErr(Rig &r) {
  const double p = r.e.clock().TickPos(r.e.now());
  const long long len = r.e.track(0).length;
  long long expected = llround((p - r.e.track(0).start_tick) * r.e.clock().period) % len;
  if (expected < 0) expected += len;
  long long err = (long long)r.e.track(0).pos - expected;
  if (err > len / 2) err -= len;
  if (err < -len / 2) err += len;
  return err;
}

static void TestMidiStopStartKeepsSync() {
  // the sequencer stops (and its clock with it) for 3 s, then starts again;
  // with the motor's spin-up on. Loops come back on the downbeat, synced
  Rig r(200000);
  r.Do(CMD_MOTOR, 0, 400);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartClock(120.0, 0);
  r.Run(44100);
  r.Do(CMD_ACTION, 0); r.Run(30000, 2); r.Do(CMD_ACTION, 0); r.Run(20000);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  r.Run(44100);
  r.e.OnClockStop();
  r.clocked = false;
  r.Run(3 * 44100);
  CHECK(!r.e.running());
  r.e.OnClockStart();
  r.clocked = true;
  r.next_tick = r.clock + 700;          // the downbeat, a moment after Start
  r.Run(512);
  CHECK(!r.e.running());                // not before the downbeat
  r.Run(512);
  CHECK(r.e.running());
  CHECK(r.e.track(0).synced);
  CHECK(r.e.track(0).pos < 600);        // back at the top
  // locked again within a few ticks, at the old tempo, and in phase from then on
  r.Run(4096);
  CHECK(r.e.clock_locked());
  CHECK(std::fabs(r.e.clock().Bpm(44100) - 120.0f) < 0.5f);
  long long worst = 0;
  for (int i = 0; i < 40; ++i) { r.Run(2205); worst = std::max(worst, std::llabs(SyncErr(r))); }
  CHECK(worst <= 130);

  // back without a Start (the clock just resumes): the old grid is gone
  r.clocked = false;
  r.Run(3 * 44100);
  r.clocked = true;
  r.next_tick = r.clock;
  r.Run(4096);
  CHECK(!r.e.track(0).synced);
}


static void TestPulseClock() {
  // 4 pulses a beat at 120 bpm: locked, at the right tempo, and quantised
  // recording lands on its beats as with MIDI clock
  Rig r(200000);
  r.Do(CMD_QUANTIZE, 0, Q_BEAT);
  r.StartPulses(120.0, 4);
  r.Run(44100);
  CHECK(r.e.clock_locked() && r.e.pulse_clock());
  CHECK(std::fabs(r.e.bpm() - 120.0f) < 0.5f);
  r.Run(10000);
  r.Do(CMD_ACTION, 0);
  r.Run(20000);                        // beat 3 at frame 66150
  CHECK_EQ(r.e.track(0).state, TRACK_RECORDING);
  CHECK(std::llabs((long long)r.clock - r.e.track(0).pos - 66150) <= 8);
  r.Run(30000);
  r.Do(CMD_ACTION, 0);
  r.Run(20000);
  CHECK_EQ(r.e.track(0).state, TRACK_PLAYING);
  CHECK(std::llabs((long long)r.e.track(0).length - 44100) <= 8);
  CHECK(r.e.track(0).synced);
  long long worst = 0;
  for (int i = 0; i < 40; ++i) { r.Run(2205); worst = std::max(worst, std::llabs(SyncErr(r))); }
  CHECK(worst <= 130);

  // MIDI ticks are ignored while the pulse clock is followed
  r.e.OnClockTick((double)r.clock);
  r.e.OnClockTick((double)r.clock + 10);
  r.Run(2205);
  CHECK(std::fabs(r.e.bpm() - 120.0f) < 0.5f);

  // the pulses stop for 3 s and come back: the first is a downbeat, the loop
  // is at its top and still locked
  r.clocked = false;
  r.Run(3 * 44100);
  CHECK(!r.e.clock_locked());
  r.clocked = true;
  r.next_tick = r.clock + 300;
  r.Run(1024);
  CHECK(r.e.track(0).synced);
  CHECK(r.e.track(0).pos < 1024);
  r.Run(22050);
  CHECK(r.e.clock_locked());
  worst = 0;
  for (int i = 0; i < 20; ++i) { r.Run(2205); worst = std::max(worst, std::llabs(SyncErr(r))); }
  CHECK(worst <= 130);

  // back to MIDI clock: the grid changes, so the loop runs free
  r.Do(CMD_PULSE, 0, 0);
  r.Run(128);
  CHECK(!r.e.pulse_clock() && !r.e.track(0).synced);
}

static void TestLfoBeat() {
  // with a clock: the clock's beats
  Rig r(200000);
  r.StartClock(120.0, 0);
  r.Run(44100 * 2);                    // 4 beats
  CHECK(std::fabs(r.e.lfo_beat() - 4.0) < 0.1);
  // without: a bar (4 beats) per master loop, counting on through the wraps
  Rig f(200000);
  f.Do(CMD_ACTION, 0); f.Run(44100, 2); f.Do(CMD_ACTION, 0);  // a 1 s loop
  f.Run(128);
  const double b0 = f.e.lfo_beat();
  f.Run(44100 * 3);                    // 3 loops on
  CHECK(std::fabs(f.e.lfo_beat() - b0 - 12.0) < 0.1);
  // nothing at all: 120 bpm, free
  Rig z;
  z.Run(44100);
  CHECK(std::fabs(z.e.lfo_beat() - 2.0) < 0.05);
}

int main() {
  TestFirstLoopSetsMaster();
  TestRoundDownKeepsPhase();
  TestRoundUpRecordsToTheLine();
  TestOverdubAdds();
  TestClearFadesThenResetsMaster();
  TestOutOfTapeClosesLoop();
  TestMonitorAndTransport();
  TestClockLocks();
  TestQuantisedRecordStartsAndStopsOnBeats();
  TestGraceWindowRecordsFromTheBeat();
  TestSyncedLoopStaysInPhase();
  TestMidiStartRestartsLoops();
  TestClockLossFallsBackToFree();
  TestFreeQuantiseWaitsForMasterLoop();
  TestFreeQuantiseArmsForLongLoops();
  TestUndoOverdubIsInstantAndRedoable();
  TestUndoNewLoopAndRedo();
  TestUndoClearRestoresMaster();
  TestNewRecordingOverHiddenLoop();
  TestUndoDuringRecordingAbandonsIt();
  TestClearingAnotherTrackDropsOldUndo();
  TestHalfSpeedPlaybackInterpolates();
  TestReversePlaysBackwards();
  TestRecordAtHalfSpeedRaisesPitch();
  TestOverdubAtSpeedLeavesNoGaps();
  TestMotorGlidesAndStops();
  TestFreeQuantiseInReverse();
  TestSyncedLoopResyncsAfterVarispeed();
  TestFeedbackDecaysOldLayer();
  TestStackedOverdubsSaturateNotWrap();
  TestWowMovesPlaybackNotTape();
  TestScrambleCrossfadesAndKeepsTapePosition();
  TestStutterRepeatsAWindow();
  TestToneDullsTheTop();
  TestGenerationLossDullsOldLayers();
  TestHissOnlyWithTape();
  TestCvSpeedIsVoltPerOctave();
  TestCvLevelAndFx();
  TestEnvelopeAndWrapsForCvOuts();
  TestResetLoadAndLock();
  TestEachTrackKeepsItsOwnLength();
  TestTriggersAreImmediateUnderClock();
  TestBitsAndRateCrush();
  TestWowAtFullIsSeasick();
  TestStutterPositionPicksTheWindow();
  TestCvScrubsTheStutterWindow();
  TestTrackSpeedRidesOnGlobal();
  TestRecordingFollowsTrackSpeed();
  TestResetToTop();
  TestResetAsPlayed();
  TestRestartEveryBarWithClock();
  TestMidiStartRestartsFreeLoops();
  TestResetKeepsSyncedLoopWhereItWasPut();
  TestReverseStaysInTime();
  TestReverseGlideKeepsTapeSpeed();
  TestSyncedLoopStaysLockedWhileReversed();
  TestOverdubWhileReversedGoesWhereYouHearIt();
  TestCvMuteGate();
  TestMidiStopStartKeepsSync();
  TestPulseClock();
  TestLfoBeat();
  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("tape engine: all tests passed\n");
  return 0;
}
