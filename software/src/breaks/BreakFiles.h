// BreakFiles: browse the SD card and load breaks into the four slots.
//
//   /BREAKS/...            any folders you like (by BPM, say: /BREAKS/170/)
//   /BREAKS/SETTINGS.TXT   settings, and which file each slot had
//
// A file's tempo comes from its name: a number followed by "bpm"
// ("Think 98bpm.wav"), else the last number between 50 and 250
// ("amen_170.wav"). The loop is then the whole bars (or beats: trim_unit_)
// that fit at that tempo, and anything past them is a tail that never plays,
// so a file needn't be trimmed exactly. A file within a tenth of a beat of
// whole beats is taken as exactly that long. Without a tempo in the name, the
// whole length is taken as 1, 2, 4 .. 64 beats and the tempo guessed.
//
// WAV: PCM 16 / 24 / 32-bit or 32-bit float, mono or stereo, any sample rate.
//
// Memory: the slots share one pool (PSRAM on the module). Each load takes just
// what its sample needs: 2 bytes a frame per channel, plus 4 bytes a keyframe
// (counted in a first pass, so only those are stored). Mono files stay mono,
// and with `mono_` set stereo files are folded to mono, for half the room.
// A load that doesn't fit is refused, not cut short.
//
// Work is done a slice at a time from loop() (Step), never in an interrupt.
// Loading a slot first asks the audio thread to stop reading it (and waits
// until it has), frees what the slot had, reads the file into new memory,
// finds its keyframes, and hands it back.

#pragma once

#ifdef BREAKS_HOST_TEST
#include "break_host_shims.h"  // in software/test/breaks: fake SD card and deck
#else
#include <SD.h>
#include "AudioBreakDeck.h"
#endif

#include <ctype.h>
#include <stdlib.h>

extern bool SDcard_Ready;

namespace breaks {

static constexpr const char *kRoot = "/BREAKS";
static constexpr int kOverview = 128;  // waveform columns

// Where slot memory comes from: alloc returns null when there's no room
struct Memory {
  void *(*alloc)(size_t) = nullptr;
  void (*free)(void *) = nullptr;
  size_t budget = 0;  // bytes in the pool, for the free-space readout
};

// What the UI keeps for each slot (the engine has the audio)
struct SlotFile {
  char path[128] = "";
  char name[24] = "";     // shown on screen
  float bpm = 0;          // as loaded
  bool bpm_guessed = false;
  bool mono = false;
  float tail = 0;         // seconds past the loop that never play
  uint8_t overview[kOverview] = {};  // peak per column, 0..255
};

// The tempo in a file name, or 0
inline float BpmFromName(const char *name) {
  float last = 0;
  for (const char *p = name; *p; ) {
    if (!isdigit((unsigned char)*p)) { ++p; continue; }
    const char *q = p;
    long v = 0;
    while (isdigit((unsigned char)*q)) v = v * 10 + (*q++ - '0');
    if (q - p > 3) { p = q; continue; }  // a long number is not a tempo
    float f = (float)v;
    if (*q == '.' && isdigit((unsigned char)q[1])) {  // 172.5
      f += (q[1] - '0') * 0.1f;
      q += 2;
      while (isdigit((unsigned char)*q)) ++q;
    }
    const char *t = q;
    while (*t == ' ' || *t == '_' || *t == '-') ++t;
    const bool tagged = (tolower(t[0]) == 'b' && tolower(t[1]) == 'p' && tolower(t[2]) == 'm');
    if (f >= 50 && f <= 250) {
      if (tagged) return f;
      last = f;
    }
    p = q;
  }
  return last;
}

// No tempo in the name: take the length as 1, 2, 4 .. 64 beats, whichever
// puts the tempo nearest 120 within 80 .. 180
inline float GuessBpm(double seconds, int *beats) {
  float best = 120;
  int best_b = 4;
  double err = 1e9;
  for (int b = 1; b <= 64; b *= 2) {
    const double bpm = b * 60.0 / seconds;
    if (bpm < 80 || bpm > 180) continue;
    if (fabs(bpm - 120) < err) { err = fabs(bpm - 120); best = (float)bpm; best_b = b; }
  }
  *beats = best_b;
  return best;
}

class BreakFiles {
public:
  enum State : uint8_t { IDLE, CLEAR_WAIT, READING, COUNTING, ANALYSING };
  static constexpr int kMaxEntries = 192;  // (a busy tempo folder can hold over 100)
  static constexpr int kNameLen = 64;
  static constexpr uint32_t kChunkFrames = 2048;
  static constexpr int kChunksPerStep = 4;
  static constexpr uint32_t kAnalysePerStep = 16384;

  void Init(AudioBreakDeck *deck, Slot *slots, uint32_t sample_rate, const Memory &mem) {
    deck_ = deck;
    slots_ = slots;
    sample_rate_ = sample_rate;
    mem_ = mem;
    strcpy(dir_, kRoot);
    if (SDcard_Ready && !SD.exists(kRoot)) SD.mkdir(kRoot);
    Scan();
  }

  bool card() const { return SDcard_Ready; }
  bool busy() const { return state_ != IDLE || queued_; }
  State state() const { return state_; }
  int loading_slot() const { return state_ != IDLE ? slot_ : -1; }
  const char *message() const { return message_; }
  const SlotFile &file(int s) const { return files_[s]; }
  // 0..100 through the load in progress
  int progress() const {
    const uint32_t f = frames_ ? frames_ : 1;
    if (state_ == READING) return (int)((uint64_t)offset_ * 70 / f);
    if (state_ == COUNTING) return 70 + (int)((uint64_t)analyzer_.progress_frames() * 15 / f);
    if (state_ == ANALYSING) return 85 + (int)((uint64_t)analyzer_.progress_frames() * 15 / f);
    return 0;
  }

  // Memory the slots use, and what's left of the pool
  size_t used() const {
    size_t u = 0;
    for (int s = 0; s < kSlots; ++s) u += bytes_[s];
    return u;
  }
  size_t free_bytes() const { const size_t u = used(); return mem_.budget > u ? mem_.budget - u : 0; }
  // Seconds of 44.1 kHz audio that would still fit (stereo, or mono)
  float free_seconds(int channels) const {
    return (float)free_bytes() / (channels * 2.0f + kKfBytesPerFrame) / 44100.0f;
  }

  // ---- the browser
  const char *dir() const { return dir_; }
  int count() const { return count_; }
  const char *entry(int i) const { return names_[i]; }
  bool is_dir(int i) const { return dirs_[i]; }
  bool at_root() const { return strcmp(dir_, kRoot) == 0; }

  // List the current folder: ".." (below the root), folders, then WAV files
  void Scan() {
    count_ = 0;
    if (!SDcard_Ready) return;
    if (!at_root()) Add("..", true);
    File d = SD.open(dir_);
    if (!d) {
      strcpy(dir_, kRoot);
      d = SD.open(dir_);
      if (!d) return;
    }
    while (count_ < kMaxEntries) {
      File f = d.openNextFile();
      if (!f) break;
      const char *n = f.name();
      if (n[0] != '.') {
        // (the projects folder holds sessions, not samples)
        if (f.isDirectory()) { if (!at_root() || strcasecmp(n, "PROJECTS")) Add(n, true); }
        else if (IsWav(n)) Add(n, false);
      }
      f.close();
    }
    d.close();
    // folders first, then by name (numbers in order: 90 before 170)
    const int first = at_root() ? 0 : 1;
    for (int i = first + 1; i < count_; ++i)
      for (int j = i; j > first && Before(j, j - 1); --j) Swap(j, j - 1);
  }

  // Open a folder (or go up); returns false for a file
  bool Enter(int i) {
    if (i < 0 || i >= count_ || !dirs_[i]) return false;
    if (!strcmp(names_[i], "..")) {
      char *slash = strrchr(dir_, '/');
      if (slash && slash != dir_) *slash = 0;
    } else if (strlen(dir_) + strlen(names_[i]) + 2 < sizeof(dir_)) {
      strcat(dir_, "/");
      strcat(dir_, names_[i]);
    }
    Scan();
    return true;
  }

  // Load entry `i` of the browser into `slot`
  bool LoadEntry(int i, int slot) {
    if (i < 0 || i >= count_ || dirs_[i]) return false;
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", dir_, names_[i]);
    return Load(path, slot);
  }

  // Load a file into a slot (queued if a load is running)
  bool Load(const char *path, int slot) {
    if (!SDcard_Ready || slot < 0 || slot >= kSlots) return Fail("No SD card");
    snprintf(queue_[slot], sizeof(queue_[slot]), "%s", path);
    queued_ |= 1u << slot;
    if (state_ == IDLE) Next();
    return true;
  }

  // Forget a slot's file (the slot goes silent, its memory freed once the
  // audio thread has let go); cancels a load into it
  void Clear(int slot) {
    queued_ &= ~(1u << slot);
    if (state_ != IDLE && slot_ == slot) Fail("Cancelled");
    PostClear(slot);
    release_ |= 1u << slot;
    files_[slot] = SlotFile();
  }

  // Do a slice of work; call often from loop()
  void Step() {
    if (release_ && Released()) {
      for (int s = 0; s < kSlots; ++s)
        if ((release_ & (1u << s)) && !(state_ != IDLE && slot_ == s)) Release(s);
      release_ = 0;
    }
    switch (state_) {
      case IDLE: if (queued_) Next(); break;
      case CLEAR_WAIT:
        // the audio thread has let go of the slot
        if (Released()) Open();
        else if (++wait_ % 2000 == 0) PostClear(slot_);
        break;
      case READING: StepRead(); break;
      case COUNTING:
        if (analyzer_.Step(kAnalysePerStep)) StoreKeyframes();
        break;
      case ANALYSING:
        if (analyzer_.Step(kAnalysePerStep)) Finish();
        break;
    }
  }

  bool mono_ = false;      // fold stereo files to mono as they load
  int trim_unit_ = 4;      // loops are whole multiples of this many beats (a bar, or 1)

private:
  static constexpr double kWholeBeat = 0.1;  // this close to whole beats counts as whole
  static constexpr float kKfBytesPerFrame = 0.75f;  // (measured on drum loops: a keyframe per ~5.5 frames)

  AudioBreakDeck *deck_ = nullptr;
  Slot *slots_ = nullptr;
  Memory mem_;
  size_t bytes_[kSlots] = {};
  uint32_t release_ = 0;     // slots whose memory to free once the engine has let go
  uint32_t clears_posted_ = 0;
  uint32_t sample_rate_ = 48000;
  State state_ = IDLE;
  char message_[24] = "";
  SlotFile files_[kSlots];
  char queue_[kSlots][128];
  uint32_t queued_ = 0;
  uint32_t wait_ = 0;

  char dir_[128];
  char names_[kMaxEntries][kNameLen];
  bool dirs_[kMaxEntries];
  int count_ = 0;

  // the load in progress
  int slot_ = 0;
  SlotFile pending_;
  File file_;
  uint32_t frames_ = 0, offset_ = 0;
  uint32_t file_rate_ = 48000;
  int channels_ = 2, bits_ = 16;
  int store_ch_ = 2;          // channels kept in memory
  Keyframes count_kf_;        // the first pass: only counts
  bool float_ = false;
  int32_t peak_ = 0;
  KeyframeAnalyzer analyzer_;

  static uint8_t bounce_[kChunkFrames * 8];  // RAM bounce buffer for SD reads

  static bool IsWav(const char *n) {
    const size_t l = strlen(n);
    return l > 4 && n[l - 4] == '.' && tolower(n[l - 3]) == 'w' && tolower(n[l - 2]) == 'a' && tolower(n[l - 1]) == 'v';
  }

  void Add(const char *n, bool dir) {
    if (strlen(n) >= (size_t)kNameLen) return;  // (a cut name could not be opened)
    snprintf(names_[count_], kNameLen, "%s", n);
    dirs_[count_] = dir;
    ++count_;
  }

  // natural order: digits compare as numbers
  static int NatCmp(const char *a, const char *b) {
    while (*a && *b) {
      if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
        const long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
      } else {
        const int x = tolower((unsigned char)*a++), y = tolower((unsigned char)*b++);
        if (x != y) return x < y ? -1 : 1;
      }
    }
    return *a ? 1 : *b ? -1 : 0;
  }
  bool Before(int i, int j) const {
    if (dirs_[i] != dirs_[j]) return dirs_[i];
    return NatCmp(names_[i], names_[j]) < 0;
  }
  void Swap(int i, int j) {
    char t[kNameLen];
    memcpy(t, names_[i], kNameLen);
    memcpy(names_[i], names_[j], kNameLen);
    memcpy(names_[j], t, kNameLen);
    const bool d = dirs_[i];
    dirs_[i] = dirs_[j];
    dirs_[j] = d;
  }

  bool Fail(const char *msg) {
    if (msg != message_) snprintf(message_, sizeof(message_), "%s", msg);
    if (file_) file_.close();
    state_ = IDLE;
    return false;
  }

  void PostClear(int slot) {
    if (deck_->Post(CMD_SLOT_CLEAR, 0, slot)) ++clears_posted_;
  }
  // every clear posted so far has been done by the audio thread
  bool Released() const { return deck_->engine().clears() == clears_posted_; }

  void Release(int s) {
    Slot &sl = slots_[s];
    if (sl.pcm) mem_.free(sl.pcm);
    if (sl.kf.time) mem_.free(sl.kf.time);
    sl.pcm = nullptr;
    sl.kf = Keyframes();
    sl.frames = 0;
    bytes_[s] = 0;
  }

  void Next() {
    for (int s = 0; s < kSlots; ++s) {
      if (!(queued_ & (1u << s))) continue;
      queued_ &= ~(1u << s);
      slot_ = s;
      pending_ = SlotFile();
      snprintf(pending_.path, sizeof(pending_.path), "%s", queue_[s]);
      PostClear(s);
      wait_ = 0;
      state_ = CLEAR_WAIT;
      return;
    }
  }

  static uint32_t Get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
  static uint16_t Get16(const uint8_t *p) { return p[0] | p[1] << 8; }

  // Open a WAV and position at its sample data
  bool OpenWav(const char *path) {
    file_ = SD.open(path, FILE_READ);
    if (!file_) return false;
    uint8_t h[12];
    if (file_.read(h, 12) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return false;
    channels_ = 0;
    bits_ = 0;
    while (file_.available()) {
      uint8_t c[8];
      if (file_.read(c, 8) != 8) return false;
      const uint32_t size = Get32(c + 4);
      if (!memcmp(c, "fmt ", 4)) {
        uint8_t f[40] = {};
        const uint32_t n = size < sizeof(f) ? size : sizeof(f);
        if (size < 16 || (uint32_t)file_.read(f, n) != n) return false;
        uint16_t fmt = Get16(f);
        if (fmt == 0xFFFE && size >= 26) fmt = Get16(f + 24);  // extensible: its sub-format
        if (fmt != 1 && fmt != 3) return false;
        channels_ = Get16(f + 2);
        file_rate_ = Get32(f + 4);
        bits_ = Get16(f + 14);
        float_ = fmt == 3;
        file_.seek(file_.position() + (size - n) + (size & 1));
      } else if (!memcmp(c, "data", 4)) {
        const bool ok = (channels_ == 1 || channels_ == 2) &&
            (float_ ? bits_ == 32 : (bits_ == 16 || bits_ == 24 || bits_ == 32));
        if (!ok) return false;
        frames_ = size / (channels_ * (bits_ / 8));
        return frames_ > 0;
      } else {
        file_.seek(file_.position() + size + (size & 1));
      }
    }
    return false;
  }

  void Open() {
    if (!OpenWav(pending_.path)) {
      Release(slot_);  // (the slot was cleared for it: free what it had)
      Fail(file_ ? "Not a WAV I read" : "Can't open file");
      return;
    }
    // the slot's old sample goes, then room for this one
    Release(slot_);
    store_ch_ = (channels_ == 1 || mono_) ? 1 : 2;
    Slot &s = slots_[slot_];
    const uint64_t need = (uint64_t)frames_ * store_ch_ * 2;
    s.pcm = need < 0x7FFFFFFF ? (int16_t *)mem_.alloc((size_t)need) : nullptr;
    if (!s.pcm) {
      NoRoom();
      return;
    }
    s.channels = store_ch_;
    bytes_[slot_] = (size_t)need;
    offset_ = 0;
    peak_ = 1;
    state_ = READING;
  }

  void NoRoom() {
    Release(slot_);
    const float sec = free_seconds(store_ch_);
    char msg[24];
    snprintf(msg, sizeof(msg), "Full: %d.%ds free", (int)sec, (int)(sec * 10) % 10);
    Fail(msg);
  }

  inline int16_t Convert(const uint8_t *p) const {
    if (float_) {
      float f;
      memcpy(&f, p, 4);
      const float v = f * 32767.0f;
      return v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int16_t)lrintf(v);
    }
    if (bits_ == 16) return (int16_t)Get16(p);
    if (bits_ == 24) return (int16_t)(p[1] | p[2] << 8);
    return (int16_t)(p[2] | p[3] << 8);
  }

  void StepRead() {
    Slot &s = slots_[slot_];
    const int bpf = channels_ * (bits_ / 8);  // bytes per frame
    for (int c = 0; c < kChunksPerStep && offset_ < frames_; ++c) {
      const uint32_t n = (frames_ - offset_) < kChunkFrames ? (frames_ - offset_) : kChunkFrames;
      const uint32_t bytes = n * bpf;
      if ((uint32_t)file_.read(bounce_, bytes) != bytes) {
        frames_ = offset_;  // short file: keep what we have
        break;
      }
      int16_t *dst = s.pcm + store_ch_ * offset_;
      const int bps = bits_ / 8;
      for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *p = bounce_ + i * bpf;
        const int16_t l = Convert(p);
        const int16_t r = channels_ == 2 ? Convert(p + bps) : l;
        if (store_ch_ == 1) {
          const int16_t m = channels_ == 2 ? (int16_t)(((int32_t)l + r) / 2) : l;
          dst[i] = m;
          const int32_t a = m < 0 ? -m : m;
          if (a > peak_) peak_ = a;
        } else {
          dst[2 * i] = l;
          dst[2 * i + 1] = r;
          const int32_t a = l < 0 ? -l : l, b = r < 0 ? -r : r;
          if (a > peak_) peak_ = a;
          if (b > peak_) peak_ = b;
        }
      }
      offset_ += n;
    }
    if (offset_ >= frames_) {
      file_.close();
      if (frames_ < 256) {
        Release(slot_);
        Fail("Too short");
        return;
      }
      s.frames = frames_;
      count_kf_ = Keyframes();  // (no storage: the first pass counts)
      analyzer_.Begin(s.pcm, frames_, store_ch_, &count_kf_);
      state_ = COUNTING;
    }
  }

  // The count is in: store exactly that many keyframes on a second pass
  void StoreKeyframes() {
    Slot &s = slots_[slot_];
    const uint32_t n = count_kf_.count + 4;
    s.kf.time = (uint32_t *)mem_.alloc((size_t)n * 4);
    if (!s.kf.time) {
      NoRoom();
      return;
    }
    s.kf.capacity = n;
    bytes_[slot_] += (size_t)n * 4;
    analyzer_.Begin(s.pcm, s.frames, store_ch_, &s.kf);
    state_ = ANALYSING;
  }

  void Finish() {
    Slot &s = slots_[slot_];
    // tempo and length in beats
    const char *base = strrchr(pending_.path, '/');
    base = base ? base + 1 : pending_.path;
    const double seconds = s.frames / (double)file_rate_;
    float bpm = BpmFromName(base);
    int beats;
    s.loop_frames = 0;  // (all of it)
    pending_.tail = 0;
    if (bpm > 0) {
      const double exact = seconds * bpm / 60.0;
      const bool whole = fabs(exact - lround(exact)) < kWholeBeat && lround(exact) >= 1;
      beats = whole ? (int)lround(exact) : (int)floor(exact + kWholeBeat);
      const int all = beats;
      if (beats >= trim_unit_) beats -= beats % trim_unit_;
      if (beats < 1) beats = 1;
      if (whole && beats == all) {
        // whole beats already: the file's own length (exact, whatever the name rounded)
        s.bpm = (float)(beats * 60.0 / seconds);
      } else {
        // a tail: the loop is the beats at the named tempo, and the rest never plays
        const double loop_sec = beats * 60.0 / bpm;
        s.loop_frames = loop_sec * file_rate_;
        pending_.tail = (float)(seconds - loop_sec);
        s.bpm = bpm;
      }
      pending_.bpm_guessed = false;
    } else {
      bpm = GuessBpm(seconds, &beats);
      s.bpm = (float)(beats * 60.0 / seconds);
      pending_.bpm_guessed = true;
    }
    s.beats = (float)beats;
    pending_.bpm = bpm;
    s.rate = (float)file_rate_ / (float)sample_rate_;
    s.gain = normalise_ ? 29000.0f / (float)peak_ : 1.0f;  // (peaks to about -1 dBFS)
    if (s.gain > 8.0f) s.gain = 8.0f;
    // the waveform, a peak per column
    for (int c = 0; c < kOverview; ++c) {
      const uint32_t a = (uint32_t)((uint64_t)s.frames * c / kOverview);
      const uint32_t b = (uint32_t)((uint64_t)s.frames * (c + 1) / kOverview);
      int32_t pk = 0;
      for (uint32_t i = a; i < b; i += 4) {
        const int32_t v = store_ch_ == 1 ? s.pcm[i] : (s.pcm[2 * i] + s.pcm[2 * i + 1]) / 2;
        const int32_t m = v < 0 ? -v : v;
        if (m > pk) pk = m;
      }
      const int32_t scaled = (int32_t)(pk * s.gain) >> 7;
      pending_.overview[c] = (uint8_t)(scaled > 255 ? 255 : scaled);
    }
    size_t n = 0;  // the name without its folder, cut to fit
    for (; base[n] && n + 1 < sizeof(pending_.name); ++n) pending_.name[n] = base[n];
    pending_.name[n] = 0;
    char *dot = strrchr(pending_.name, '.');
    if (dot) *dot = 0;
    pending_.mono = store_ch_ == 1;
    files_[slot_] = pending_;
    deck_->Post(CMD_SLOT_READY, 0, slot_);
    snprintf(message_, sizeof(message_), "Loaded %c%s", "ABXY"[slot_], store_ch_ == 1 ? " (mono)" : "");
    state_ = IDLE;
    if (queued_) Next();
  }

public:
  bool normalise_ = true;
};

#ifndef BREAKS_HOST_TEST
DMAMEM
#endif
uint8_t BreakFiles::bounce_[BreakFiles::kChunkFrames * 8];

}  // namespace breaks
