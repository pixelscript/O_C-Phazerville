// Host tests for src/breaks/BreakFiles.h (fake SD card in break_host_shims.h)
//   cd software/test/breaks && g++ -O2 -std=c++17 -Wall -I. -o /tmp/bft break_files_test.cpp && /tmp/bft
#define BREAKS_HOST_TEST
#include "../../src/breaks/BreakFiles.h"
#include "../../src/breaks/BreakProjects.h"

#include <cmath>
#include <cstdio>
#include <map>

bool SDcard_Ready = true;
using namespace breaks;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
#define CHECK_NEAR(a, b, tol) do { double _a = (a), _b = (b); \
  if (std::fabs(_a - _b) > (tol)) { std::printf("FAIL %s:%d  %s ~ %s  (%g vs %g)\n", __FILE__, __LINE__, #a, #b, _a, _b); ++failures; } } while (0)

static void Put(std::vector<uint8_t> &v, uint32_t x, int n) { for (int i = 0; i < n; ++i) v.push_back((x >> (8 * i)) & 0xff); }

// A WAV file: `fmt` 1 = PCM, 3 = float; a sine, with a junk chunk before the data
static void WriteWav(const char *path, uint32_t rate, int ch, int bits, int fmt, uint32_t frames, double amp) {
  std::vector<uint8_t> d;
  const uint32_t bpf = ch * bits / 8;
  d.insert(d.end(), {'R', 'I', 'F', 'F'}); Put(d, 0, 4);
  d.insert(d.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}); Put(d, 16, 4);
  Put(d, fmt, 2); Put(d, ch, 2); Put(d, rate, 4); Put(d, rate * bpf, 4); Put(d, bpf, 2); Put(d, bits, 2);
  d.insert(d.end(), {'L', 'I', 'S', 'T'}); Put(d, 3, 4); Put(d, 0, 3); Put(d, 0, 1);  // odd size: padded
  d.insert(d.end(), {'d', 'a', 't', 'a'}); Put(d, frames * bpf, 4);
  for (uint32_t i = 0; i < frames; ++i) {
    const double x = amp * std::sin(2 * M_PI * 220.0 * i / rate);
    for (int c = 0; c < ch; ++c) {
      if (fmt == 3) { float f = (float)x; uint32_t u; memcpy(&u, &f, 4); Put(d, u, 4); }
      else if (bits == 16) Put(d, (uint32_t)(int32_t)lrint(x * 32767), 2);
      else if (bits == 24) Put(d, (uint32_t)(int32_t)lrint(x * 8388607), 3);
    }
  }
  auto f = std::make_shared<std::vector<uint8_t>>(d);
  Fs().files[path] = f;
}

// A pool of `budget` bytes, like the module's PSRAM
struct Pool {
  static size_t budget, used;
  static std::map<void *, size_t> live;
  static void *Alloc(size_t n) {
    if (used + n > budget) return nullptr;
    void *p = std::malloc(n);
    live[p] = n;
    used += n;
    return p;
  }
  static void Free(void *p) {
    used -= live[p];
    live.erase(p);
    std::free(p);
  }
};
size_t Pool::budget = 0, Pool::used = 0;
std::map<void *, size_t> Pool::live;

struct Rig {
  Slot slots[kSlots];
  AudioBreakDeck deck;
  BreakFiles files;
  explicit Rig(size_t budget = 64u << 20) {
    for (auto &kv : Pool::live) std::free(kv.first);  // (a fresh pool per rig)
    Pool::live.clear();
    Pool::used = 0;
    Pool::budget = budget;
    Memory m;
    m.alloc = Pool::Alloc;
    m.free = Pool::Free;
    m.budget = budget;
    deck.e.Init(slots, 48000);
    files.Init(&deck, slots, 48000, m);
  }
  void Finish() { for (int i = 0; i < 100000 && files.busy(); ++i) files.Step(); }
};

static void TestBpmFromName() {
  CHECK_NEAR(BpmFromName("amen_170.wav"), 170, 0);
  CHECK_NEAR(BpmFromName("Think 98bpm.wav"), 98, 0);
  CHECK_NEAR(BpmFromName("98 BPM think 2.wav"), 98, 0);
  CHECK_NEAR(BpmFromName("brk_02_96.wav"), 96, 0);
  CHECK_NEAR(BpmFromName("funky 172.5 bpm.wav"), 172.5, 0.01);
  CHECK_NEAR(BpmFromName("loop.wav"), 0, 0);
  CHECK_NEAR(BpmFromName("take_2024.wav"), 0, 0);
  int beats = 0;
  CHECK_NEAR(GuessBpm(2.0, &beats), 120, 0.01);  // 4 beats in 2 s
  CHECK(beats == 4);
}

static void TestBrowse() {
  Fs() = FakeFs();
  SD.mkdir("/BREAKS");
  SD.mkdir("/BREAKS/170");
  SD.mkdir("/BREAKS/90");
  SD.mkdir("/BREAKS/PROJECTS");  // sessions, not samples: not listed
  WriteWav("/BREAKS/90/think 98bpm.wav", 44100, 2, 16, 1, 1000, 0.5);
  WriteWav("/BREAKS/90/a.WAV", 44100, 2, 16, 1, 1000, 0.5);
  Fs().files["/BREAKS/90/notes.txt"] = std::make_shared<std::vector<uint8_t>>();
  WriteWav("/BREAKS/90/a name far too long to list on this little screen of ours, really 90bpm.wav", 44100, 2, 16, 1, 1000, 0.5);
  Rig r;
  CHECK(r.files.count() == 2);
  CHECK(!strcmp(r.files.entry(0), "90"));   // numbers in order
  CHECK(!strcmp(r.files.entry(1), "170"));
  CHECK(r.files.Enter(0));
  CHECK(!strcmp(r.files.dir(), "/BREAKS/90"));
  CHECK(r.files.count() == 3);              // .., two WAVs (not the .txt)
  CHECK(!strcmp(r.files.entry(0), ".."));
  CHECK(!strcmp(r.files.entry(1), "a.WAV"));
  CHECK(r.files.Enter(0));
  CHECK(!strcmp(r.files.dir(), "/BREAKS"));
}

static void TestLoad() {
  Fs() = FakeFs();
  SD.mkdir("/BREAKS");
  // 8 beats at 170 bpm, 44.1 kHz stereo 16-bit
  const uint32_t frames = (uint32_t)lrint(44100 * 8 * 60.0 / 170.0);
  WriteWav("/BREAKS/amen_170.wav", 44100, 2, 16, 1, frames, 0.25);
  WriteWav("/BREAKS/mono24 120bpm.wav", 48000, 1, 24, 1, 96000, 0.5);
  WriteWav("/BREAKS/float.wav", 48000, 2, 32, 3, 96000, 0.5);
  WriteWav("/BREAKS/long_100.wav", 48000, 2, 16, 1, 400000, 0.5);
  Rig r;
  r.files.Load("/BREAKS/amen_170.wav", 0);
  r.files.Load("/BREAKS/mono24 120bpm.wav", 1);
  r.files.Load("/BREAKS/float.wav", 2);
  r.files.Load("/BREAKS/long_100.wav", 3);
  r.Finish();
  const Slot &a = r.slots[0];
  CHECK(a.ready);
  CHECK(a.frames == frames);
  CHECK_NEAR(a.beats, 8, 0);
  CHECK_NEAR(a.bpm, 170, 0.1);
  CHECK_NEAR(a.rate, 44100.0 / 48000.0, 1e-6);
  CHECK_NEAR(a.gain, 29000.0 / (0.25 * 32767), 0.05);   // normalised
  CHECK(a.kf.count > frames / 250);                       // 220 Hz: ~2 per period
  CHECK(!strcmp(r.files.file(0).name, "amen_170"));
  CHECK(!r.files.file(0).bpm_guessed);
  CHECK(r.files.file(0).overview[64] > 200);              // normalised waveform
  // 24-bit mono: kept mono, top 16 bits
  const Slot &b = r.slots[1];
  CHECK(b.ready && b.frames == 96000 && b.channels == 1);
  CHECK_NEAR(b.pcm[54], 0.5 * 32767 * std::sin(2 * M_PI * 220 * 54 / 48000.0), 3);
  CHECK_NEAR(b.beats, 4, 0);
  // float, no tempo in the name: guessed (2 s = 4 beats at 120)
  CHECK(r.slots[2].ready);
  CHECK(r.files.file(2).bpm_guessed);
  CHECK_NEAR(r.slots[2].bpm, 120, 0.01);
  CHECK_NEAR(r.slots[2].pcm[2 * 54], 0.5 * 32767 * std::sin(2 * M_PI * 220 * 54 / 48000.0), 2);
  // a long one: no fixed slot size any more
  CHECK(r.slots[3].ready && r.slots[3].frames == 400000);
  // memory: exactly the PCM (mono stays mono) plus the counted keyframes
  CHECK(r.slots[1].channels == 1);
  size_t expect = 0;
  for (int s = 0; s < kSlots; ++s)
    expect += (size_t)r.slots[s].frames * r.slots[s].channels * 2 + (r.slots[s].kf.count + 4) * 4;
  CHECK(r.files.used() == expect);
  CHECK(Pool::used == expect);
  CHECK(r.slots[0].kf.count + 4 == r.slots[0].kf.capacity);

  // reloading a slot while it plays: the engine stops reading it first
  r.deck.e.Apply({CMD_SELECT, 0, 0});
  int16_t L[128], R[128];
  r.deck.e.Process(L, R, 128);
  r.files.Load("/BREAKS/float.wav", 0);
  r.files.Step();
  CHECK(!r.slots[0].ready);
  r.Finish();
  CHECK(r.slots[0].ready && r.slots[0].frames == 96000);

  // a missing file: a message, and the slot it was for is empty (its memory freed)
  r.files.Load("/BREAKS/nope.wav", 1);
  r.Finish();
  CHECK(!strcmp(r.files.message(), "Can't open file"));
  CHECK(!r.slots[1].ready && !r.slots[1].pcm);

  // clearing a slot frees its memory once the engine has let go
  const size_t before = Pool::used;
  const size_t slot3 = 400000 * 4 + (size_t)r.slots[3].kf.capacity * 4;
  r.files.Clear(3);
  r.files.Step();
  CHECK(!r.slots[3].ready && !r.slots[3].pcm);
  CHECK(Pool::used == before - slot3);
  CHECK(r.files.used() == Pool::used);
}

static void TestTails() {
  Fs() = FakeFs();
  SD.mkdir("/BREAKS");
  const double fpb = 44100 * 60.0 / 98.0;  // frames a beat at 98 bpm
  // 8 beats and a 0.6-beat tail
  WriteWav("/BREAKS/tail 98bpm.wav", 44100, 2, 16, 1, (uint32_t)lrint(fpb * 8.6), 0.5);
  // 10.7 beats: bars -> 8, beats -> 10
  WriteWav("/BREAKS/odd 98bpm.wav", 44100, 2, 16, 1, (uint32_t)lrint(fpb * 10.7), 0.5);
  // whole beats, named a hair off (as a rounded name is): the file's own length
  WriteWav("/BREAKS/whole 98.1bpm.wav", 44100, 2, 16, 1, (uint32_t)lrint(fpb * 16), 0.5);
  // a hair short of 8 beats: still 8, the whole file
  WriteWav("/BREAKS/short 98bpm.wav", 44100, 2, 16, 1, (uint32_t)lrint(fpb * 7.95), 0.5);
  Rig r;
  r.files.Load("/BREAKS/tail 98bpm.wav", 0);
  r.files.Load("/BREAKS/odd 98bpm.wav", 1);
  r.files.Load("/BREAKS/whole 98.1bpm.wav", 2);
  r.files.Load("/BREAKS/short 98bpm.wav", 3);
  r.Finish();
  CHECK_NEAR(r.slots[0].beats, 8, 0);
  CHECK_NEAR(r.slots[0].bpm, 98, 1e-4);
  CHECK_NEAR(r.slots[0].loop_frames, fpb * 8, 1.0);
  CHECK_NEAR(r.slots[0].fpb(), fpb, 0.01);
  CHECK_NEAR(r.files.file(0).tail, 0.6 * 60 / 98, 0.001);
  CHECK_NEAR(r.slots[1].beats, 8, 0);
  CHECK_NEAR(r.slots[1].fpb(), fpb, 0.01);
  CHECK_NEAR(r.slots[2].beats, 16, 0);
  CHECK(r.slots[2].loop_frames == 0);                    // the whole file
  CHECK_NEAR(r.slots[2].bpm, 98, 0.01);                  // from its length, not the rounded name
  CHECK_NEAR(r.slots[3].beats, 8, 0);
  CHECK(r.slots[3].loop_frames == 0);
  // whole beats instead of bars
  r.files.trim_unit_ = 1;
  r.files.Load("/BREAKS/odd 98bpm.wav", 1);
  r.Finish();
  CHECK_NEAR(r.slots[1].beats, 10, 0);
  CHECK_NEAR(r.slots[1].fpb(), fpb, 0.01);
  // bars of 3 (3/4): 10.7 beats -> 9
  r.files.trim_unit_ = 3;
  r.files.Load("/BREAKS/odd 98bpm.wav", 1);
  r.Finish();
  CHECK_NEAR(r.slots[1].beats, 9, 0);
}

static void TestMonoAndPool() {
  Fs() = FakeFs();
  SD.mkdir("/BREAKS");
  WriteWav("/BREAKS/st_120.wav", 48000, 2, 16, 1, 96000, 0.5);
  // a pool with room for one stereo copy (plus keyframes), not two
  Rig r(96000 * 4 + 96000 * 3);
  r.files.Load("/BREAKS/st_120.wav", 0);
  r.Finish();
  CHECK(r.slots[0].ready);
  r.files.Load("/BREAKS/st_120.wav", 1);
  r.Finish();
  CHECK(!r.slots[1].ready && !r.slots[1].pcm);
  CHECK(!strncmp(r.files.message(), "Full:", 5));
  CHECK(r.slots[0].ready);                       // the other slot is untouched
  // folded to mono it fits, at half the size
  r.files.mono_ = true;
  r.files.Load("/BREAKS/st_120.wav", 1);
  r.Finish();
  CHECK(r.slots[1].ready && r.slots[1].channels == 1);
  CHECK(r.files.file(1).mono);
  CHECK(r.slots[1].pcm[54] == r.slots[0].pcm[2 * 54]);   // (L = R here: the mix is the same)
  // reloading a slot frees what it had first
  const size_t before = Pool::used;
  r.files.Load("/BREAKS/st_120.wav", 1);
  r.Finish();
  CHECK(r.slots[1].ready);
  CHECK(Pool::used == before);
  CHECK(Pool::live.size() == 4u);                // two PCM blocks, two keyframe blocks
}


static void TestProjects() {
  Fs() = FakeFs();
  breaks::BreakProjects pr;
  pr.Scan();
  CHECK(pr.count() == 0);
  CHECK(breaks::BreakProjects::MakeDir());
  CHECK(SD.exists("/BREAKS/PROJECTS"));
  auto put = [](const char *p) { Fs().files[p] = std::make_shared<std::vector<uint8_t>>(); };
  put("/BREAKS/PROJECTS/funk set.TXT");
  put("/BREAKS/PROJECTS/AMEN.TXT");
  put("/BREAKS/PROJECTS/PROJECT 1.TXT");
  put("/BREAKS/PROJECTS/readme.md");
  put("/BREAKS/PROJECTS/a name much too long for us.TXT");
  pr.Scan();
  CHECK(pr.count() == 3);
  CHECK(!strcmp(pr.name(0), "AMEN"));
  CHECK(!strcmp(pr.name(1), "funk set"));
  CHECK(pr.Find("FUNK SET") == 1);
  char n[16];
  pr.FreshName(n, sizeof(n));
  CHECK(!strcmp(n, "PROJECT 2"));
  char t[24] = "  MY  SET   ";
  breaks::BreakProjects::Tidy(t);
  CHECK(!strcmp(t, "MY  SET"));
  char e[8] = "    ";
  breaks::BreakProjects::Tidy(e);
  CHECK(!strcmp(e, "PROJECT"));
  char path[64];
  breaks::BreakProjects::PathOf("AMEN", path, sizeof(path));
  CHECK(!strcmp(path, "/BREAKS/PROJECTS/AMEN.TXT"));
  CHECK(sa::kNameChars[sa::NameCharIndex('q')] == 'Q');
  CHECK(sa::NameCharIndex('!') == 0);
  // the editor: move along, change letters (wrapping), take the tidied name
  sa::NameEditor ed;
  ed.Begin("AB");
  CHECK(ed.open && strlen(ed.text) == 12 && ed.text[2] == ' ');
  ed.Turn(true, 2);     // to the 3rd letter
  ed.Turn(false, 3);    // ' ' -> 'C'
  ed.Turn(true, -5);    // stops at the start
  ed.Turn(false, -2);   // 'A' -> ' ' -> '_' (wraps)
  char out[24];
  ed.Take(out, sizeof(out), "X");
  CHECK(!strcmp(out, "_BC") && !ed.open);
  ed.Begin("");
  ed.Take(out, sizeof(out), "TAPE");
  CHECK(!strcmp(out, "TAPE"));
}

int main() {
  TestBpmFromName();
  TestBrowse();
  TestLoad();
  TestMonoAndPool();
  TestTails();
  TestProjects();
  for (auto &kv : Pool::live) std::free(kv.first);
  if (failures) std::printf("%d FAILED\n", failures);
  else std::printf("all passed\n");
  return failures ? 1 : 0;
}
