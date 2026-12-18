// TapeFiles: save and load whole tapes (all four tracks) on the SD card.
//
//   /TAPE/T001/SESSION.TXT   lengths, levels, modifiers
//   /TAPE/T001/A.WAV .. D.WAV  16-bit stereo PCM, one per recorded track
//
// Work is done a slice at a time from loop() (Step), never in an interrupt,
// so the screen keeps updating and the audio keeps playing while the card is
// busy. Loading locks the engine, empties the tracks, fills their buffers,
// then starts them all together.
//
// Any 16-bit mono or stereo WAV dropped into a tape folder as A-D.WAV loads
// too (mono is doubled to stereo; a different sample rate just plays at a
// different speed, like tape).

#pragma once

#include "../standalone/NameEditor.h"
#ifdef TAPE_HOST_TEST
#include "tape_host_shims.h"  // in software/test/tape: fake SD card and deck
#else
#include <SD.h>
#include "AudioTapeDeck.h"
#endif

extern bool SDcard_Ready;

namespace tape {

struct SessionTrack {
  uint32_t length = 0;  // frames; 0 = empty
  int level = 100;      // percent
  int mod = 0;
  int amount = 50;      // percent
  bool muted = false;
  int speed = 1000;     // track speed x 1000, negative = reverse
  int stutter_div = 4;
  int stutter_pos = -1;
};

class TapeFiles {
public:
  enum State : uint8_t { IDLE, SAVING, LOAD_WAIT, LOADING, LOAD_DONE };
  static constexpr int kMaxTapes = 64;
  static constexpr int kNameMax = 24;  // a tape is the folder /TAPE/<name> (old ones: T001 ...)
  static constexpr uint32_t kChunkFrames = 4096;      // 16 KB per SD transfer
  static constexpr int kChunksPerStep = 2;

  void Init(AudioTapeDeck *deck, uint32_t sample_rate) {
    deck_ = deck;
    sample_rate_ = sample_rate;
    Scan();
  }

  bool card() const { return SDcard_Ready; }
  bool busy() const { return state_ != IDLE && state_ != LOAD_DONE; }
  State state() const { return state_; }
  int count() const { return count_; }
  const char *name(int i) const { return names_[i]; }
  int Find(const char *name) const {
    for (int i = 0; i < count_; ++i)
      if (!strcasecmp(names_[i], name)) return i;
    return -1;
  }
  // A name not taken yet: TAPE 1, TAPE 2, ...
  void FreshName(char *out, size_t n) const {
    sa::FreshName("TAPE", out, n, [this](const char *x) { return Find(x) >= 0; });
  }
  const char *message() const { return message_; }
  const SessionTrack &session(int k) const { return session_[k]; }

  // 0..100 through the current save or load
  int progress() const {
    return total_frames_ ? (int)((uint64_t)done_frames_ * 100 / total_frames_) : 0;
  }

  // UI has applied the loaded session: back to idle
  void Ack() {
    if (state_ == LOAD_DONE) state_ = IDLE;
  }

  // List the tape folders on the card
  void Scan() {
    count_ = 0;
    if (!SDcard_Ready) return;
    if (!SD.exists("/TAPE")) SD.mkdir("/TAPE");
    File dir = SD.open("/TAPE");
    if (!dir) return;
    while (count_ < kMaxTapes) {
      File f = dir.openNextFile();
      if (!f) break;
      const char *n = f.name();
      if (f.isDirectory() && n[0] != '.' && strlen(n) <= (size_t)kNameMax) {
        snprintf(names_[count_], sizeof(names_[0]), "%s", n);
        ++count_;
      }
      f.close();
    }
    dir.close();
    // by name (the old numbered ones in order: T001, T002 ...)
    for (int i = 1; i < count_; ++i)
      for (int j = i; j > 0 && strcasecmp(names_[j], names_[j - 1]) < 0; --j) {
        char t[kNameMax + 1];
        memcpy(t, names_[j], sizeof(t));
        memcpy(names_[j], names_[j - 1], sizeof(t));
        memcpy(names_[j - 1], t, sizeof(t));
      }
  }

  // Save the tracks that have loops as tape `name` (a new one, or over one)
  bool StartSave(const SessionTrack meta[kTracks], const char *name) {
    if (!SDcard_Ready || busy() || !deck_) return Fail("No SD card");
    if (!SD.exists("/TAPE")) SD.mkdir("/TAPE");
    snprintf(dir_, sizeof(dir_), "/TAPE/%s", name);
    if (SD.exists(dir_)) {
      // saving over it: its old loops go (a track left empty mustn't come back)
      char path[64];
      for (int k = 0; k < kTracks; ++k) {
        TrackPath(path, sizeof(path), k, ".WAV");
        SD.remove(path);
      }
      snprintf(path, sizeof(path), "%s/SESSION.TXT", dir_);
      SD.remove(path);
    } else if (!SD.mkdir(dir_)) {
      return Fail("Can't make folder");
    }

    const TapeEngine &e = deck_->engine();
    total_frames_ = done_frames_ = 0;
    for (int k = 0; k < kTracks; ++k) {
      session_[k] = meta[k];
      const Track &tr = e.track(k);
      session_[k].length = (tr.visible() && tr.has_audio()) ? tr.length : 0;
      total_frames_ += session_[k].length;
    }
    if (!total_frames_) return Fail("Nothing to save");
    if (!WriteSession(e.master_length())) return Fail("Write failed");

    track_ = -1;
    state_ = SAVING;
    snprintf(tape_name_, sizeof(tape_name_), "%s", name);
    NextSaveTrack();
    return true;
  }

  // Replace the current loops with a saved tape
  bool StartLoad(const char *name) {
    if (!SDcard_Ready || busy() || !deck_) return Fail("No SD card");
    snprintf(dir_, sizeof(dir_), "/TAPE/%s", name);
    if (!ReadSession()) return Fail("No SESSION.TXT");
    deck_->Post(CMD_LOCK, 0, 1);
    deck_->Post(CMD_RESET_ALL, 0);
    snprintf(tape_name_, sizeof(tape_name_), "%s", name);
    wait_steps_ = 0;
    state_ = LOAD_WAIT;
    return true;
  }

  // Do a slice of work; call often from loop()
  void Step() {
    switch (state_) {
      case SAVING: StepSave(); break;
      case LOAD_WAIT: {
        // wait until the audio thread has emptied every track
        bool empty = true;
        for (int k = 0; k < kTracks; ++k) empty &= deck_->engine().track(k).state == TRACK_EMPTY;
        if (!empty && ++wait_steps_ % 2000 == 0) {
          // the command queue may have been full: ask again
          deck_->Post(CMD_LOCK, 0, 1);
          deck_->Post(CMD_RESET_ALL, 0);
        }
        if (empty) {
          state_ = LOADING;
          track_ = -1;
          done_frames_ = 0;
          NextLoadTrack();
        }
        break;
      }
      case LOADING: StepLoad(); break;
      default: break;
    }
  }

private:
  AudioTapeDeck *deck_ = nullptr;
  uint32_t sample_rate_ = 48000;
  State state_ = IDLE;
  char names_[kMaxTapes][kNameMax + 1];
  int count_ = 0;
  char dir_[40];
  char message_[40] = "";
  SessionTrack session_[kTracks];
  char tape_name_[kNameMax + 1] = "";
  uint32_t wait_steps_ = 0;

  // current transfer
  File file_;
  int track_ = -1;
  uint32_t frames_ = 0;      // frames in this track's file
  uint32_t offset_ = 0;      // frames done in this track
  int channels_ = 2;
  uint32_t total_frames_ = 0, done_frames_ = 0;

  static int16_t bounce_[kChunkFrames * 2];  // RAM bounce buffer for SD transfers

  bool Fail(const char *msg) {
    snprintf(message_, sizeof(message_), "%s", msg);
    if (file_) file_.close();
    if (state_ == LOAD_WAIT || state_ == LOADING) deck_->Post(CMD_LOCK, 0, 0);
    state_ = IDLE;
    return false;
  }

  void TrackPath(char *buf, size_t n, int k, const char *name) const {
    snprintf(buf, n, "%s/%c%s", dir_, "ABCD"[k], name);
  }

  // ---- session file
  bool WriteSession(uint32_t master) {
    char path[64];
    snprintf(path, sizeof(path), "%s/SESSION.TXT", dir_);
    SD.remove(path);
    File f = SD.open(path, FILE_WRITE);
    if (!f) return false;
    f.printf("tape 1\nrate %lu\nmaster %lu\n", (unsigned long)sample_rate_, (unsigned long)master);
    for (int k = 0; k < kTracks; ++k) {
      const SessionTrack &s = session_[k];
      f.printf("%c %lu %d %d %d %d %d %d %d\n", "ABCD"[k], (unsigned long)s.length, s.level,
               s.mod, s.amount, s.muted ? 1 : 0, s.speed, s.stutter_div, s.stutter_pos);
    }
    f.close();
    return true;
  }

  bool ReadSession() {
    char path[64];
    snprintf(path, sizeof(path), "%s/SESSION.TXT", dir_);
    for (int k = 0; k < kTracks; ++k) session_[k] = SessionTrack();
    File f = SD.open(path, FILE_READ);
    if (!f) {
      // no session: try any A-D.WAV in the folder
      for (int k = 0; k < kTracks; ++k) {
        TrackPath(path, sizeof(path), k, ".WAV");
        session_[k].length = SD.exists(path) ? 0xffffffffu : 0;
      }
      return true;
    }
    char line[64];
    while (f.available()) {
      const size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
      line[n] = 0;
      if (line[1] == ' ' && line[0] >= 'A' && line[0] <= 'D') {
        SessionTrack &s = session_[line[0] - 'A'];
        unsigned long len = 0;
        int lv = 100, mod = 0, amt = 50, mute = 0, spd = 1000, div = 4, pos = -1;
        sscanf(line + 2, "%lu %d %d %d %d %d %d %d", &len, &lv, &mod, &amt, &mute, &spd, &div, &pos);
        s.speed = constrain(spd, -2000, 2000);
        s.stutter_div = constrain(div, 1, (int)kStutterMaxShift);
        s.stutter_pos = constrain(pos, -1, (1 << s.stutter_div) - 1);
        s.length = len;
        s.level = constrain(lv, 0, 100);
        s.mod = constrain(mod, 0, (int)MOD_COUNT - 1);
        s.amount = constrain(amt, 0, 100);
        s.muted = mute != 0;
      }
    }
    f.close();
    return true;
  }

  // ---- saving
  static void Put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
  static void Put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

  void NextSaveTrack() {
    if (file_) file_.close();
    do { ++track_; } while (track_ < kTracks && !session_[track_].length);
    if (track_ >= kTracks) {
      snprintf(message_, sizeof(message_), "Saved %s", tape_name_);
      state_ = IDLE;
      Scan();
      return;
    }
    char path[64];
    TrackPath(path, sizeof(path), track_, ".WAV");
    SD.remove(path);
    file_ = SD.open(path, FILE_WRITE);
    if (!file_) {
      Fail("Write failed");
      return;
    }
    frames_ = session_[track_].length;
    offset_ = 0;
    uint8_t h[44];
    memcpy(h, "RIFF", 4); Put32(h + 4, 36 + frames_ * 4);
    memcpy(h + 8, "WAVEfmt ", 8); Put32(h + 16, 16);
    Put16(h + 20, 1); Put16(h + 22, 2); Put32(h + 24, sample_rate_);
    Put32(h + 28, sample_rate_ * 4); Put16(h + 32, 4); Put16(h + 34, 16);
    memcpy(h + 36, "data", 4); Put32(h + 40, frames_ * 4);
    file_.write(h, 44);
  }

  void StepSave() {
    const int16_t *buf = deck_->engine().track(track_).buf;
    for (int c = 0; c < kChunksPerStep && offset_ < frames_; ++c) {
      const uint32_t n = (frames_ - offset_) < kChunkFrames ? (frames_ - offset_) : kChunkFrames;
      memcpy(bounce_, buf + 2 * offset_, n * 4);  // PSRAM -> RAM
      if (file_.write(bounce_, n * 4) != n * 4) {
        Fail("Card full?");
        return;
      }
      offset_ += n;
      done_frames_ += n;
    }
    if (offset_ >= frames_) NextSaveTrack();
  }

  // ---- loading
  static uint32_t Get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
  static uint16_t Get16(const uint8_t *p) { return p[0] | p[1] << 8; }

  // Open a WAV and position at its sample data; sets frames_ and channels_
  bool OpenWav(const char *path) {
    file_ = SD.open(path, FILE_READ);
    if (!file_) return false;
    uint8_t h[12];
    if (file_.read(h, 12) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return false;
    int bits = 0;
    channels_ = 0;
    while (file_.available()) {
      uint8_t c[8];
      if (file_.read(c, 8) != 8) return false;
      const uint32_t size = Get32(c + 4);
      if (!memcmp(c, "fmt ", 4)) {
        uint8_t f[16];
        if (size < 16 || file_.read(f, 16) != 16) return false;
        if (Get16(f) != 1) return false;  // PCM only
        channels_ = Get16(f + 2);
        bits = Get16(f + 14);
        file_.seek(file_.position() + (size - 16) + (size & 1));
      } else if (!memcmp(c, "data", 4)) {
        if (bits != 16 || (channels_ != 1 && channels_ != 2)) return false;
        frames_ = size / (2 * channels_);
        return true;
      } else {
        file_.seek(file_.position() + size + (size & 1));
      }
    }
    return false;
  }

  void NextLoadTrack() {
    if (file_) file_.close();
    while (true) {
      ++track_;
      if (track_ >= kTracks) {
        FinishLoad();
        return;
      }
      if (!session_[track_].length) continue;
      char path[64];
      TrackPath(path, sizeof(path), track_, ".WAV");
      if (!OpenWav(path)) {
        if (file_) file_.close();
        session_[track_].length = 0;  // missing or not a WAV we can read
        continue;
      }
      const uint32_t cap = deck_->engine().capacity();
      if (frames_ > cap) frames_ = cap;
      if (session_[track_].length < frames_) frames_ = session_[track_].length;
      session_[track_].length = frames_;
      total_frames_ = 0;
      for (int k = track_; k < kTracks; ++k) total_frames_ += session_[k].length == 0xffffffffu ? frames_ : session_[k].length;
      total_frames_ += done_frames_;
      offset_ = 0;
      return;
    }
  }

  void StepLoad() {
    int16_t *buf = deck_->engine().track(track_).buf;
    for (int c = 0; c < kChunksPerStep && offset_ < frames_; ++c) {
      const uint32_t n = (frames_ - offset_) < kChunkFrames ? (frames_ - offset_) : kChunkFrames;
      const uint32_t bytes = n * 2 * channels_;
      if ((uint32_t)file_.read(bounce_, bytes) != bytes) {
        frames_ = offset_;  // short file: keep what we have
        break;
      }
      int16_t *dst = buf + 2 * offset_;
      if (channels_ == 2) {
        memcpy(dst, bounce_, bytes);
      } else {
        for (uint32_t i = 0; i < n; ++i) dst[2 * i] = dst[2 * i + 1] = bounce_[i];
      }
      offset_ += n;
      done_frames_ += n;
    }
    if (offset_ >= frames_) {
      session_[track_].length = frames_;
      NextLoadTrack();
    }
  }

  void FinishLoad() {
    // start every loaded track in the same audio block, shortest first so
    // the shortest loop becomes the master length
    for (int k = 0; k < kTracks; ++k)
      if (session_[k].length < 64) session_[k].length = 0;
    bool posted[kTracks] = {};
    for (int n = 0; n < kTracks; ++n) {
      int best = -1;
      for (int k = 0; k < kTracks; ++k)
        if (!posted[k] && session_[k].length &&
            (best < 0 || session_[k].length < session_[best].length)) best = k;
      if (best < 0) break;
      posted[best] = true;
      deck_->Post(CMD_LOADED, best, (int32_t)session_[best].length);
    }
    deck_->Post(CMD_LOCK, 0, 0);
    snprintf(message_, sizeof(message_), "Loaded %s", tape_name_);
    state_ = LOAD_DONE;
  }
};

DMAMEM int16_t TapeFiles::bounce_[TapeFiles::kChunkFrames * 2];

}  // namespace tape
