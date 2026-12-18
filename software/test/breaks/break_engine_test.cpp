// Host tests for src/breaks/BreakStretch.h and BreakEngine.h
//   cd software/test/breaks && g++ -O2 -std=c++17 -Wall -o /tmp/bet break_engine_test.cpp && /tmp/bet
#include "../../src/breaks/BreakEngine.h"

#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <vector>

using namespace breaks;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
#define CHECK_NEAR(a, b, tol) do { double _a = (a), _b = (b); \
  if (std::fabs(_a - _b) > (tol)) { std::printf("FAIL %s:%d  %s ~ %s  (%g vs %g)\n", __FILE__, __LINE__, #a, #b, _a, _b); ++failures; } } while (0)

static constexpr int kSr = 48000;

// A sample in memory, with its keyframes analysed
struct TestSample {
  std::vector<int16_t> pcm;
  std::vector<uint32_t> kft;
  Slot slot;

  void Analyse() {
    const uint32_t frames = (uint32_t)(pcm.size() / 2);
    kft.assign(frames / 2 + 16, 0);
    slot.pcm = pcm.data();
    slot.channels = 2;
    slot.frames = frames;
    slot.kf.time = kft.data();
    slot.kf.capacity = (uint32_t)kft.size();
    KeyframeAnalyzer a;
    a.Begin(pcm.data(), frames, 2, &slot.kf);
    while (!a.Step(1000)) { }
  }
};

// a sine, `freq` Hz, `frames` long
static TestSample Sine(double freq, uint32_t frames, double amp = 10000) {
  TestSample s;
  s.pcm.resize(frames * 2);
  for (uint32_t i = 0; i < frames; ++i) {
    const int16_t v = (int16_t)lrint(amp * std::sin(2 * M_PI * freq * i / kSr));
    s.pcm[2 * i] = v;
    s.pcm[2 * i + 1] = v;
  }
  s.Analyse();
  return s;
}

// A drum-like loop: `beats` beats at `bpm`, a click (decaying burst) at the
// start of each beat, whose height says which beat it is
static TestSample Clicks(double bpm, int beats) {
  TestSample s;
  const uint32_t fpb = (uint32_t)lrint(kSr * 60.0 / bpm);
  const uint32_t frames = fpb * beats;
  s.pcm.assign(frames * 2, 0);
  uint32_t h = 1;
  for (int b = 0; b < beats; ++b) {
    const double amp = 4000.0 + 2000.0 * b;
    for (uint32_t i = 0; i < fpb / 4; ++i) {
      h = h * 1103515245u + 12345u;
      const double noise = ((int)((h >> 16) % 2001) - 1000) / 1000.0;
      const double env = std::exp(-(double)i / 300.0);
      const int16_t v = (int16_t)lrint(amp * env * (i < 8 ? 1.0 : noise));
      s.pcm[2 * (b * fpb + i)] = v;
      s.pcm[2 * (b * fpb + i) + 1] = v;
    }
  }
  s.slot.bpm = (float)bpm;
  s.slot.beats = (float)beats;
  s.Analyse();
  return s;
}

// frames where the signal jumps from quiet to loud
static std::vector<uint32_t> Onsets(const std::vector<int16_t> &x, int thresh = 2500, uint32_t gap = 2000) {
  std::vector<uint32_t> on;
  uint32_t last = 0;
  bool have = false;
  for (uint32_t i = 0; i < x.size(); ++i) {
    if (std::abs((int)x[i]) > thresh && (!have || i - last > gap)) {
      on.push_back(i);
      have = true;
    }
    if (std::abs((int)x[i]) > thresh) last = i;
  }
  return on;
}

// zero crossings per second
static double Freq(const std::vector<float> &x) {
  int zc = 0;
  for (size_t i = 1; i < x.size(); ++i)
    if ((x[i - 1] < 0) != (x[i] < 0)) ++zc;
  return zc / 2.0 / (x.size() / (double)kSr);
}

struct EngineRig {
  Slot slots[kSlots];
  std::vector<TestSample> samples;
  BreakEngine e;
  std::vector<int16_t> L, R;

  EngineRig(std::vector<TestSample> s) : samples(std::move(s)) {
    for (size_t i = 0; i < samples.size() && i < (size_t)kSlots; ++i) {
      // (the samples were copied: point the slot at the copies)
      slots[i] = samples[i].slot;
      slots[i].pcm = samples[i].pcm.data();
      slots[i].kf.time = samples[i].kft.data();
    }
    e.Init(slots, kSr);
    Set(P_VOLUME, 1000);
    for (size_t i = 0; i < samples.size(); ++i) e.Apply({CMD_SLOT_READY, 0, (int32_t)i});
  }
  void Set(Param p, int32_t v) { e.Apply({CMD_PARAM, (uint8_t)p, v}); }
  // run n frames in 128-frame blocks; `each` runs before each block
  template <typename F> void Run(uint32_t n, F each) {
    const size_t base = L.size();
    L.resize(base + n);
    R.resize(base + n);
    for (uint32_t i = 0; i < n; i += 128) {
      const int m = (int)((n - i) < 128 ? (n - i) : 128);
      each(e.now());
      e.Process(L.data() + base + i, R.data() + base + i, m);
    }
  }
  void Run(uint32_t n) { Run(n, [](uint32_t) {}); }
};

// ---------------------------------------------------------------------------

static void TestKeyframes() {
  // a 480 Hz sine: one peak and one valley per period, so ~2 keyframes per 100 frames
  TestSample s = Sine(480, 48000);
  const double per_period = s.slot.kf.count / 480.0;
  CHECK_NEAR(per_period, 2.0, 0.1);
  // sorted, and the last one closes the sample
  bool sorted = true;
  for (uint32_t i = 1; i < s.slot.kf.count; ++i) sorted &= s.slot.kf.time[i] > s.slot.kf.time[i - 1];
  CHECK(sorted);
  CHECK(s.slot.kf.time[s.slot.kf.count - 1] == 47999u);
  // keyframes sit on the peaks: sin peaks at 25 + 100 n frames
  int on_peak = 0;
  for (uint32_t i = 1; i + 1 < s.slot.kf.count; ++i) {
    const int t = (int)s.slot.kf.time[i] % 50;
    on_peak += (t >= 24 && t <= 26);
  }
  CHECK(on_peak > (int)s.slot.kf.count * 9 / 10);

  // silence is pinned, and long gaps get guard keyframes
  TestSample q;
  q.pcm.assign(48000 * 2, 0);
  q.Analyse();
  CHECK(q.slot.kf.count >= 48000 / KeyframeAnalyzer::kMaxGap - 1);
}

static void TestKeyframeCount() {
  // the counting pass finds exactly what the storing pass stores
  TestSample s = Clicks(120, 4);
  Keyframes counted;
  KeyframeAnalyzer a;
  a.Begin(s.pcm.data(), s.slot.frames, 2, &counted);
  while (!a.Step(777)) { }
  CHECK(counted.count == s.slot.kf.count);
  // and a mono copy gives the same keyframes as the stereo one (L = R)
  std::vector<int16_t> mono(s.slot.frames);
  for (uint32_t i = 0; i < s.slot.frames; ++i) mono[i] = s.pcm[2 * i];
  std::vector<uint32_t> t(counted.count + 4);
  Keyframes m;
  m.time = t.data();
  m.capacity = (uint32_t)t.size();
  a.Begin(mono.data(), s.slot.frames, 1, &m);
  while (!a.Step(1000)) { }
  CHECK(m.count == s.slot.kf.count);
  bool same = true;
  for (uint32_t i = 0; i < m.count; ++i) same &= m.time[i] == s.slot.kf.time[i];
  CHECK(same);
}

static void TestMonoPlayback() {
  // a mono slot plays the same on both sides, and the same as its stereo twin
  TestSample st = Clicks(120, 4);
  TestSample mo = st;
  mo.pcm.resize(st.slot.frames);
  for (uint32_t i = 0; i < st.slot.frames; ++i) mo.pcm[i] = st.pcm[2 * i];
  mo.slot.channels = 1;
  EngineRig a({st});
  a.Set(P_BPM, 1500);
  a.Run(48000);
  EngineRig b({mo});
  b.slots[0].channels = 1;
  b.Set(P_BPM, 1500);
  b.Run(48000);
  bool same = true, lr = true;
  for (size_t i = 0; i < a.L.size(); ++i) {
    same &= a.L[i] == b.L[i];
    lr &= b.L[i] == b.R[i];
  }
  CHECK(same);
  CHECK(lr);
}

static void TestStretchIdentity() {
  // grid moving at the head's own speed: the reader returns the sample itself
  TestSample s = Sine(300, 48000);
  Stretcher st;
  st.Init();
  Source src = s.slot.source();
  st.Punch(src, 1000.0, 1, false);
  std::vector<float> out;
  for (int i = 0; i < 20000; ++i) {
    float l, r;
    st.Render(1000.0 + i, 1.0f, 1e12, l, r);
    out.push_back(l);
  }
  // after the 48-frame punch fade: exactly the samples
  double err = 0;
  for (int i = 100; i < 20000; ++i) err = std::max(err, (double)std::fabs(out[i] - s.pcm[2 * (1000 + i)]));
  CHECK(err < 0.5);
  CHECK(st.splices() == 0u);
}

static void TestStretchKeepsPitch() {
  // half speed: the output is twice as long but at the same pitch
  TestSample s = Sine(440, 96000);
  for (float speed : {0.5f, 0.75f, 1.5f}) {
    Stretcher st;
    st.Init();
    st.SetLeash(32);
    st.Punch(s.slot.source(), 0.0, 1, false);
    std::vector<float> out;
    double grid = 0;
    for (int i = 0; i < 48000; ++i) {
      float l, r;
      st.Render(grid, speed, 1e12, l, r);
      grid += speed;
      out.push_back(l);
    }
    CHECK_NEAR(Freq(out), 440.0, 6.0);
    CHECK(st.splices() > 3u);
    // the head stays near the grid (a leash or two)
    double d = std::fmod(st.head() - std::fmod(grid, 96000.0) + 96000.0 * 1.5, 96000.0) - 48000.0;
    CHECK(std::fabs(d) < 32 * 110 * 2);
  }
  // repitch: the head is the grid, so half speed is an octave down
  Stretcher st;
  st.Init();
  st.SetRepitch(true);
  st.Punch(s.slot.source(), 0.0, 1, false);
  std::vector<float> out;
  double grid = 0;
  for (int i = 0; i < 48000; ++i) {
    float l, r;
    st.Render(grid, 0.5f, 1e12, l, r);
    grid += 0.5;
    out.push_back(l);
  }
  CHECK_NEAR(Freq(out), 220.0, 3.0);
}

static void TestStretchReverse() {
  // reading backwards at speed -1 reproduces the sample backwards
  TestSample s = Sine(300, 48000);
  Stretcher st;
  st.Init();
  st.Punch(s.slot.source(), 30000.0, -1, false);
  double err = 0;
  for (int i = 0; i < 10000; ++i) {
    float l, r;
    st.Render(30000.0 - i, -1.0f, -1e12, l, r);
    if (i > 100) err = std::max(err, (double)std::fabs(l - s.pcm[2 * (30000 - i)]));
  }
  CHECK(err < 0.5);
}

static void TestEnginePlaysAtOwnTempo() {
  // 4 beats at 120 bpm, internal tempo = the sample's: plays the sample as is
  EngineRig rig({Clicks(120, 4)});
  rig.Run(96000 * 2);
  CHECK_NEAR(rig.e.bpm(), 120.0, 0.01);
  auto on = Onsets(rig.L);
  CHECK(on.size() == 8u);
  for (size_t i = 0; i < on.size(); ++i) CHECK_NEAR(on[i], i * 24000.0, 60);
  // second time round: sample-identical (no punches mid-loop at 1x)
  double err = 0;
  for (uint32_t i = 2000; i < 90000; ++i)
    err = std::max(err, std::fabs((double)rig.L[96000 + i] - rig.samples[0].pcm[2 * i]));
  CHECK(err <= 1.0);
}

static void TestTailNeverPlays() {
  // 4 beats and a loud click half a beat past them: the loop is the 4 beats
  TestSample t = Clicks(120, 4);
  const uint32_t extra = 12000;
  for (uint32_t i = 0; i < extra; ++i) {
    const int16_t v = i < 2000 ? 30000 : 0;
    t.pcm.push_back(v);
    t.pcm.push_back(v);
  }
  t.Analyse();
  t.slot.loop_frames = 96000;
  EngineRig rig({t});
  rig.slots[0].loop_frames = 96000;
  rig.Run(96000 * 2);
  int pk = 0;
  for (int16_t v : rig.L) pk = std::max(pk, std::abs((int)v));
  CHECK(pk < 20000);                    // the tail's click never comes
  auto on = Onsets(rig.L);
  CHECK(on.size() == 8u);
  for (size_t i = 0; i < on.size(); ++i) CHECK_NEAR(on[i], i * 24000.0, 60);
}

static void TestEngineStretchesToTempo() {
  // same loop at 150 bpm: beats every 0.4 s, the clicks keep their shape
  EngineRig rig({Clicks(120, 4)});
  rig.Set(P_BPM, 1500);
  rig.Run(48000 * 3);
  CHECK_NEAR(rig.e.bpm(), 150.0, 0.01);
  auto on = Onsets(rig.L);
  CHECK(on.size() >= 7u);
  for (size_t i = 0; i < on.size(); ++i) CHECK_NEAR(on[i], i * 19200.0, 80);
  // the clicks keep their height order (beat 1 quietest) through the stretch
  int peak[4] = {};
  for (int b = 0; b < 4; ++b)
    for (uint32_t i = 0; i < 4000; ++i) peak[b] = std::max(peak[b], std::abs((int)rig.L[b * 19200 + i]));
  CHECK(peak[0] < peak[1] && peak[1] < peak[2] && peak[2] < peak[3]);
  // and at 90 bpm (slower than the sample)
  EngineRig slow({Clicks(120, 4)});
  slow.Set(P_BPM, 900);
  slow.Run(48000 * 4);
  on = Onsets(slow.L);
  CHECK(on.size() >= 5u);
  for (size_t i = 0; i < on.size(); ++i) CHECK_NEAR(on[i], i * 32000.0, 80);
}

static void TestTriggerSetsTempoWithoutClock() {
  // no clock: a trigger every second, loop = whole sample (4 beats): 240 bpm
  EngineRig rig({Clicks(120, 4)});
  rig.Run(48000 * 4, [&](uint32_t now) {
    if (now % 48000 < 128) rig.e.OnLoopTrigger(now);
  });
  CHECK(rig.e.tempo_source() == TEMPO_TRIG);
  CHECK_NEAR(rig.e.bpm(), 240.0, 1.0);
  CHECK_NEAR(rig.e.loop_length(), 4.0, 1e-9);
}

// MIDI clock: ticks every `period` frames, delivered before the block they fall in
struct MidiFeed {
  double period, next = 0;
  explicit MidiFeed(double bpm) : period(kSr * 60.0 / bpm / 24.0) {}
  void Feed(BreakEngine &e, uint32_t now) {
    while (next < now + 128) { e.OnMidiTick(next); next += period; }
  }
};

static void TestMidiClock() {
  EngineRig rig({Clicks(120, 4)});
  MidiFeed m(100);
  rig.e.OnMidiStart();
  rig.Run(48000 * 6, [&](uint32_t now) { m.Feed(rig.e, now); });
  CHECK(rig.e.tempo_source() == TEMPO_MIDI);
  CHECK_NEAR(rig.e.bpm(), 100.0, 0.2);
  // beats on the clock's beats (28800 frames at 100 bpm), after locking
  auto on = Onsets(rig.L);
  int good = 0, late = 0;
  for (uint32_t o : on) {
    if (o < 48000) continue;
    const double ph = std::fmod(o, 28800.0);
    const double d = ph > 14400 ? ph - 28800 : ph;
    ++late;
    good += std::fabs(d) < 100;
  }
  CHECK(late >= 6);
  CHECK(good == late);

  // with a clock, the gap between triggers sets the loop length: 1 beat
  EngineRig r2({Clicks(120, 4)});
  MidiFeed m2(100);
  r2.e.OnMidiStart();
  r2.Run(48000 * 3, [&](uint32_t now) { m2.Feed(r2.e, now); });
  r2.e.OnLoopTrigger(r2.e.now());
  r2.Run(28800 - 28800 % 128, [&](uint32_t now) { m2.Feed(r2.e, now); });
  r2.e.OnLoopTrigger(r2.e.now());
  r2.Run(48000, [&](uint32_t now) { m2.Feed(r2.e, now); });
  CHECK_NEAR(r2.e.loop_length(), 1.0, 1e-9);
  // only the first beat's click plays now
  auto on2 = Onsets(std::vector<int16_t>(r2.L.end() - 40000, r2.L.end()), 2500);
  int big = 0;
  for (uint32_t o : on2) {
    int pk = 0;
    for (int i = 0; i < 200; ++i) pk = std::max(pk, std::abs((int)r2.L[r2.L.size() - 40000 + o + i]));
    big += pk > 6500;
  }
  CHECK(big == 0);
}

static void TestPulseClock() {
  // 4 pulses a beat on a gate input at 132 bpm: followed as the tempo
  EngineRig rig({Clicks(120, 4)});
  const double period = kSr * 60.0 / 132.0 / 4.0;
  double next = 0;
  rig.Run(48000 * 4, [&](uint32_t now) {
    while (next < now + 128) { rig.e.OnClockPulse(next); next += period; }
  });
  CHECK(rig.e.tempo_source() == TEMPO_CLOCK);
  CHECK_NEAR(rig.e.bpm(), 132.0, 0.3);
  // the clock stops: back to the internal tempo (the sample's own)
  rig.Run(48000 * 3);
  CHECK(rig.e.tempo_source() == TEMPO_INTERNAL);
  CHECK_NEAR(rig.e.bpm(), 120.0, 0.01);
  // trigger gaps round to powers of two
  CHECK_NEAR(BreakEngine::QuantiseLength(3.1), 4.0, 0);
  CHECK_NEAR(BreakEngine::QuantiseLength(1.3), 1.0, 0);
  CHECK_NEAR(BreakEngine::QuantiseLength(0.3), 0.25, 0);
}

static void TestShuffle() {
  // 0: natural order. Full: a different order. Slices stay whole.
  EngineRig a({Clicks(120, 4)});
  a.Run(96000);
  EngineRig b({Clicks(120, 4)});
  b.Set(P_SHUFFLE, 1000);
  b.Set(P_REROLL, 0);
  b.Run(96000);
  int diff = 0;
  for (uint32_t i = 0; i < 96000; ++i) diff += a.L[i] != b.L[i];
  CHECK(diff > 10000);
  // a shuffled slice starts with a click when its source slice does: the
  // onsets still fall on the slice grid
  for (uint32_t o : Onsets(b.L)) CHECK(o % 12000 < 60 || o % 12000 > 11940);

  // more shuffle keeps the swaps that less shuffle made (same seed)
  EngineRig c({Clicks(120, 4)});
  c.Set(P_SHUFFLE, 400);
  c.Set(P_REROLL, 0);
  c.Run(96000);
  EngineRig d({Clicks(120, 4)});
  d.Set(P_SHUFFLE, 800);
  d.Set(P_REROLL, 0);
  d.Run(96000);
  int kept = 0, swapped = 0;
  for (int sl = 0; sl < 8; ++sl) {
    const uint32_t at = sl * 12000 + 100;  // just after the slice start
    bool c_swapped = false, same_cd = true;
    for (uint32_t i = 0; i < 2000; ++i) {
      c_swapped |= c.L[at + i] != a.L[at + i];
      same_cd &= c.L[at + i] == d.L[at + i];
    }
    if (c_swapped) { ++swapped; kept += same_cd; }
  }
  CHECK(swapped > 0);
  CHECK(kept == swapped);
}

static void TestWindowMode() {
  // 8-beat sample, 2-beat loop: shuffle moves the window through the sample
  EngineRig rig({Clicks(120, 8)});
  rig.Set(P_SHUFFLE_MODE, 1);
  rig.Set(P_LENGTH, 8);  // 2 beats
  rig.Set(P_SHUFFLE, 500);
  rig.Run(48000 * 2);
  CHECK_NEAR(rig.e.loop_start(), 3.0, 1e-9);  // half of the 6 beats of room
  rig.Set(P_SHUFFLE, 1000);
  rig.Run(48000);
  CHECK_NEAR(rig.e.loop_start(), 6.0, 1e-9);
}

static void TestSlotSwitchOnBar() {
  EngineRig rig({Clicks(120, 4), Clicks(120, 4)});
  rig.Run(30000);  // into beat 2
  rig.e.Apply({CMD_SELECT, 0, 1});
  CHECK(rig.e.slot() == 0);
  CHECK(rig.e.pending_slot() == 1);
  rig.Run(96000 - 30000 - 2000);
  CHECK(rig.e.slot() == 0);
  rig.Run(4000);  // across the bar line
  CHECK(rig.e.slot() == 1);
  CHECK(rig.e.pending_slot() == -1);
  // instant mode
  rig.Set(P_SWITCH, 2);
  rig.e.Apply({CMD_SELECT, 0, 0});
  CHECK(rig.e.slot() == 0);
}

static void TestLimiterAndLevels() {
  // quiet: untouched (exact pass-through at unity)
  EngineRig rig({Clicks(120, 4)});
  rig.Run(96000);
  CHECK(!rig.e.limiting());
  // loud: never past the ceiling
  TestSample loud = Sine(100, 96000, 32000);
  loud.slot.bpm = 120;
  loud.slot.beats = 4;
  EngineRig l2({loud});
  l2.slots[0].gain = 4.0f;
  l2.Run(48000);
  int pk = 0;
  for (int16_t v : l2.L) pk = std::max(pk, std::abs((int)v));
  CHECK(pk <= 32001);
  CHECK(l2.e.limiting());
}

static void TestRepeatAndReverse() {
  // held repeat at 1/16: the same 6000 frames over and over
  EngineRig rig({Clicks(120, 4)});
  rig.Run(24000 * 2);
  rig.e.Apply({CMD_REPEAT_HOLD, 0, 1});
  rig.Run(48000);
  CHECK(rig.e.repeating());
  const size_t base = rig.L.size() - 36000;
  double err = 0;
  for (uint32_t i = 200; i < 5800; ++i) err = std::max(err, std::fabs((double)rig.L[base + i] - rig.L[base + 6000 + i]));
  CHECK(err < 2.0);
  rig.e.Apply({CMD_REPEAT_HOLD, 0, 0});
  rig.Run(1000);
  CHECK(!rig.e.repeating());

  // full reverse: every slice backwards
  EngineRig rv({Clicks(120, 4)});
  rv.Set(P_REVERSE, 1000);
  rv.Run(24000);
  CHECK(rv.e.reversed());
}

static void TestTransport() {
  EngineRig rig({Clicks(120, 4)});
  rig.Run(10000);
  rig.e.Apply({CMD_TRANSPORT, 0, 0});
  rig.Run(20000);
  int tail = 0;
  for (size_t i = rig.L.size() - 5000; i < rig.L.size(); ++i) tail = std::max(tail, std::abs((int)rig.L[i]));
  CHECK(tail == 0);
  // loading over the playing slot: silent at once, never reads it
  EngineRig r2({Clicks(120, 4)});
  r2.Run(10000);
  r2.e.Apply({CMD_SLOT_CLEAR, 0, 0});
  r2.Run(128);
  CHECK(r2.L.back() == 0);
}

static void TestLayers() {
  // two layers: the sum of each on its own (levels at full, nothing limiting)
  auto solo = [](int which) {
    EngineRig r({Clicks(120, 4), Clicks(120, 2)});
    r.Set(P_LAYER, 1);
    r.Set(P_SWITCH, 2);
    if (which != 0) r.e.Apply({CMD_TOGGLE, 0, 0});   // A starts on: turn it off
    if (which != 1) r.Set(P_LEVEL_B, 0);
    r.Run(48000 * 2);
    return r.L;
  };
  EngineRig both({Clicks(120, 4), Clicks(120, 2)});
  both.Set(P_LAYER, 1);
  both.Run(48000 * 2);
  CHECK(both.e.layer_on(0) && both.e.layer_on(1));  // loaded slots join in layer mode
  const auto a = solo(0), b = solo(1);
  double err = 0;
  for (size_t i = 200; i < a.size(); ++i) err = std::max(err, std::fabs((double)both.L[i] - a[i] - b[i]));
  CHECK(err <= 2.0);
  // each keeps its own length: B (2 beats) comes round twice in A's 4
  CHECK_NEAR(both.e.loop_length(0), 4.0, 1e-9);
  CHECK_NEAR(both.e.loop_length(1), 2.0, 1e-9);
  CHECK(both.e.stretcher(1).punches() > both.e.stretcher(0).punches() - 1);
  double hb = both.e.head(1);
  both.Run(48000);  // one more second: two beats, B is back where it was
  const double dh = std::fmod(both.e.head(1) - hb + 48000.0 * 1.5, 48000.0) - 24000.0;
  CHECK(std::fabs(dh) < 4.0);

  // a cycle (Length 2 beats): A restarts every 2 beats too
  EngineRig cyc({Clicks(120, 4), Clicks(120, 2)});
  cyc.Set(P_LAYER, 1);
  cyc.Set(P_LENGTH, 8);
  cyc.Run(48000 * 2);
  CHECK_NEAR(cyc.e.loop_length(0), 2.0, 1e-9);
  auto on = Onsets(cyc.L, 5000);  // A's beats 1 and 2 only (B's clicks are quieter)
  int late = 0;
  for (uint32_t o : on) late += o % 48000 > 24000 + 200;
  CHECK(late == 0);

  // mutes wait for the bar (Switch: next bar)
  EngineRig m({Clicks(120, 4), Clicks(120, 4)});
  m.Set(P_LAYER, 1);
  m.Run(30000);
  m.e.Apply({CMD_TOGGLE, 0, 1});
  CHECK(m.e.layer_on(1) && m.e.toggle_pending(1));
  m.Run(96000 - 30000 - 2000);
  CHECK(m.e.layer_on(1));
  m.Run(4000);
  CHECK(!m.e.layer_on(1) && !m.e.toggle_pending(1));
  CHECK(m.e.slot() == 1);  // the focus follows the last slot touched

  // shared grid: reverse hits every layer on the same slices
  EngineRig rv({Clicks(120, 4), Clicks(120, 4)});
  rv.Set(P_LAYER, 1);
  rv.Set(P_REVERSE, 500);
  bool same = true;
  for (int i = 0; i < 16; ++i) {
    rv.Run(12000);
    same &= rv.e.reversed(0) == rv.e.reversed(1);
  }
  CHECK(same);

  // back to switch mode: the focus slot plays on its own
  m.Set(P_LAYER, 0);
  CHECK(m.e.layer_on(1) && !m.e.layer_on(0));
}

static void TestRepeatSizeMod() {
  // held repeat at 1/16 (6000 frames): halve it by modulation, and the repeats
  // shorten from the next repeat boundary
  EngineRig rig({Clicks(120, 4)});
  rig.Run(24000 * 2);
  rig.e.Apply({CMD_REPEAT_HOLD, 0, 1});
  rig.Run(6000 * 3);
  const uint32_t p0 = rig.e.stretcher().punches();
  rig.Run(6000 * 4);
  CHECK_NEAR((double)(rig.e.stretcher().punches() - p0), 4.0, 1.0);  // 1 punch / 6000 frames
  Mods m;
  m.repeat_div_add = 1;  // 1/16 -> 1/32
  rig.e.SetMods(m);
  rig.Run(6000);         // (takes effect at the next boundary)
  const uint32_t p1 = rig.e.stretcher().punches();
  rig.Run(6000 * 4);
  CHECK_NEAR((double)(rig.e.stretcher().punches() - p1), 8.0, 1.0);  // 1 punch / 3000 frames
  CHECK(rig.e.repeating());
  // and the repeated slice is 3000 frames now: the output repeats every 3000
  const size_t base = rig.L.size() - 12000;
  double err = 0;
  for (uint32_t i = 200; i < 2800; ++i) err = std::max(err, std::fabs((double)rig.L[base + i] - rig.L[base + 3000 + i]));
  CHECK(err < 2.0);
  // clamped to the range: far past 1/64 is 1/64
  m.repeat_div_add = 9;
  rig.e.SetMods(m);
  rig.Run(6000);
  const uint32_t p2 = rig.e.stretcher().punches();
  rig.Run(6000 * 2);
  CHECK_NEAR((double)(rig.e.stretcher().punches() - p2), 8.0, 1.0);  // 1/64: 1500 frames
}

static void TestLfoShapes() {
  CHECK_NEAR(Lfo(LFO_SINE, 0.25, 0), 1.0, 1e-6);
  CHECK_NEAR(Lfo(LFO_SINE, 0.75, 0), -1.0, 1e-6);
  CHECK_NEAR(Lfo(LFO_TRI, 0.0, 0), -1.0, 1e-6);
  CHECK_NEAR(Lfo(LFO_TRI, 0.5, 0), 1.0, 1e-6);
  CHECK_NEAR(Lfo(LFO_SAW_UP, 0.75, 0), 0.5, 1e-6);
  CHECK_NEAR(Lfo(LFO_SAW_DOWN, 0.75, 0), -0.5, 1e-6);
  CHECK(Lfo(LFO_SQUARE, 0.2, 0) == 1.0f && Lfo(LFO_SQUARE, 0.7, 0) == -1.0f);
  CHECK_NEAR(Lfo(LFO_SAW_UP, 3.75, 3), 0.5, 1e-6);  // phase wraps
  // random: steady through a cycle, new the next, always in range
  CHECK(Lfo(LFO_RANDOM, 0.1, 5) == Lfo(LFO_RANDOM, 0.9, 5));
  int differ = 0;
  for (int c = 0; c < 32; ++c) {
    const float v = Lfo(LFO_RANDOM, 0.5, c);
    CHECK(v >= -1.0f && v <= 1.0f);
    differ += v != Lfo(LFO_RANDOM, 0.5, c + 1);
  }
  CHECK(differ > 28);
}

static void TestFloatOutput() {
  // the float path is the int16 path without its last rounding (full scale 1.0)
  EngineRig a({Clicks(120, 4)});
  a.Set(P_BPM, 1500);
  a.Set(P_FILTER, -400);
  a.Run(48000);
  EngineRig b({Clicks(120, 4)});
  b.Set(P_BPM, 1500);
  b.Set(P_FILTER, -400);
  std::vector<float> L(48000), R(48000);
  for (uint32_t i = 0; i < 48000; i += 128) b.e.Process(L.data() + i, R.data() + i, 128);
  double err = 0, peak = 0;
  for (uint32_t i = 0; i < 48000; ++i) {
    err = std::max(err, std::fabs(L[i] * 32768.0 - a.L[i]));
    peak = std::max(peak, (double)std::fabs(L[i]));
  }
  CHECK(err <= 0.5 + 1e-3);   // only the int16 rounding differs
  CHECK(peak < 1.0);          // under the codec's clip
}


static int Peak(const std::vector<int16_t> &v, size_t from, size_t to) {
  int pk = 0;
  for (size_t i = from; i < to && i < v.size(); ++i) pk = std::max(pk, std::abs((int)v[i]));
  return pk;
}

static void TestWaitStart() {
  // at power-on the session is loaded but waits; each kind of start plays it
  for (int kind = 0; kind < 5; ++kind) {
    EngineRig rig({Clicks(120, 4)});
    rig.e.Apply({CMD_WAIT_START, 0, 0});
    rig.Run(20000);
    CHECK(!rig.e.running() && rig.e.waiting());
    CHECK(Peak(rig.L, 0, rig.L.size()) == 0);
    MidiFeed m(100);
    m.next = rig.e.now();
    double pulse = rig.e.now();
    switch (kind) {
      case 0: rig.e.OnLoopTrigger(rig.e.now()); break;
      case 1: rig.e.Apply({CMD_TRANSPORT, 0, 1}); break;  // Z
      case 2: rig.e.OnMidiStart(); break;
      case 3: break;  // MIDI clock alone
      case 4: break;  // pulse clock alone
    }
    rig.Run(24000, [&](uint32_t now) {
      if (kind == 2 || kind == 3) m.Feed(rig.e, now);
      if (kind == 4) while (pulse < now + 128) { rig.e.OnClockPulse(pulse); pulse += 6000; }
    });
    CHECK(rig.e.running() && !rig.e.waiting());
    CHECK(Peak(rig.L, 20000, rig.L.size()) > 2000);
  }
  // a MIDI Start with no clock after it still starts, a moment later
  EngineRig r2({Clicks(120, 4)});
  r2.e.Apply({CMD_WAIT_START, 0, 0});
  r2.e.OnMidiStart();
  r2.Run(2048);
  CHECK(!r2.e.running());
  r2.Run(6000);
  CHECK(r2.e.running());
}

// the beat clicks land on the beats of a grid that starts at `origin`
static bool OnBeats(const std::vector<int16_t> &v, size_t from, size_t to, double origin, double beat) {
  auto on = Onsets(std::vector<int16_t>(v.begin() + from, v.begin() + to));
  int n = 0, good = 0;
  for (uint32_t o : on) {
    const double ph = std::fmod((double)(o + from) - origin + 100 * beat, beat);
    const double d = ph > beat / 2 ? ph - beat : ph;
    ++n;
    good += std::fabs(d) < 100;
  }
  if (n < 2 || good != n) std::printf("  onsets %d, on the beat %d\n", n, good);
  return n >= 2 && good == n;
}

static void TestMidiStopStart() {
  // a sequencer that stops its clock while stopped (most do): Stop, a pause,
  // Start. The tempo holds through the pause and the loop is on the new
  // downbeat at once (it used to learn the pause as a tick and jump)
  EngineRig rig({Clicks(120, 4)});
  rig.e.Apply({CMD_WAIT_START, 0, 0});
  MidiFeed m(100);
  rig.e.OnMidiStart();
  rig.Run(48000 * 4, [&](uint32_t now) { m.Feed(rig.e, now); });
  CHECK(rig.e.tempo_source() == TEMPO_MIDI);
  rig.e.OnMidiStop();
  rig.Run(48000 * 3);  // no clock
  CHECK(!rig.e.running());
  const size_t from = rig.L.size();
  m.next = rig.e.now() + 1000.5;  // the downbeat, a little after Start
  rig.e.OnMidiStart();
  rig.Run(48000 * 2, [&](uint32_t now) { m.Feed(rig.e, now); });
  CHECK(rig.e.tempo_source() == TEMPO_MIDI);
  CHECK_NEAR(rig.e.bpm(), 100.0, 0.5);
  CHECK(OnBeats(rig.L, from, rig.L.size(), (double)from + 1000.5, 28800));
  // nothing plays before the downbeat
  CHECK(Peak(rig.L, from, from + 800) == 0);

  // a pause shorter than the clock's timeout behaves the same
  EngineRig r2({Clicks(120, 4)});
  MidiFeed m2(100);
  r2.e.OnMidiStart();
  r2.Run(48000 * 4, [&](uint32_t now) { m2.Feed(r2.e, now); });
  r2.e.OnMidiStop();
  r2.Run(20000);
  const size_t f2 = r2.L.size();
  m2.next = r2.e.now() + 500.25;
  r2.e.OnMidiStart();
  r2.Run(48000 * 2, [&](uint32_t now) { m2.Feed(r2.e, now); });
  CHECK_NEAR(r2.e.bpm(), 100.0, 0.5);
  CHECK(OnBeats(r2.L, f2, r2.L.size(), (double)f2 + 500.25, 28800));
}

static void TestTriggerHoldsThroughStop() {
  // with a clock: triggers a beat apart set a 1-beat loop
  EngineRig rig({Clicks(120, 4)});
  MidiFeed m(100);
  rig.e.OnMidiStart();
  auto run_trigs = [&](int n, uint32_t every) {
    for (int i = 0; i < n; ++i) {
      rig.e.OnLoopTrigger(rig.e.now());
      rig.Run(every - every % 128, [&](uint32_t now) { m.Feed(rig.e, now); });
    }
  };
  rig.Run(48000 * 2, [&](uint32_t now) { m.Feed(rig.e, now); });
  run_trigs(3, 28800);
  CHECK_NEAR(rig.e.loop_length(), 1.0, 1e-9);
  // Stop, 5 s, Start: the first trigger only marks the top, the length stands
  rig.e.OnMidiStop();
  rig.Run(48000 * 5, [&](uint32_t now) { m.Feed(rig.e, now); });
  rig.e.OnMidiStart();
  run_trigs(1, 57600);
  CHECK_NEAR(rig.e.loop_length(), 1.0, 1e-9);
  // the next full measure (2 beats) does change it
  run_trigs(1, 28800);
  CHECK_NEAR(rig.e.loop_length(), 2.0, 1e-9);

  // no clock: the trigger gap is the tempo, and holds through Z stop / play
  EngineRig r2({Clicks(120, 4)});
  r2.Run(48000 * 4, [&](uint32_t now) { if (now % 48000 < 128) r2.e.OnLoopTrigger(now); });
  CHECK_NEAR(r2.e.bpm(), 240.0, 1.0);
  r2.e.Apply({CMD_TRANSPORT, 0, 0});
  r2.Run(48000 * 2);
  r2.e.Apply({CMD_TRANSPORT, 0, 1});
  r2.e.OnLoopTrigger(r2.e.now());
  r2.Run(24000);
  CHECK(r2.e.tempo_source() == TEMPO_TRIG);
  CHECK_NEAR(r2.e.bpm(), 240.0, 1.0);
}

int main() {
  TestKeyframes();
  TestKeyframeCount();
  TestMonoPlayback();
  TestStretchIdentity();
  TestStretchKeepsPitch();
  TestStretchReverse();
  TestEnginePlaysAtOwnTempo();
  TestEngineStretchesToTempo();
  TestTailNeverPlays();
  TestTriggerSetsTempoWithoutClock();
  TestMidiClock();
  TestPulseClock();
  TestShuffle();
  TestWindowMode();
  TestSlotSwitchOnBar();
  TestLimiterAndLevels();
  TestRepeatAndReverse();
  TestTransport();
  TestLayers();
  TestRepeatSizeMod();
  TestLfoShapes();
  TestFloatOutput();
  TestWaitStart();
  TestMidiStopStart();
  TestTriggerHoldsThroughStop();
  if (failures) std::printf("%d FAILED\n", failures);
  else std::printf("all passed\n");
  return failures ? 1 : 0;
}
