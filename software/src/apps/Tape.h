// Tape: a four-track stereo tape looper for the O.R.N.8 (Teensy 4.1)
//
// Four stereo loop tracks in PSRAM with record / play / overdub, synced to
// MIDI clock (or free, where the first loop sets the length), with
// bar-quantised actions and a trigger input per track.
//
// This app is the only performance app in the T41_TAPE image, which lives in
// multiboot slot 2 (boot menu "X"). See docs/_apps/Tape.md.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#pragma once

#include <math.h>
#include "../AudioIO.h"
#include "../tape/AudioTapeDeck.h"
#include "../tape/TapeFiles.h"
#include "../HSMIDI.h"

extern "C" uint8_t external_psram_size;

OC_APP_CLASS(AppTape, TWOCCS("TP"), "Tape", "Tape Looper") {
public:
  OC_APP_INTERFACE_DECLARE(AppTape, 0);

  static constexpr int kTracks = tape::kTracks;
  static constexpr int kSampleRate = (int)AUDIO_SAMPLE_RATE_EXACT;
  static constexpr uint32_t kPrerollFrames = kSampleRate / 4;  // > grace window

  enum Page : uint8_t {
    PAGE_DECK, PAGE_TRACK, PAGE_FX, PAGE_CV, PAGE_TAPES, PAGE_SETTINGS, PAGE_SYSTEM, PAGE_COUNT
  };

  // ---- tapes on the SD card
  tape::TapeFiles files_;
  int tape_cursor_ = 0;          // 0 = "save new", then saved tapes newest first
  uint32_t confirm_until_ = 0;   // load needs a second Z within this time
  int confirm_tape_ = -1;

  // ---- settings file: saved a few seconds after the last change
  static constexpr const char *kSettingsPath = "/TAPE/SETTINGS.TXT";
  bool settings_dirty_ = false;
  uint32_t settings_changed_ = 0;

  // ---- track page: per-track level, speed and modifier
  // rows: Level, Speed, Reverse, Modifier, then Chance (scramble) or
  // Window + Position (stutter)
  enum TrackItem : uint8_t { TI_LEVEL, TI_SPEED, TI_REVERSE, TI_MOD, TI_P1, TI_P2 };
  int mod_[4] = {0, 0, 0, 0};
  int mod_amt_[4] = {50, 50, 50, 50};  // scramble chance, percent
  int stutter_div_[4] = {4, 4, 4, 4};  // 1..6 = 1/2 .. 1/64
  int stutter_pos_[4] = {-1, -1, -1, -1};  // window index, -1 = auto
  float track_speed_[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  bool track_rev_[4] = {false, false, false, false};
  int track_cursor_ = 0, track_scroll_ = 0;

  // ---- tape page: global character, percent (order = tape::TapeFx)
  int fx_[tape::FX_COUNT] = {0, 0, 0, 0, 0, 0, 100, 0, 0, 0};
  int fx_cursor_ = 0, fx_scroll_ = 0;

  // ---- CV page: what each of the 8 inputs controls
  enum CvDest : uint8_t {
    CVD_OFF, CVD_SPEED,
    CVD_FX,                          // + tape::TapeFx
    CVD_LEVEL = CVD_FX + tape::FX_COUNT,  // + track
    CVD_TSPEED = CVD_LEVEL + 4,
    CVD_STUTTER = CVD_TSPEED + 4,
    CVD_CHANCE = CVD_STUTTER + 4,
    CVD_COUNT = CVD_CHANCE + 4
  };
  static constexpr int kCvIns = 8;
  int cv_map_[kCvIns] = {CVD_SPEED, CVD_FX + tape::FX_WOW, CVD_FX + tape::FX_TONE,
                         CVD_FX + tape::FX_DRIVE, CVD_LEVEL, CVD_LEVEL + 1, CVD_LEVEL + 2,
                         CVD_LEVEL + 3};
  int cv_cursor_ = 0, cv_scroll_ = 0;
  volatile float cv_volts_[kCvIns] = {};  // last readings, for the CV page

  // ---- settings (SD persistence comes in phase 7)
  enum ClockSource : uint8_t { SRC_ANY, SRC_DIN, SRC_USB, SRC_HOST, SRC_COUNT };
  enum Setting : uint8_t {
    SET_QUANTIZE, SET_BEATS, SET_CLOCK_SRC, SET_FOLLOW, SET_MONITOR,
    SET_SPEED_MODE, SET_MOTOR, SET_OUTS, SET_LENGTH, SET_TRIG, SET_COUNT
  };
  bool fit_length_ = false;    // free loops rounded to the first loop (else own length)
  bool trig_quantize_ = false; // TR1-4 wait for the grid (else immediate)
  bool outs_trig_ = false;     // CV outs 5-8: loop ramps (false) or loop-start triggers
  enum SpeedMode : uint8_t { SPEED_VARI, SPEED_SEMI, SPEED_RATIO, SPEED_MODE_COUNT };
  static constexpr int kMotors = 4;
  int speed_mode_ = SPEED_VARI;
  int motor_ = 2;              // instant / fast / medium / slow
  float speed_mag_ = 1.0f;     // left encoder: tape speed (magnitude)
  bool reverse_ = false;       // left push: direction
  int quantize_ = tape::Q_BAR;
  int beats_ = 4;
  int clock_src_ = SRC_ANY;
  bool follow_ = true;
  bool monitor_ = true;
  int set_cursor_ = 0;
  int set_scroll_ = 0;

  // Boot targets, matching the slot-0 boot menu buttons A/B/X/Y
  static constexpr int kBootChoices = 4;
  static constexpr const char *kBootNames[kBootChoices] = {
    "A Phazerville+Audio", "B Phazerville MIDI", "X Tape", "Y HW debug"
  };

  // ---- audio
  AudioTapeDeck *deck_ = nullptr;
  uint32_t frames_per_track_ = 0;
  const char *audio_error_ = nullptr;

  // ---- trigger inputs (core ISR)
  uint32_t last_gates_ = 0;
  uint32_t gate_flash_until_[kTracks] = {0, 0, 0, 0};
  volatile uint32_t gate_edges_ = 0;

  // ---- UI state
  Page page_ = PAGE_DECK;
  Page last_page_ = PAGE_TRACK;  // where holding right push on the deck returns to
  int selected_ = 0;
  bool muted_[kTracks] = {false, false, false, false};
  int level_[kTracks] = {100, 100, 100, 100};  // percent
  bool z_combo_ = false;  // Z was used as a modifier during this press
  bool l_combo_ = false;  // this left push was part of Z + left
  int boot_cursor_ = 0;

  const char *toast_ = nullptr;
  char toast_buf_[16];
  uint32_t toast_until_ = 0;

  // ---- reels animation
  float motor_speed_ = 0.0f;  // engine motor speed, for the reels
  float angle_l_ = 0.0f, angle_r_ = 0.0f;
  float fill_ = 0.0f;   // 0..1: how much tape is on the right-hand reel
  uint32_t last_us_ = 0;


  void Toast(const char *msg) {
    toast_ = msg;
    toast_until_ = millis() + 700;
  }

  // ---- audio setup: called once from Init()
  void SetupAudio() {
    if (!(I2S2_Audio_ADC && I2S2_Audio_DAC)) {
      audio_error_ = "No audio I/O";
      return;
    }
    if (!external_psram_size) {
      audio_error_ = "No PSRAM";
      return;
    }
    // Split PSRAM into 5 equal regions: 4 tracks + 1 for undo.
    // Keep 256KB back for the pre-roll and anything else that wants EXTMEM.
    int16_t *preroll = (int16_t *)extmem_malloc(kPrerollFrames * 4);
    const uint32_t bytes = (uint32_t)external_psram_size * 1024u * 1024u - 256u * 1024u;
    frames_per_track_ = bytes / (kTracks + 1) / 4;  // stereo int16
    int16_t *mem = (int16_t *)extmem_malloc((size_t)frames_per_track_ * 4 * (kTracks + 1));
    // undo bitmap (~13KB) lives in fast RAM2
    uint32_t *undo_bits = (uint32_t *)malloc(tape::TapeEngine::UndoBitmapWords(frames_per_track_) * 4);
    if (!mem || !preroll || !undo_bits) {
      audio_error_ = "PSRAM alloc fail";
      frames_per_track_ = 0;
      return;
    }

    deck_ = new AudioTapeDeck();
    deck_->Init(mem, frames_per_track_, preroll, kPrerollFrames, kSampleRate, undo_bits);
    PushSettings();
    AudioStream &in = OC::AudioIO::InputStream();
    AudioStream &out = OC::AudioIO::DirectOutput();  // after the deck exists
    new AudioConnection(in, 0, *deck_, 0);
    new AudioConnection(in, 1, *deck_, 1);
    new AudioConnection(*deck_, 0, out, 0);
    new AudioConnection(*deck_, 1, out, 1);
  }

  void PushSettings() {
    Post(tape::CMD_QUANTIZE, 0, quantize_);
    Post(tape::CMD_BEATS, 0, beats_);
    Post(tape::CMD_FOLLOW, 0, follow_);
    Post(tape::CMD_MONITOR, 0, monitor_);
    Post(tape::CMD_FIT_LENGTH, 0, fit_length_);
    Post(tape::CMD_TRIG_QUANTIZE, 0, trig_quantize_);
    PushMotor();
    PushSpeed();
    for (int i = 0; i < tape::FX_COUNT; ++i) Post(tape::CMD_FX, i, fx_[i] * 10);
    for (int k = 0; k < kTracks; ++k) {
      Post(tape::CMD_LEVEL, k, level_[k] * tape::kUnity / 100);
      Post(tape::CMD_MOD, k, mod_[k]);
      Post(tape::CMD_MOD_AMOUNT, k, mod_amt_[k] * 10);
      Post(tape::CMD_STUTTER_DIV, k, stutter_div_[k]);
      Post(tape::CMD_STUTTER_POS, k, stutter_pos_[k]);
      PushTrackSpeed(k);
    }
  }

  void MarkDirty() {
    settings_dirty_ = true;
    settings_changed_ = millis();
  }

  void SaveSettings() {
    settings_dirty_ = false;
    if (!SDcard_Ready) return;
    if (!SD.exists("/TAPE")) SD.mkdir("/TAPE");
    SD.remove(kSettingsPath);
    File f = SD.open(kSettingsPath, FILE_WRITE);
    if (!f) return;
    f.printf("quantize %d\nbeats %d\nclock %d\nfollow %d\nmonitor %d\n",
             quantize_, beats_, clock_src_, follow_ ? 1 : 0, monitor_ ? 1 : 0);
    f.printf("speedmode %d\nmotor %d\nouts %d\n", speed_mode_, motor_, outs_trig_ ? 1 : 0);
    f.printf("fitlength %d\ntrigq %d\n", fit_length_ ? 1 : 0, trig_quantize_ ? 1 : 0);
    f.print("cvmap");
    for (int i = 0; i < kCvIns; ++i) f.printf(" %d", cv_map_[i]);
    f.print("\ntracks2");
    for (int k = 0; k < kTracks; ++k)
      f.printf(" %d %d %d %d", (int)lroundf(track_speed_[k] * 1000.0f), track_rev_[k] ? 1 : 0,
               stutter_div_[k], stutter_pos_[k]);
    f.print("\n");
    f.print("fx");
    for (int i = 0; i < tape::FX_COUNT; ++i) f.printf(" %d", fx_[i]);
    f.print("\ntracks");
    for (int k = 0; k < kTracks; ++k) f.printf(" %d %d %d", level_[k], mod_[k], mod_amt_[k]);
    f.print("\n");
    f.close();
  }

  void LoadSettings() {
    if (!SDcard_Ready) return;
    File f = SD.open(kSettingsPath, FILE_READ);
    if (!f) return;
    char line[96];
    while (f.available()) {
      const size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
      line[n] = 0;
      int v = 0;
      if (sscanf(line, "quantize %d", &v) == 1) quantize_ = constrain(v, 0, (int)tape::Q_COUNT - 1);
      else if (sscanf(line, "beats %d", &v) == 1) beats_ = constrain(v, 1, 16);
      else if (sscanf(line, "clock %d", &v) == 1) clock_src_ = constrain(v, 0, (int)SRC_COUNT - 1);
      else if (sscanf(line, "follow %d", &v) == 1) follow_ = v != 0;
      else if (sscanf(line, "monitor %d", &v) == 1) monitor_ = v != 0;
      else if (sscanf(line, "speedmode %d", &v) == 1) speed_mode_ = constrain(v, 0, (int)SPEED_MODE_COUNT - 1);
      else if (sscanf(line, "motor %d", &v) == 1) motor_ = constrain(v, 0, kMotors - 1);
      else if (sscanf(line, "outs %d", &v) == 1) outs_trig_ = v != 0;
      else if (sscanf(line, "fitlength %d", &v) == 1) fit_length_ = v != 0;
      else if (sscanf(line, "trigq %d", &v) == 1) trig_quantize_ = v != 0;
      else if (!strncmp(line, "fx", 2)) {
        const char *p = line + 2;
        for (int i = 0; i < tape::FX_COUNT; ++i) {
          int used = 0;
          if (sscanf(p, " %d%n", &v, &used) != 1) break;
          fx_[i] = constrain(v, 0, 100);
          p += used;
        }
      } else if (!strncmp(line, "cvmap", 5)) {
        const char *p = line + 5;
        for (int i = 0; i < kCvIns; ++i) {
          int used = 0;
          if (sscanf(p, " %d%n", &v, &used) != 1) break;
          cv_map_[i] = constrain(v, 0, (int)CVD_COUNT - 1);
          p += used;
        }
      } else if (!strncmp(line, "tracks2", 7)) {
        const char *p = line + 7;
        for (int k = 0; k < kTracks; ++k) {
          int sp, rv, dv, ps, used = 0;
          if (sscanf(p, " %d %d %d %d%n", &sp, &rv, &dv, &ps, &used) != 4) break;
          track_speed_[k] = constrain(sp, 0, 2000) / 1000.0f;
          track_rev_[k] = rv != 0;
          stutter_div_[k] = constrain(dv, 1, (int)tape::kStutterMaxShift);
          stutter_pos_[k] = constrain(ps, -1, (1 << stutter_div_[k]) - 1);
          p += used;
        }
      } else if (!strncmp(line, "tracks", 6)) {
        const char *p = line + 6;
        for (int k = 0; k < kTracks; ++k) {
          int lv, md, am, used = 0;
          if (sscanf(p, " %d %d %d%n", &lv, &md, &am, &used) != 3) break;
          level_[k] = constrain(lv, 0, 100);
          mod_[k] = constrain(md, 0, (int)tape::MOD_COUNT - 1);
          mod_amt_[k] = constrain(am, 0, 100);
          p += used;
        }
      }
    }
    f.close();
  }

  // Tapes page rows: "save new", then saved tapes newest first
  int TapeRows() const { return 1 + files_.count(); }
  int TapeAt(int row) const { return files_.number(files_.count() - row); }

  void DrawTapesPage() const {
    if (!files_.card()) {
      graphics.setPrintPos(2, 25);
      graphics.print("No SD card");
      return;
    }
    if (files_.busy()) {
      graphics.setPrintPos(2, 20);
      graphics.print(files_.state() == tape::TapeFiles::SAVING ? "Saving..." : "Loading...");
      graphics.drawFrame(2, 32, 124, 8);
      graphics.drawRect(4, 34, files_.progress() * 120 / 100, 4);
      return;
    }
    const int rows = TapeRows();
    const int first = constrain(tape_cursor_ - 2, 0, rows > 4 ? rows - 4 : 0);
    for (int r = 0; r < 4 && first + r < rows; ++r) {
      const int row = first + r;
      const int y = 13 + r * 10;
      graphics.setPrintPos(2, y);
      if (row == 0) {
        graphics.print("+ Save new tape");
      } else {
        char name[8];
        snprintf(name, sizeof(name), "T%03d", TapeAt(row));
        graphics.print(name);
      }
      if (row == tape_cursor_) graphics.invertRect(0, y - 1, 128, 9);
    }
    graphics.setPrintPos(2, 55);
    if (millis() < confirm_until_) graphics.print("Z again: replace loops");
    else if (files_.message()[0]) graphics.print(files_.message());
    else graphics.print(tape_cursor_ ? "Z: load" : "Z: save");
  }

  void TapesAction() {
    if (!files_.card() || files_.busy()) return;
    if (tape_cursor_ == 0) {
      tape::SessionTrack meta[kTracks];
      for (int k = 0; k < kTracks; ++k) {
        meta[k].level = level_[k];
        meta[k].mod = mod_[k];
        meta[k].amount = mod_amt_[k];
        meta[k].muted = muted_[k];
        meta[k].speed = (int)lroundf((track_rev_[k] ? -track_speed_[k] : track_speed_[k]) * 1000.0f);
        meta[k].stutter_div = stutter_div_[k];
        meta[k].stutter_pos = stutter_pos_[k];
      }
      files_.StartSave(meta);
      return;
    }
    const int n = TapeAt(tape_cursor_);
    if (millis() < confirm_until_ && confirm_tape_ == n) {
      confirm_until_ = 0;
      files_.StartLoad(n);
    } else {
      confirm_tape_ = n;
      confirm_until_ = millis() + 3000;
    }
  }

  // A load finished: take on its levels and modifiers
  void ApplyLoadedSession() {
    for (int k = 0; k < kTracks; ++k) {
      const tape::SessionTrack &s = files_.session(k);
      level_[k] = s.length ? s.level : 100;
      mod_[k] = s.length ? s.mod : 0;
      mod_amt_[k] = s.length ? s.amount : 50;
      muted_[k] = s.length && s.muted;
      track_speed_[k] = s.length ? fabsf(s.speed / 1000.0f) : 1.0f;
      track_rev_[k] = s.length && s.speed < 0;
      stutter_div_[k] = s.length ? s.stutter_div : 4;
      stutter_pos_[k] = s.length ? s.stutter_pos : -1;
      PushTrackSpeed(k);
      Post(tape::CMD_STUTTER_DIV, k, stutter_div_[k]);
      Post(tape::CMD_STUTTER_POS, k, stutter_pos_[k]);
      Post(tape::CMD_LEVEL, k, level_[k] * tape::kUnity / 100);
      Post(tape::CMD_MOD, k, mod_[k]);
      Post(tape::CMD_MOD_AMOUNT, k, mod_amt_[k] * 10);
      Post(tape::CMD_MUTE, k, muted_[k]);
    }
    files_.Ack();
  }

  // ---- list pages (track, tape): label on the left, value on the right
  static void DrawRow(int row, const char *label, const char *value, bool selected, int bar = -1) {
    const int y = 13 + row * 10;
    graphics.setPrintPos(2, y);
    graphics.print(label);
    if (bar >= 0) {  // percentage as a bar
      graphics.drawFrame(70, y, 52, 7);
      if (bar > 0) graphics.drawRect(71, y + 1, bar * 50 / 100, 5);
    } else {
      graphics.setPrintPos(70, y);
      graphics.print(value);
    }
    if (selected) graphics.invertRect(0, y - 1, 128, 9);
  }

  int TrackItems() const { return mod_[selected_] == tape::MOD_STUTTER ? 6 : mod_[selected_] ? 5 : 4; }

  void DrawTrackPage() const {
    static const char *const mods[tape::MOD_COUNT] = {"off", "scramble", "stutter"};
    const int t = selected_;
    graphics.setPrintPos(64, 1);
    graphics.print((char)("ABXY"[t]));
    const tape::Track *tr = Trk(t);
    if (tr && tr->visible() && tr->length) {
      graphics.print(" ");
      PrintSeconds(tr->length);
    } else {
      graphics.print(" empty");
    }
    char buf[12];
    for (int row = 0; row < 5; ++row) {
      const int i = track_scroll_ + row;
      if (i >= TrackItems()) break;
      const bool sel = i == track_cursor_;
      switch (i) {
        case TI_LEVEL: DrawRow(row, "Level", nullptr, sel, level_[t]); break;
        case TI_SPEED:
          FormatSpeed(buf, sizeof(buf), track_speed_[t]);
          DrawRow(row, "Speed", buf, sel);
          break;
        case TI_REVERSE: DrawRow(row, "Reverse", track_rev_[t] ? "on" : "off", sel); break;
        case TI_MOD: DrawRow(row, "Modifier", mods[mod_[t]], sel); break;
        case TI_P1:
          if (mod_[t] == tape::MOD_STUTTER) {
            snprintf(buf, sizeof(buf), "1/%d", 1 << stutter_div_[t]);
            DrawRow(row, "Window", buf, sel);
          } else {
            DrawRow(row, "Chance", nullptr, sel, mod_amt_[t]);
          }
          break;
        case TI_P2:
          if (stutter_pos_[t] < 0) snprintf(buf, sizeof(buf), "auto");
          else snprintf(buf, sizeof(buf), "%d of %d", stutter_pos_[t] + 1, 1 << stutter_div_[t]);
          DrawRow(row, "Position", buf, sel);
          break;
      }
    }
    if (track_scroll_ + 5 < TrackItems()) {  // more below
      graphics.drawLine(122, 60, 125, 63);
      graphics.drawLine(125, 63, 128, 60);
    }
  }

  void EditTrack(int delta) {
    MarkDirty();
    const int t = selected_;
    switch (track_cursor_) {
      case TI_LEVEL:
        level_[t] = constrain(level_[t] + delta * 5, 0, 100);
        Post(tape::CMD_LEVEL, t, level_[t] * tape::kUnity / 100);
        break;
      case TI_SPEED:
        track_speed_[t] = StepSpeed(track_speed_[t], delta);
        PushTrackSpeed(t);
        break;
      case TI_REVERSE:
        track_rev_[t] = delta > 0;
        PushTrackSpeed(t);
        break;
      case TI_MOD:
        mod_[t] = constrain(mod_[t] + delta, 0, (int)tape::MOD_COUNT - 1);
        Post(tape::CMD_MOD, t, mod_[t]);
        break;
      case TI_P1:
        if (mod_[t] == tape::MOD_STUTTER) {
          stutter_div_[t] = constrain(stutter_div_[t] + delta, 1, (int)tape::kStutterMaxShift);
          if (stutter_pos_[t] >= (1 << stutter_div_[t])) stutter_pos_[t] = (1 << stutter_div_[t]) - 1;
          Post(tape::CMD_STUTTER_DIV, t, stutter_div_[t]);
          Post(tape::CMD_STUTTER_POS, t, stutter_pos_[t]);
        } else {
          mod_amt_[t] = constrain(mod_amt_[t] + delta * 5, 0, 100);
          Post(tape::CMD_MOD_AMOUNT, t, mod_amt_[t] * 10);
        }
        break;
      case TI_P2:  // stutter position: auto, 1 .. N
        stutter_pos_[t] = constrain(stutter_pos_[t] + delta, -1, (1 << stutter_div_[t]) - 1);
        Post(tape::CMD_STUTTER_POS, t, stutter_pos_[t]);
        break;
    }
  }

  // ---- CV page
  static void CvDestName(int d, char *buf, size_t n) {
    static const char *const fx[tape::FX_COUNT] = {
      "Wow", "Flutter", "Drive", "Tone", "Hiss", "Dropouts", "Feedback", "Gen loss", "Bits", "Rate"
    };
    if (d == CVD_OFF) snprintf(buf, n, "-");
    else if (d == CVD_SPEED) snprintf(buf, n, "Speed");
    else if (d < CVD_LEVEL) snprintf(buf, n, "%s", fx[d - CVD_FX]);
    else if (d < CVD_TSPEED) snprintf(buf, n, "Level %c", "ABXY"[d - CVD_LEVEL]);
    else if (d < CVD_STUTTER) snprintf(buf, n, "Speed %c", "ABXY"[d - CVD_TSPEED]);
    else if (d < CVD_CHANCE) snprintf(buf, n, "Stutter %c", "ABXY"[d - CVD_STUTTER]);
    else snprintf(buf, n, "Chance %c", "ABXY"[d - CVD_CHANCE]);
  }

  void DrawCvPage() const {
    char buf[16];
    for (int row = 0; row < 5; ++row) {
      const int i = cv_scroll_ + row;
      if (i >= kCvIns) break;
      const int y = 13 + row * 10;
      graphics.setPrintPos(2, y);
      graphics.print("CV");
      graphics.print(i + 1);
      CvDestName(cv_map_[i], buf, sizeof(buf));
      graphics.setPrintPos(26, y);
      graphics.print(buf);
      // live input, -5..+5 V around a centre tick
      const int v = constrain((int)lroundf(cv_volts_[i] * 2.0f), -10, 10);
      graphics.drawVLine(116, y, 7);
      if (v > 0) graphics.drawRect(117, y + 2, v, 3);
      if (v < 0) graphics.drawRect(116 + v, y + 2, -v, 3);
      if (i == cv_cursor_) graphics.invertRect(0, y - 1, 104, 9);
    }
    if (cv_scroll_ + 5 < kCvIns) {
      graphics.drawLine(122, 60, 125, 63);
      graphics.drawLine(125, 63, 128, 60);
    }
  }

  void DrawFxPage() const {
    static const char *const labels[tape::FX_COUNT] = {
      "Wow", "Flutter", "Drive", "Tone", "Hiss", "Dropouts", "Feedback", "Gen loss",
      "Bits", "Rate"
    };
    constexpr int kRows = 5;
    for (int row = 0; row < kRows; ++row) {
      const int i = fx_scroll_ + row;
      if (i >= tape::FX_COUNT) break;
      DrawRow(row, labels[i], nullptr, i == fx_cursor_, fx_[i]);
    }
    if (fx_scroll_ + kRows < tape::FX_COUNT) {  // more below
      graphics.drawLine(122, 60, 125, 63);
      graphics.drawLine(125, 63, 128, 60);
    }
  }

  // ---- varispeed
  static constexpr int kMotorRate[kMotors] = {0, 8000, 2000, 600};  // speed/s x1000
  static constexpr float kRatios[] = {0.25f, 0.5f, 2.0f / 3.0f, 0.75f, 1.0f,
                                      4.0f / 3.0f, 1.5f, 2.0f};
  static constexpr int kNumRatios = sizeof(kRatios) / sizeof(kRatios[0]);
  static constexpr float kMaxSpeed = 2.0f;

  void PushSpeed() {
    const float v = reverse_ ? -speed_mag_ : speed_mag_;
    Post(tape::CMD_SPEED, 0, (int32_t)lroundf(v * 1000.0f));
  }
  void PushMotor() { Post(tape::CMD_MOTOR, 0, kMotorRate[motor_]); }

  static int Semitones(float mag) { return (int)lroundf(12.0f * log2f(mag > 0.001f ? mag : 0.001f)); }

  // step a speed by the encoder, in the chosen speed-knob mode
  float StepSpeed(float mag, int delta) const {
    switch (speed_mode_) {
      case SPEED_VARI:
        return constrain(lroundf(mag * 100.0f) + delta, 0, (int)(kMaxSpeed * 100)) / 100.0f;
      case SPEED_SEMI: {
        const int n = constrain(Semitones(mag) + delta, -24, 12);
        return exp2f(n / 12.0f);
      }
      case SPEED_RATIO: default: {
        int best = 0;  // nearest ratio, then step
        for (int i = 1; i < kNumRatios; ++i)
          if (fabsf(kRatios[i] - mag) < fabsf(kRatios[best] - mag)) best = i;
        return kRatios[constrain(best + delta, 0, kNumRatios - 1)];
      }
    }
  }

  void TurnSpeed(int delta) {
    speed_mag_ = StepSpeed(speed_mag_, delta);
    PushSpeed();
  }

  void PushTrackSpeed(int k) {
    const float v = track_rev_[k] ? -track_speed_[k] : track_speed_[k];
    Post(tape::CMD_TRACK_SPEED, k, (int32_t)lroundf(v * 1000.0f));
  }

  // "x0.50" or "+7st", for speeds on screen
  void FormatSpeed(char *buf, size_t n, float mag) const {
    if (speed_mode_ == SPEED_SEMI && mag > 0.0f) {
      snprintf(buf, n, "%+dst", Semitones(mag));
    } else {
      const int c = (int)lroundf(mag * 100.0f);
      snprintf(buf, n, "x%d.%02d", c / 100, c % 100);
    }
  }

  // speed readout between the reels, e.g. "x0.50", "<1.00", "+7st"
  void DrawSpeed() const {
    if (!deck_) return;
    const tape::TapeEngine &e = deck_->engine();
    if (speed_mag_ == 1.0f && !reverse_ && e.speed() == 1.0f) return;
    char buf[8];
    if (speed_mode_ == SPEED_SEMI && speed_mag_ > 0.0f) {
      snprintf(buf, sizeof(buf), "%s%+dst", reverse_ ? "<" : "", Semitones(speed_mag_));
    } else {
      const int c = (int)lroundf(speed_mag_ * 100.0f);
      snprintf(buf, sizeof(buf), "%c%d.%02d", reverse_ ? '<' : 'x', c / 100, c % 100);
    }
    graphics.setPrintPos(64 - (int)strlen(buf) * 3, 14);
    graphics.print(buf);
  }

  // ---- CV, in the core ISR
  //  inputs: each assignable on the CV page (default: 1 speed V/oct,
  //  2-4 wow / tone / drive, 5-8 track levels)
  //  out 1-4: track A-D envelope, 0-5 V   out 5-8: loop ramp 0-5 V or trigger
  static constexpr int32_t kVolt = 1536;  // pitch units per volt
  uint32_t trig_until_[kTracks] = {0, 0, 0, 0};
  uint32_t last_wraps_[kTracks] = {0, 0, 0, 0};

  static float Volts(int32_t pitch, float deadband) {
    const float v = pitch * (1.0f / kVolt);
    return (v > -deadband && v < deadband) ? 0.0f : v;
  }

  void ProcessCv(OC::IOFrame *io) {
    const auto &pv = io->cv.pitch_values;
    tape::Mods m;
    for (int i = 0; i < kCvIns; ++i) {
      const float v = Volts(pv[i], 0.03f);
      cv_volts_[i] = v;
      const int d = cv_map_[i];
      if (d == CVD_OFF || v == 0.0f) continue;
      if (d == CVD_SPEED) m.speed_mul *= exp2f(v);                       // 1 V/oct
      else if (d < CVD_LEVEL) m.fx_add[d - CVD_FX] += (int32_t)(v * 200.0f);  // 5 V = full
      else if (d < CVD_TSPEED) m.level_add[d - CVD_LEVEL] += (int32_t)(v * 0.2f * tape::kUnity);
      else if (d < CVD_STUTTER) m.track_speed_mul[d - CVD_TSPEED] *= exp2f(v);
      else if (d < CVD_CHANCE) m.stutter_pos_add[d - CVD_STUTTER] += v * 0.2f;  // 5 V = whole loop
      else m.chance_add[d - CVD_CHANCE] += (int32_t)(v * 0.2f * tape::kUnity);
    }
    deck_->SetCv(m);

    const tape::TapeEngine &e = deck_->engine();
    const uint32_t tick = io->tick;
    for (int k = 0; k < kTracks; ++k) {
      const tape::Track &tr = e.track(k);
      io->outputs.set_pitch_value(k, (int32_t)(((int64_t)tr.env * 5 * kVolt) >> 15));
      int32_t out = 0;
      if (tr.visible() && tr.has_audio() && tr.length) {
        if (outs_trig_) {
          if (tr.wraps != last_wraps_[k]) trig_until_[k] = tick + OC_CORE_ISR_FREQ / 100;  // 10 ms
          out = (int32_t)(trig_until_[k] - tick) > 0 ? 5 * kVolt : 0;
        } else {
          out = (int32_t)((uint64_t)tr.pos * 5 * kVolt / tr.length);
        }
      }
      last_wraps_[k] = tr.wraps;
      io->outputs.set_pitch_value(4 + k, out);
    }
  }

  // ---- MIDI realtime messages, read in the core ISR
  void OnMidiRealtime(uint8_t type) {
    switch (type) {
      case 0xF8: deck_->ClockEvent(AudioTapeDeck::CLOCK_TICK); break;
      case 0xFA: deck_->ClockEvent(AudioTapeDeck::CLOCK_START); break;
      case 0xFB: deck_->ClockEvent(AudioTapeDeck::CLOCK_CONTINUE); break;
      case 0xFC: deck_->ClockEvent(AudioTapeDeck::CLOCK_STOP); break;
      default: break;
    }
  }
  void ReadMidi() {
    // Read every port so their buffers don't fill; only listen to the
    // chosen clock source. Everything except clock/start/stop is ignored.
    const int src = clock_src_;
    if (MIDI_Uses_Serial8) {
      while (MIDI1.read()) {
        if (src == SRC_ANY || src == SRC_DIN) OnMidiRealtime(MIDI1.getType());
      }
    }
    while (usbMIDI.read()) {
      if (src == SRC_ANY || src == SRC_USB) OnMidiRealtime(usbMIDI.getType());
    }
    for (int h = 0; h < 2; ++h) {
      while (usbHostMIDI[h].read()) {
        if (src == SRC_ANY || src == SRC_HOST) OnMidiRealtime(usbHostMIDI[h].getType());
      }
    }
  }

  static const char *QuantizeName(int q) {
    static const char *const names[] = {"off", "beat", "bar", "2 bars", "4 bars"};
    return names[q];
  }

  void DrawSettings() const {
    static const char *const labels[SET_COUNT] = {
      "Quantize", "Beats/bar", "Clock in", "MIDI start", "Monitor in",
      "Speed knob", "Motor", "Outs 5-8", "Loop length", "Trig timing"
    };
    static const char *const sources[SRC_COUNT] = {"any", "DIN", "USB dev", "USB host"};
    static const char *const speed_modes[SPEED_MODE_COUNT] = {"smooth", "semitone", "ratios"};
    static const char *const motors[kMotors] = {"instant", "fast", "medium", "slow"};
    constexpr int kRows = 5;
    for (int row = 0; row < kRows; ++row) {
      const int i = set_scroll_ + row;
      if (i >= SET_COUNT) break;
      const int y = 13 + row * 10;
      graphics.setPrintPos(2, y);
      graphics.print(labels[i]);
      graphics.setPrintPos(70, y);
      switch (i) {
        case SET_QUANTIZE: graphics.print(QuantizeName(quantize_)); break;
        case SET_BEATS: graphics.print(beats_); break;
        case SET_CLOCK_SRC: graphics.print(sources[clock_src_]); break;
        case SET_FOLLOW: graphics.print(follow_ ? "follow" : "ignore"); break;
        case SET_MONITOR: graphics.print(monitor_ ? "on" : "off"); break;
        case SET_SPEED_MODE: graphics.print(speed_modes[speed_mode_]); break;
        case SET_MOTOR: graphics.print(motors[motor_]); break;
        case SET_OUTS: graphics.print(outs_trig_ ? "loop trig" : "loop ramp"); break;
        case SET_LENGTH: graphics.print(fit_length_ ? "fit 1st" : "own"); break;
        case SET_TRIG: graphics.print(trig_quantize_ ? "quantized" : "immediate"); break;
      }
      if (i == set_cursor_) graphics.invertRect(0, y - 1, 128, 9);
    }
    if (set_scroll_ + kRows < SET_COUNT) {  // more below
      graphics.drawLine(122, 60, 125, 63);
      graphics.drawLine(125, 63, 128, 60);
    }
  }

  void EditSetting(int delta) {
    MarkDirty();
    switch (set_cursor_) {
      case SET_QUANTIZE:
        quantize_ = constrain(quantize_ + delta, 0, (int)tape::Q_COUNT - 1);
        Post(tape::CMD_QUANTIZE, 0, quantize_);
        break;
      case SET_BEATS:
        beats_ = constrain(beats_ + delta, 1, 16);
        Post(tape::CMD_BEATS, 0, beats_);
        break;
      case SET_CLOCK_SRC:
        clock_src_ = constrain(clock_src_ + delta, 0, (int)SRC_COUNT - 1);
        break;
      case SET_FOLLOW:
        follow_ = delta > 0;
        Post(tape::CMD_FOLLOW, 0, follow_);
        break;
      case SET_MONITOR:
        monitor_ = delta > 0;
        Post(tape::CMD_MONITOR, 0, monitor_);
        break;
      case SET_SPEED_MODE:
        speed_mode_ = constrain(speed_mode_ + delta, 0, (int)SPEED_MODE_COUNT - 1);
        break;
      case SET_MOTOR:
        motor_ = constrain(motor_ + delta, 0, kMotors - 1);
        PushMotor();
        break;
      case SET_OUTS:
        outs_trig_ = delta > 0;
        break;
      case SET_LENGTH:
        fit_length_ = delta > 0;
        Post(tape::CMD_FIT_LENGTH, 0, fit_length_);
        break;
      case SET_TRIG:
        trig_quantize_ = delta > 0;
        Post(tape::CMD_TRIG_QUANTIZE, 0, trig_quantize_);
        break;
    }
  }

  const tape::Track *Trk(int k) const {
    return deck_ ? &deck_->engine().track(k) : nullptr;
  }

  bool AnyWriting() const {
    for (int k = 0; k < kTracks; ++k)
      if (Trk(k) && Trk(k)->writing()) return true;
    return false;
  }

  // ---- reels, called from Loop()
  void UpdateReels() {
    const uint32_t now = micros();
    float dt = (now - last_us_) * 1e-6f;
    last_us_ = now;
    if (dt > 0.05f) dt = 0.05f;

    // the reels turn with the engine's motor (it already has the inertia)
    motor_speed_ = deck_ ? deck_->engine().speed() : 0.0f;

    // how far through the tape we are
    if (deck_) {
      const tape::TapeEngine &e = deck_->engine();
      if (e.master_length()) {
        fill_ = e.master_phase();
      } else {
        fill_ = 0.0f;
        for (int k = 0; k < kTracks; ++k) {
          const tape::Track &tr = e.track(k);
          if (tr.state == tape::TRACK_RECORDING)
            fill_ = (float)tr.pos / (float)e.capacity();
        }
      }
    }

    // constant linear tape speed: a small pack spins faster than a big one
    const float lin = motor_speed_ * 40.0f * dt;
    angle_l_ += lin / ReelRadius(1.0f - fill_);
    angle_r_ += lin / ReelRadius(fill_);
  }

  static constexpr int kHubR = 4;
  static constexpr int kFlangeR = 17;

  static float ReelRadius(float fill) {
    // area of wound tape is proportional to fill
    const float r0 = kHubR + 1, r1 = kFlangeR - 1;
    return sqrtf(r0 * r0 + fill * (r1 * r1 - r0 * r0));
  }

  static void DrawReel(int cx, int cy, float fill, float angle) {
    const int rt = (int)(ReelRadius(fill) + 0.5f);
    graphics.drawCircle(cx, cy, kFlangeR);
    // wound tape pack
    for (int r = kHubR + 1; r <= rt; r += 2) graphics.drawCircle(cx, cy, r);
    graphics.drawCircle(cx, cy, rt);
    graphics.drawCircle(cx, cy, kHubR - 2);
    // three spokes: hub teeth plus flange spokes outside the pack
    for (int i = 0; i < 3; ++i) {
      const float a = angle + i * (2.0f * (float)M_PI / 3.0f);
      const float c = cosf(a), s = sinf(a);
      graphics.drawLine(cx + (int)(c * (kHubR - 2)), cy + (int)(s * (kHubR - 2)),
                        cx + (int)(c * kHubR), cy + (int)(s * kHubR));
      if (rt + 2 < kFlangeR - 1) {
        graphics.drawLine(cx + (int)(c * (rt + 2)), cy + (int)(s * (rt + 2)),
                          cx + (int)(c * (kFlangeR - 1)), cy + (int)(s * (kFlangeR - 1)));
      }
    }
  }

  static void PrintSeconds(uint32_t frames) {
    const uint32_t tenths = (frames * 10u + kSampleRate / 2) / kSampleRate;
    graphics.print((int)(tenths / 10));
    graphics.print(".");
    graphics.print((int)(tenths % 10));
    graphics.print("s");
  }

  void DrawHeader() const {
    graphics.setPrintPos(1, 1);
    if (page_ == PAGE_SYSTEM) {
      graphics.print("SYSTEM");
    } else if (page_ == PAGE_TRACK) {
      graphics.print("TRACK");
    } else if (page_ == PAGE_FX) {
      graphics.print("TAPE FX");
    } else if (page_ == PAGE_TAPES) {
      graphics.print("TAPES");
    } else if (page_ == PAGE_CV) {
      graphics.print("CV IN");
    } else if (page_ == PAGE_SETTINGS) {
      graphics.print("SETTINGS");
    } else if (!deck_) {
      graphics.print("TAPE");
    } else {
      const tape::TapeEngine &e = deck_->engine();
      graphics.print(AnyWriting() ? "REC " : e.running() ? "PLAY" : "STOP");
      graphics.setPrintPos(30, 1);
      if (e.clock_locked()) {
        // tempo and bar.beat from MIDI clock
        const int tenths = (int)lroundf(e.bpm() * 10.0f);
        graphics.print(tenths / 10);
        graphics.print(".");
        graphics.print(tenths % 10);
        const tape::Clock &c = e.clock();
        const int32_t tick = (int32_t)floor(c.TickPos(e.now()));
        const int32_t beat = tick >= 0 ? tick / 24 : 0;
        graphics.setPrintPos(66, 1);
        graphics.print((int)(beat / e.beats_per_bar() + 1));
        graphics.print(".");
        graphics.print((int)(beat % e.beats_per_bar() + 1));
      } else {
        if (e.master_length()) PrintSeconds(e.master_length());
        else graphics.print("--");
        graphics.setPrintPos(66, 1);
        graphics.print(quantize_ == tape::Q_OFF ? "free" : "loop");
      }
      // input level meter
      const int32_t peak = e.input_peak();
      const int w = peak >= 32767 ? 22 : (int)(peak * 22 / 32768);
      graphics.drawFrame(104, 1, 24, 7);
      if (w > 0) graphics.drawRect(105, 2, w, 5);
    }
    graphics.drawHLine(0, 10, 128);
  }

  static char StateGlyph(const tape::Track &tr, bool muted, bool blink) {
    if (tr.armed) return (millis() & 0x80) ? '*' : ' ';  // waiting for the boundary
    if (tr.hidden) return '.';  // cleared (undo can bring it back)
    switch (tr.state) {
      case tape::TRACK_EMPTY: return '.';
      case tape::TRACK_RECORDING: return blink ? 'R' : ' ';
      case tape::TRACK_CLOSING: return 'r';
      case tape::TRACK_PLAYING: return muted ? '-' : (tr.speed_eff < 0 ? '<' : '>');
      case tape::TRACK_OVERDUBBING: return blink ? 'O' : ' ';
    }
    return '?';
  }

  void DrawDeck() const {
    constexpr int cy = 31, lx = 28, rx = 100;
    DrawReel(lx, cy, 1.0f - fill_, angle_l_);
    DrawReel(rx, cy, fill_, angle_r_);

    // tape path: under each reel, through the head
    constexpr int head_x = 58, head_y = 44;
    graphics.drawLine(lx, cy + kFlangeR - 1, head_x, head_y + 2);
    graphics.drawLine(head_x + 12, head_y + 2, rx, cy + kFlangeR - 1);
    graphics.drawFrame(head_x, head_y, 12, 5);
    const uint32_t now = millis();
    const bool blink = now & 0x100;
    if (AnyWriting()) graphics.invertRect(head_x + 1, head_y + 1, 10, 3);  // REC lamp
    DrawSpeed();

    if (!deck_) {
      graphics.clearRect(20, 20, 88, 13);
      graphics.drawFrame(20, 20, 88, 13);
      graphics.setPrintPos(64 - (int)strlen(audio_error_) * 3, 23);
      graphics.print(audio_error_);
    }

    // track strip
    for (int t = 0; t < kTracks; ++t) {
      const int x = t * 32;
      graphics.setPrintPos(x + 1, 55);
      graphics.print((char)("ABXY"[t]));
      const tape::Track *tr = Trk(t);
      graphics.print(tr ? StateGlyph(*tr, muted_[t], blink) : '.');
      graphics.drawFrame(x + 14, 56, 16, 6);
      if (tr) {
        uint32_t num = 0, den = 1;
        if (tr->state == tape::TRACK_RECORDING || tr->state == tape::TRACK_CLOSING) {
          num = tr->pos;
          den = tr->state == tape::TRACK_CLOSING ? tr->target : deck_->engine().capacity();
        } else if (tr->length && !tr->hidden) {
          num = tr->pos;
          den = tr->length;
        }
        const int w = (int)((uint64_t)num * 14 / (den ? den : 1));
        if (w > 0) graphics.drawRect(x + 15, 57, w > 14 ? 14 : w, 4);
      }
      if (t == selected_) graphics.drawFrame(x, 53, 31, 11);
      if (now < gate_flash_until_[t]) graphics.invertRect(x + 1, 54, 12, 9);
    }

    if (toast_ && now < toast_until_) {
      graphics.clearRect(30, 20, 68, 13);
      graphics.drawFrame(30, 20, 68, 13);
      graphics.setPrintPos(64 - (int)strlen(toast_) * 3, 23);
      graphics.print(toast_);
    }
  }

  void DrawSystem() const {
    graphics.setPrintPos(1, 14);
    graphics.print("PSRAM ");
    if (external_psram_size) {
      graphics.print((int)external_psram_size);
      graphics.print("MB ");
      PrintSeconds(frames_per_track_);
      graphics.print("/trk");
    } else {
      graphics.print("none!");
    }
    graphics.setPrintPos(1, 23);
    graphics.print("CPU ");
    graphics.print((int)AudioProcessorUsage());
    graphics.print("% max ");
    graphics.print((int)AudioProcessorUsageMax());
    graphics.print("%");

    graphics.setPrintPos(1, 33);
    graphics.print("Boot into:");
    graphics.setPrintPos(7, 43);
    graphics.print(kBootNames[boot_cursor_]);
    graphics.invertRect(1, 42, 126, 9);
    graphics.setPrintPos(1, 55);
    graphics.print("Z: save + restart");
  }

  // Store the boot choice in the shared calibration block (only the
  // bootchoice bits change) and reset; slot 0 then jumps to the chosen slot.
  void SwitchFirmware(int choice) {
    AudioNoInterrupts();
    OC::calibration_data.set_bootchoice(choice);
    OC::calibration_save();
    SCB_AIRCR = 0x05FA0004;
    while (true) { }
  }

  void Post(tape::CommandType type, int track, int32_t arg = 0) {
    if (deck_) deck_->Post(type, track, arg);
  }

  void OnTrackButton(int t, const UI::Event &event) {
    const bool z_held = event.mask & OC::CONTROL_BUTTON_Z;
    if (event.type == UI::EVENT_BUTTON_PRESS) {
      if (z_held) {
        // Z + track: clear that track
        z_combo_ = true;
        Post(tape::CMD_CLEAR, t);
        muted_[t] = false;
        Post(tape::CMD_MUTE, t, 0);
        snprintf(toast_buf_, sizeof(toast_buf_), "CLEAR %c", "ABXY"[t]);
        Toast(toast_buf_);
      } else {
        selected_ = t;
      }
    } else if (event.type == UI::EVENT_BUTTON_LONG_PRESS && !z_held) {
      muted_[t] = !muted_[t];
      Post(tape::CMD_MUTE, t, muted_[t]);
      Toast(muted_[t] ? "MUTE" : "UNMUTE");
    }
  }
};

constexpr const char *AppTape::kBootNames[];
constexpr int AppTape::kMotorRate[];
constexpr float AppTape::kRatios[];

FLASHMEM void AppTape::Init() {
  last_us_ = micros();
  LoadSettings();
  SetupAudio();
  if (deck_) files_.Init(deck_, kSampleRate);
}

FLASHMEM void AppTape::HandleAppEvent(OC::AppEvent event) {
  if (event == OC::APP_EVENT_RESUME) {
    last_us_ = micros();
    boot_cursor_ = OC::calibration_data.bootchoice();
  }
}

void AppTape::Loop() {
  UpdateReels();

  if (deck_) {
    files_.Step();
    if (files_.state() == tape::TapeFiles::LOAD_DONE) ApplyLoadedSession();
    if (settings_dirty_ && !files_.busy() && millis() - settings_changed_ > 3000) SaveSettings();
  }

  // latch trigger edges into short display flashes
  const uint32_t edges = gate_edges_;
  if (edges) {
    gate_edges_ = 0;
    const uint32_t now = millis();
    for (int t = 0; t < kTracks; ++t) {
      if (edges & (1u << t)) gate_flash_until_[t] = now + 60;
    }
  }
}

void AppTape::DrawMenu() const {
  DrawHeader();
  if (page_ == PAGE_DECK) DrawDeck();
  else if (page_ == PAGE_TRACK) DrawTrackPage();
  else if (page_ == PAGE_FX) DrawFxPage();
  else if (page_ == PAGE_TAPES) DrawTapesPage();
  else if (page_ == PAGE_CV) DrawCvPage();
  else if (page_ == PAGE_SETTINGS) DrawSettings();
  else DrawSystem();
}

void AppTape::DrawScreensaver() const {
  // the reels keep turning
  constexpr int cy = 31;
  DrawReel(28, cy, 1.0f - fill_, angle_l_);
  DrawReel(100, cy, fill_, angle_r_);
}

void AppTape::Process(OC::IOFrame *ioframe) {
  if (deck_) {
    ReadMidi();
    ProcessCv(ioframe);
  }

  // TR1-4: each rising edge advances that track's record/play cycle
  uint32_t edges = 0;
  for (int t = 0; t < kTracks; ++t) {
    if (ioframe->digital_inputs.triggered(static_cast<OC::DigitalInput>(t))) edges |= 1u << t;
  }
  if (edges) {
    if (deck_) deck_->Trigger(edges);
    gate_edges_ |= edges;
  }
}

FLASHMEM void AppTape::HandleButtonEvent(const UI::Event &event) {
  switch (event.control) {
    case OC::CONTROL_BUTTON_A: OnTrackButton(0, event); break;
    case OC::CONTROL_BUTTON_B: OnTrackButton(1, event); break;
    case OC::CONTROL_BUTTON_X: OnTrackButton(2, event); break;
    case OC::CONTROL_BUTTON_Y: OnTrackButton(3, event); break;

    case OC::CONTROL_BUTTON_Z:
      if (event.type == UI::EVENT_BUTTON_DOWN) {
        z_combo_ = false;
      } else if (z_combo_) {
        // Z was a modifier for this press: no action of its own
      } else if (page_ == PAGE_SYSTEM) {
        if (event.type == UI::EVENT_BUTTON_PRESS) SwitchFirmware(boot_cursor_);
      } else if (page_ == PAGE_TAPES) {
        if (event.type == UI::EVENT_BUTTON_PRESS) TapesAction();
      } else if (event.type == UI::EVENT_BUTTON_PRESS) {
        // tap: record / close loop / overdub / play on the selected track
        Post(tape::CMD_ACTION, selected_);
      } else if (event.type == UI::EVENT_BUTTON_LONG_RELEASE && deck_) {
        // hold and release: undo the last overdub / loop / clear, again to redo
        const tape::TapeEngine &e = deck_->engine();
        Toast(AnyWriting() && !e.undo_busy() ? "UNDO" :
              e.undo_kind() == tape::UNDO_NONE ? "NO UNDO" :
              e.undo_undone() ? "REDO" : "UNDO");
        Post(tape::CMD_UNDO, 0);
      }
      break;

    case OC::CONTROL_BUTTON_L:
      if (!deck_) break;
      if (event.type == UI::EVENT_BUTTON_DOWN && (event.mask & OC::CONTROL_BUTTON_Z)) {
        // Z + left push: back to normal speed, forwards
        z_combo_ = true;
        l_combo_ = true;
        speed_mag_ = 1.0f;
        reverse_ = false;
        PushSpeed();
        Toast("SPEED 1x");
      } else if (event.type == UI::EVENT_BUTTON_PRESS && !l_combo_) {
        reverse_ = !reverse_;  // the motor glides through zero
        PushSpeed();
        Toast(reverse_ ? "REVERSE" : "FORWARD");
      } else if (event.type == UI::EVENT_BUTTON_LONG_PRESS && !l_combo_) {
        const bool run = !deck_->engine().running();
        Post(tape::CMD_TRANSPORT, 0, run);
        Toast(run ? "START" : "STOP");
      }
      if (event.type == UI::EVENT_BUTTON_PRESS || event.type == UI::EVENT_BUTTON_LONG_RELEASE)
        l_combo_ = false;
      break;

    case OC::CONTROL_BUTTON_R:
      if (event.type == UI::EVENT_BUTTON_PRESS) {
        page_ = static_cast<Page>((page_ + 1) % PAGE_COUNT);
      } else if (event.type == UI::EVENT_BUTTON_LONG_PRESS) {
        // hold: straight back to the deck, or from the deck back to where you were
        if (page_ != PAGE_DECK) {
          last_page_ = page_;
          page_ = PAGE_DECK;
        } else {
          page_ = last_page_;
        }
      }
      break;

    default: break;
  }
}

FLASHMEM void AppTape::HandleEncoderEvent(const UI::Event &event) {
  if (page_ == PAGE_TRACK) {
    if (event.control == OC::CONTROL_ENCODER_L) {
      track_cursor_ = constrain(track_cursor_ + event.value, 0, TrackItems() - 1);
      if (track_cursor_ < track_scroll_) track_scroll_ = track_cursor_;
      if (track_cursor_ >= track_scroll_ + 5) track_scroll_ = track_cursor_ - 4;
    } else {
      EditTrack(event.value);
      if (track_cursor_ >= TrackItems()) track_cursor_ = TrackItems() - 1;
      if (track_scroll_ > 0 && track_scroll_ + 5 > TrackItems()) track_scroll_ = max(0, TrackItems() - 5);
    }
    return;
  }
  if (page_ == PAGE_CV) {
    if (event.control == OC::CONTROL_ENCODER_L) {
      cv_cursor_ = constrain(cv_cursor_ + event.value, 0, kCvIns - 1);
      if (cv_cursor_ < cv_scroll_) cv_scroll_ = cv_cursor_;
      if (cv_cursor_ >= cv_scroll_ + 5) cv_scroll_ = cv_cursor_ - 4;
    } else {
      cv_map_[cv_cursor_] = constrain(cv_map_[cv_cursor_] + event.value, 0, (int)CVD_COUNT - 1);
      MarkDirty();
    }
    return;
  }
  if (page_ == PAGE_FX) {
    if (event.control == OC::CONTROL_ENCODER_L) {
      fx_cursor_ = constrain(fx_cursor_ + event.value, 0, (int)tape::FX_COUNT - 1);
      if (fx_cursor_ < fx_scroll_) fx_scroll_ = fx_cursor_;
      if (fx_cursor_ >= fx_scroll_ + 5) fx_scroll_ = fx_cursor_ - 4;
    } else {
      fx_[fx_cursor_] = constrain(fx_[fx_cursor_] + event.value * 5, 0, 100);
      Post(tape::CMD_FX, fx_cursor_, fx_[fx_cursor_] * 10);
      MarkDirty();
    }
    return;
  }
  if (page_ == PAGE_TAPES) {
    if (!files_.busy()) tape_cursor_ = constrain(tape_cursor_ + event.value, 0, TapeRows() - 1);
    confirm_until_ = 0;
    return;
  }
  if (page_ == PAGE_SETTINGS) {
    if (event.control == OC::CONTROL_ENCODER_L) {
      set_cursor_ = constrain(set_cursor_ + event.value, 0, (int)SET_COUNT - 1);
      if (set_cursor_ < set_scroll_) set_scroll_ = set_cursor_;
      if (set_cursor_ >= set_scroll_ + 5) set_scroll_ = set_cursor_ - 4;
    } else {
      EditSetting(event.value);
    }
    return;
  }
  if (event.control == OC::CONTROL_ENCODER_L && page_ == PAGE_DECK && deck_) {
    TurnSpeed(event.value);
    return;
  }
  if (event.control == OC::CONTROL_ENCODER_R) {
    if (page_ == PAGE_SYSTEM) {
      boot_cursor_ = (boot_cursor_ + kBootChoices + event.value) % kBootChoices;
    } else {
      int &lv = level_[selected_];
      lv += event.value * 5;
      if (lv < 0) lv = 0;
      if (lv > 100) lv = 100;
      Post(tape::CMD_LEVEL, selected_, lv * tape::kUnity / 100);
      MarkDirty();
      snprintf(toast_buf_, sizeof(toast_buf_), "%c LVL %d%%", "ABXY"[selected_], lv);
      Toast(toast_buf_);
    }
  }
}

void AppTape::GetIOConfig(OC::IOConfig &ioconfig) const { }
void AppTape::DrawDebugInfo() const { }
size_t AppTape::SaveAppData(util::StreamBufferWriter &) const { return 0; }
size_t AppTape::RestoreAppData(util::StreamBufferReader &) { return 0; }
