// Host test for src/tape/TapeFiles.h: save a tape to a fake SD card, check
// the files, wipe the loops, load it back.
//   c++ -std=c++17 -I. -DTAPE_HOST_TEST tape_files_test.cpp -o tape_files_test && ./tape_files_test
#include "tape_host_shims.h"
bool SDcard_Ready = true;
#include "../../src/tape/TapeFiles.h"

#include <algorithm>
#include <cstdio>

using namespace tape;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static constexpr uint32_t kCap = 30000;

int main(int argc, char **argv) {
  std::vector<int16_t> mem((kTracks + 1) * kCap * 2), pre(4800 * 2);
  std::vector<uint32_t> bits(TapeEngine::UndoBitmapWords(kCap));
  AudioTapeDeck deck;
  deck.e.Init(mem.data(), kCap, pre.data(), 4800, 48000, bits.data());

  // record A (10000 frames) and C (20000 frames)
  std::vector<int16_t> in(2 * 128), out(2 * 128);
  auto run = [&](int frames, int voice) {
    for (int f = 0; f < frames; f += 128) {
      for (int i = 0; i < 128; ++i) {
        in[i] = voice ? (int16_t)((f + i) * voice % 30000 - 15000) : 0;
        in[128 + i] = (int16_t)-in[i];
      }
      deck.e.Process(in.data(), in.data() + 128, out.data(), out.data() + 128, 128);
    }
  };
  deck.Post(CMD_ACTION, 0); run(10240, 3); deck.Post(CMD_ACTION, 0);
  deck.Post(CMD_ACTION, 2); run(20480, 7); deck.Post(CMD_ACTION, 2);
  CHECK(deck.e.track(0).has_audio() && deck.e.track(2).has_audio());
  const uint32_t lenA = deck.e.track(0).length, lenC = deck.e.track(2).length;
  const std::vector<int16_t> a(mem.begin(), mem.begin() + 2 * lenA);
  const std::vector<int16_t> c(mem.begin() + 2 * 2 * kCap, mem.begin() + 2 * 2 * kCap + 2 * lenC);

  TapeFiles files;
  files.Init(&deck, 48000);
  CHECK(files.count() == 0);
  SessionTrack meta[kTracks];
  meta[0].level = 80; meta[2].mod = MOD_STUTTER; meta[2].amount = 75; meta[2].muted = true;
  meta[2].speed = -500; meta[2].stutter_div = 6; meta[2].stutter_pos = 33;
  char fresh[24];
  files.FreshName(fresh, sizeof(fresh));
  CHECK(!strcmp(fresh, "TAPE 1"));
  CHECK(files.StartSave(meta, "MY TAPE"));
  int steps = 0;
  while (files.busy() && steps++ < 10000) files.Step();
  CHECK(!files.busy());
  CHECK(files.count() == 1 && !strcmp(files.name(0), "MY TAPE"));
  CHECK(!strcmp(files.message(), "Saved MY TAPE"));
  CHECK(Fs().files.count("/TAPE/MY TAPE/A.WAV") && Fs().files.count("/TAPE/MY TAPE/C.WAV"));
  CHECK(!Fs().files.count("/TAPE/MY TAPE/B.WAV"));
  CHECK(Fs().files["/TAPE/MY TAPE/A.WAV"]->size() == 44 + lenA * 4);

  // dump the WAVs so they can be checked with another reader
  if (argc > 1) {
    for (const char *n : {"A", "C"}) {
      std::string p = std::string("/TAPE/MY TAPE/") + n + ".WAV";
      FILE *f = std::fopen((std::string(argv[1]) + "/" + n + ".WAV").c_str(), "wb");
      std::fwrite(Fs().files[p]->data(), 1, Fs().files[p]->size(), f);
      std::fclose(f);
    }
  }

  // scribble over the loops, then load the tape back
  deck.Post(CMD_CLEAR, 0);
  for (auto &v : mem) v = 1234;
  CHECK(files.StartLoad("MY TAPE"));
  steps = 0;
  while (files.state() != TapeFiles::LOAD_DONE && steps++ < 10000) {
    files.Step();
    run(128, 0);  // the audio keeps running while loading
  }
  CHECK(files.state() == TapeFiles::LOAD_DONE);
  CHECK(deck.e.track(0).length == lenA && deck.e.track(2).length == lenC);
  CHECK(deck.e.track(1).state == TRACK_EMPTY);
  CHECK(deck.e.master_length() == lenA);
  CHECK(std::equal(a.begin(), a.end(), mem.begin()));
  CHECK(std::equal(c.begin(), c.end(), mem.begin() + 2 * 2 * kCap));
  CHECK(files.session(0).level == 80);
  CHECK(files.session(2).mod == MOD_STUTTER && files.session(2).amount == 75 && files.session(2).muted);
  CHECK(files.session(2).speed == -500 && files.session(2).stutter_div == 6 && files.session(2).stutter_pos == 33);
  CHECK(files.session(0).speed == 1000 && files.session(0).stutter_pos == -1);
  CHECK(!deck.e.locked());

  files.Ack();

  // another name: a second tape, listed by name
  CHECK(files.StartSave(meta, "AMEN"));
  while (files.busy()) files.Step();
  CHECK(files.count() == 2 && !strcmp(files.name(0), "AMEN") && !strcmp(files.name(1), "MY TAPE"));
  CHECK(files.Find("my tape") == 1);

  // saving over a tape with C now empty: C's old loop goes
  deck.Post(CMD_CLEAR, 2);
  run(128 * 64, 0);
  CHECK(!deck.e.track(2).visible());
  CHECK(files.StartSave(meta, "MY TAPE"));
  while (files.busy()) files.Step();
  CHECK(files.count() == 2);
  CHECK(Fs().files.count("/TAPE/MY TAPE/A.WAV") && !Fs().files.count("/TAPE/MY TAPE/C.WAV"));

  // a mono WAV dropped into a folder by hand loads too (no SESSION.TXT)
  {
    Fs().dirs.insert("/TAPE/T009");
    auto w = std::make_shared<std::vector<uint8_t>>();
    const uint32_t frames = 5000;
    auto put = [&](const void *p, size_t n) { const uint8_t *b = (const uint8_t *)p; w->insert(w->end(), b, b + n); };
    auto u32 = [&](uint32_t v) { put(&v, 4); };
    auto u16 = [&](uint16_t v) { put(&v, 2); };
    put("RIFF", 4); u32(36 + frames * 2); put("WAVE", 4);
    put("fmt ", 4); u32(16); u16(1); u16(1); u32(44100); u32(88200); u16(2); u16(16);
    put("LIST", 4); u32(4); put("INFO", 4);          // a chunk to skip
    put("data", 4); u32(frames * 2);
    for (uint32_t i = 0; i < frames; ++i) u16((uint16_t)(int16_t)(i - 2500));
    Fs().files["/TAPE/T009/B.WAV"] = w;
    files.Scan();
    CHECK(files.Find("T009") >= 0);  // an old numbered tape is listed by its folder's name
    CHECK(files.StartLoad("T009"));
    while (files.state() != TapeFiles::LOAD_DONE && files.busy()) { files.Step(); run(128, 0); }
    files.Ack();
    CHECK(deck.e.track(1).length == frames);
    CHECK(mem[2 * kCap * 2 / 2 + 2 * 100] == (int16_t)(100 - 2500));      // left
    CHECK(mem[2 * kCap * 2 / 2 + 2 * 100 + 1] == (int16_t)(100 - 2500));  // doubled to right
  }

  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("tape files: all tests passed\n");
  return 0;
}
