// Breaks: a breakbeat sampler for the O.R.N.8 (Teensy 4.1)
//
// Four sample slots loaded from the SD card, stretched to the tempo (MIDI
// clock, a pulse clock, the loop trigger, or internal) without changing pitch,
// sliced on the beat grid and rearranged by Shuffle, with beat-focused
// effects. The sequencing and audio live in src/breaks (BreakEngine,
// BreakStretch, BreakFiles).
//
// This app is the only performance app in the T41_BREAKS image, which lives in
// multiboot slot 3 (boot menu "Y"). See docs/_apps/Breaks.md.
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
//
// (The time stretcher it uses, src/breaks/BreakStretch.h, is AGPL-3.0.)

#pragma once

#include <math.h>
#include "../AudioIO.h"
#include "../breaks/AudioBreakDeck.h"
#include "../breaks/BreakFiles.h"
#include "../breaks/BreakProjects.h"
#include "../HSMIDI.h"

extern "C" uint8_t external_psram_size;

OC_APP_CLASS(AppBreaks, TWOCCS("BK"), "Breaks", "Break Sampler") {
public:
  OC_APP_INTERFACE_DECLARE(AppBreaks, 0);

  static constexpr int kSlots = breaks::kSlots;
  static constexpr int kSampleRate = (int)AUDIO_SAMPLE_RATE_EXACT;
  static constexpr int kCvIns = 8;
  static constexpr int32_t kVolt = 1536;  // pitch units per volt

  enum Page : uint8_t { PAGE_MAIN, PAGE_FX, PAGE_CV, PAGE_SD, PAGE_PROJECTS, PAGE_SETTINGS, PAGE_SYSTEM, PAGE_COUNT };

  // ---- CV: every modulatable value has its own box (a source and an amount)
  enum CvDest : uint8_t {
    CVD_VOLUME, CVD_SHUFFLE, CVD_REPEAT, CVD_REVERSE, CVD_FILTER, CVD_BITS, CVD_RATE, CVD_COMP,
    CVD_SLOT, CVD_LEVEL_A, CVD_LEVEL_B, CVD_LEVEL_X, CVD_LEVEL_Y, CVD_REPEAT_DIV, CVD_COUNT
  };
  struct CvAssign { int8_t src; int16_t amt; };  // src 0 none, 1-8 CV, 9 LFO; amt -500..+500 %
  CvAssign cv_[CVD_COUNT];
  static constexpr int kSrcLfo = kCvIns + 1;
  volatile float cv_volts_[kCvIns + 1] = {};  // (the last: the LFO, as -5..+5 V)

  // ---- the LFO: a mod source synced to the loop
  static constexpr int kLfoRates = 8;
  static constexpr float kLfoBeats[kLfoRates] = {0.25f, 0.5f, 1, 2, 4, 8, 16, 32};
  int lfo_rate_ = 4;       // index: 1 bar
  int lfo_shape_ = breaks::LFO_SINE;

  // ---- gate inputs TR1-4: each has a job
  enum TrJob : uint8_t { TR_OFF, TR_LOOP, TR_CLOCK, TR_REPEAT, TR_NEXT, TR_RANDOM, TR_JOB_COUNT };
  int tr_job_[4] = {TR_LOOP, TR_CLOCK, TR_REPEAT, TR_NEXT};

  // ---- FX page rows
  enum FxRow : uint8_t {
    FX_VOLUME, FX_SHUFFLE, FX_REPEAT, FX_REPEAT_DIV, FX_REVERSE, FX_FILTER, FX_BITS, FX_RATE, FX_COMP,
    FX_SLOT, FX_LEVEL_A, FX_LEVEL_B, FX_LEVEL_X, FX_LEVEL_Y, FX_LFO_RATE, FX_LFO_SHAPE, FX_ROWS
  };

  // ---- settings page rows
  enum ClockPort : uint8_t { PORT_ANY, PORT_DIN, PORT_USB, PORT_HOST, PORT_COUNT };
  enum Setting : uint8_t {
    SET_SLOTS, SET_CLOCK_PORT, SET_TEMPO, SET_BPM, SET_FOLLOW, SET_BPB, SET_LENGTH, SET_SLICE, SET_SHUFFLE_MODE,
    SET_REROLL, SET_SWITCH, SET_STRETCH, SET_GRAIN, SET_NORMALISE, SET_MONO, SET_TRIM, SET_PPQN,
    SET_TR1, SET_TR2, SET_TR3, SET_TR4, SET_COUNT
  };
  static constexpr int kLengths[] = {0, 1, 2, 4, 8, 16, 32, 64, 128, 256};  // quarter beats
  static constexpr int kNumLengths = 10;
  static constexpr int kGrains[] = {8, 16, 24, 32, 48, 64, 96, 128, 192, 256};
  static constexpr int kNumGrains = 10;
  static constexpr int kPpqns[] = {1, 2, 4, 8, 24};
  static constexpr int kNumPpqns = 5;

  int32_t p_[breaks::P_COUNT];
  int clock_port_ = PORT_ANY;
  bool normalise_ = true;
  bool mono_ = false;      // fold stereo files to mono as they load (half the memory)
  bool trim_bars_ = true;  // a file with a tail loops whole bars (else whole beats)

  // ---- settings file: saved a few seconds after the last change
  static constexpr const char *kSettingsPath = "/BREAKS/SETTINGS.TXT";
  bool settings_dirty_ = false;
  uint32_t settings_changed_ = 0;
  char saved_paths_[kSlots][128] = {};

  // Boot targets, matching the slot-0 boot menu buttons A/B/X/Y
  static constexpr int kBootChoices = 4;
  static constexpr const char *kBootNames[kBootChoices] = {
    "A Phazerville+Audio", "B Phazerville MIDI", "X Tape", "Y Breaks"
  };

  // ---- audio
  AudioBreakDeck *deck_ = nullptr;
  breaks::Slot slots_[kSlots];
  breaks::BreakFiles files_;
  const char *audio_error_ = nullptr;

  // ---- core ISR state
  uint32_t trig_until_[8] = {};
  uint32_t last_loops_ = 0, last_steps_ = 0, last_beats_ = 0, last_bars_ = 0;
  volatile uint32_t gate_edges_ = 0;

  // ---- UI state
  Page page_ = PAGE_MAIN;
  Page last_menu_ = PAGE_FX;
  Page prev_page_ = PAGE_MAIN;
  int target_ = 0;       // the slot the SD page loads into
  int fx_row_ = 0, fx_col_ = 0, fx_scroll_ = 0;
  bool amt_edit_ = false;
  int cv_scroll_ = 0;
  int sd_cursor_ = 0, sd_scroll_ = 0;
  // projects page
  breaks::BreakProjects projects_;
  int prj_cursor_ = 0;
  char project_[breaks::BreakProjects::kNameMax + 1] = "";  // the one loaded or saved last
  bool naming_ = false;          // the name editor is open
  char name_[breaks::BreakProjects::kEditLen + 1];
  int name_pos_ = 0;
  uint32_t confirm_until_ = 0;   // second press within this (load, save over)
  int confirm_row_ = -1;
  bool confirm_save_ = false;
  int restore_on_ = -1;          // layer mode: slots to switch on once the loads are done
  const char *prj_msg_ = nullptr;
  int set_cursor_ = 0, set_scroll_ = 0;
  int boot_cursor_ = 3;
  bool z_combo_ = false;
  bool l_held_ = false;       // left push held: beat repeat
  uint32_t gate_flash_until_[4] = {};

  const char *toast_ = nullptr;
  char toast_buf_[20];
  uint32_t toast_until_ = 0;

  void Toast(const char *msg) {
    toast_ = msg;
    toast_until_ = millis() + 700;
  }

  void Post(breaks::CommandType type, int track, int32_t arg = 0) {
    if (deck_) deck_->Post(type, track, arg);
  }
  void SetParam(int p, int32_t v) {
    p_[p] = v;
    Post(breaks::CMD_PARAM, p, v);
    MarkDirty();
  }

  void MarkDirty() {
    settings_dirty_ = true;
    settings_changed_ = millis();
  }

  // ---- slot memory: the slots share PSRAM, taking what each sample needs
  static void *PsramAlloc(size_t n) {
    void *p = extmem_malloc(n);
    // (extmem_malloc falls back to RAM when PSRAM is full: never use that)
    const uintptr_t a = (uintptr_t)p;
    if (p && (a < 0x70000000u || a >= 0x70000000u + ((uint32_t)external_psram_size << 20))) {
      extmem_free(p);
      return nullptr;
    }
    return p;
  }
  static void PsramFree(void *p) { extmem_free(p); }

  breaks::Memory PsramPool() const {
    breaks::Memory m;
    m.alloc = PsramAlloc;
    m.free = PsramFree;
    const size_t total = (size_t)external_psram_size << 20;
    m.budget = total > (256u << 10) ? total - (256u << 10) : 0;
    return m;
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
    deck_ = new AudioBreakDeck();
    deck_->Init(slots_, kSampleRate);
    for (int p = 0; p < breaks::P_COUNT; ++p) Post(breaks::CMD_PARAM, p, p_[p]);
    AudioStream_F32 &out = OC::AudioIO::DirectOutput();  // after the deck exists
    new AudioConnection_F32(*deck_, 0, out, 0);
    new AudioConnection_F32(*deck_, 1, out, 1);
  }

  void ResetParams() {
    static const int32_t def[breaks::P_COUNT] = {
      800, 0, 0, 0, 0, 0, 0, 0,
      1, 0, 1, 1, 0, 0, 64, 4, 0, breaks::TEMPO_AUTO, 0, 1, 4,
      1000, 1000, 1000, 1000, 0
    };
    for (int p = 0; p < breaks::P_COUNT; ++p) p_[p] = def[p];
    for (int d = 0; d < CVD_COUNT; ++d) cv_[d] = CvAssign{0, 100};
  }

  // ---- settings file
  void SaveSettings() {
    settings_dirty_ = false;
    if (!SDcard_Ready || files_.busy()) return;
    if (!SD.exists(breaks::kRoot)) SD.mkdir(breaks::kRoot);
    WriteSession(kSettingsPath);
  }

  // A session (settings file or project): every setting and the slots' samples
  bool WriteSession(const char *path) {
    SD.remove(path);
    File f = SD.open(path, FILE_WRITE);
    if (!f) return false;
    f.print("version 1\n");
    for (int p = 0; p < breaks::P_COUNT; ++p) f.printf("p %d %ld\n", p, (long)p_[p]);
    f.printf("port %d\nnormalise %d\nmono %d\ntrim %d\n", clock_port_, normalise_ ? 1 : 0, mono_ ? 1 : 0,
             trim_bars_ ? 1 : 0);
    f.printf("tr %d %d %d %d\n", tr_job_[0], tr_job_[1], tr_job_[2], tr_job_[3]);
    f.printf("lfo %d %d\n", lfo_rate_, lfo_shape_);
    f.print("cv");
    for (int d = 0; d < CVD_COUNT; ++d) f.printf(" %d %d", cv_[d].src, cv_[d].amt);
    f.print("\n");
    for (int s = 0; s < kSlots; ++s) {
      const char *sp = files_.file(s).path[0] ? files_.file(s).path : saved_paths_[s];
      if (sp[0]) f.printf("slot %d %s\n", s, sp);
    }
    f.printf("on %d\n", deck_ ? (int)deck_->engine().on_mask() : 1);
    if (project_[0]) f.printf("project %s\n", project_);
    f.close();
    return true;
  }

  void LoadSettings() {
    if (SDcard_Ready) ReadSession(kSettingsPath);
  }

  bool ReadSession(const char *path) {
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    char line[160];
    while (f.available()) {
      size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
      if (n && line[n - 1] == '\r') --n;  // (edited on Windows)
      line[n] = 0;
      int a = 0, b = 0, c = 0, d = 0;
      long v = 0;
      if (sscanf(line, "p %d %ld", &a, &v) == 2) {
        if (a >= 0 && a < breaks::P_COUNT) p_[a] = (int32_t)v;
      } else if (sscanf(line, "port %d", &a) == 1) {
        clock_port_ = constrain(a, 0, (int)PORT_COUNT - 1);
      } else if (sscanf(line, "normalise %d", &a) == 1) {
        normalise_ = a != 0;
      } else if (sscanf(line, "mono %d", &a) == 1) {
        mono_ = a != 0;
      } else if (sscanf(line, "trim %d", &a) == 1) {
        trim_bars_ = a != 0;
      } else if (sscanf(line, "lfo %d %d", &a, &b) == 2) {
        lfo_rate_ = constrain(a, 0, kLfoRates - 1);
        lfo_shape_ = constrain(b, 0, (int)breaks::LFO_SHAPES - 1);
      } else if (sscanf(line, "tr %d %d %d %d", &a, &b, &c, &d) == 4) {
        const int jobs[4] = {a, b, c, d};
        for (int i = 0; i < 4; ++i) tr_job_[i] = constrain(jobs[i], 0, (int)TR_JOB_COUNT - 1);
      } else if (!strncmp(line, "cv ", 3)) {
        const char *q = line + 2;
        for (int k = 0; k < CVD_COUNT; ++k) {
          int src, amt, used = 0;
          if (sscanf(q, " %d %d%n", &src, &amt, &used) != 2) break;
          cv_[k] = CvAssign{(int8_t)constrain(src, 0, kSrcLfo), (int16_t)constrain(amt, -500, 500)};
          q += used;
        }
      } else if (sscanf(line, "slot %d %n", &a, &b) == 1 && a >= 0 && a < kSlots) {
        snprintf(saved_paths_[a], sizeof(saved_paths_[a]), "%s", line + b);
      } else if (sscanf(line, "on %d", &a) == 1) {
        restore_on_ = a & 0xF;
      } else if (!strncmp(line, "project ", 8)) {
        snprintf(project_, sizeof(project_), "%s", line + 8);
      }
    }
    f.close();
    // keep values in range, whatever the file said
    using namespace breaks;
    p_[P_VOLUME] = constrain(p_[P_VOLUME], 0, 1000);
    for (int p = P_SHUFFLE; p <= P_REVERSE; ++p) p_[p] = constrain(p_[p], 0, 1000);
    p_[P_FILTER] = constrain(p_[P_FILTER], -1000, 1000);
    for (int p = P_BITS; p <= P_COMP; ++p) p_[p] = constrain(p_[p], 0, 1000);
    p_[P_REPEAT_DIV] = constrain(p_[P_REPEAT_DIV], 0, 3);
    p_[P_SHUFFLE_MODE] = constrain(p_[P_SHUFFLE_MODE], 0, 1);
    p_[P_REROLL] = constrain(p_[P_REROLL], 0, 1);
    p_[P_SLICE] = constrain(p_[P_SLICE], 0, 2);
    p_[P_SWITCH] = constrain(p_[P_SWITCH], 0, 2);
    p_[P_REPITCH] = constrain(p_[P_REPITCH], 0, 1);
    p_[P_GRAIN] = constrain(p_[P_GRAIN], 8, 256);
    p_[P_BEATS_PER_BAR] = constrain(p_[P_BEATS_PER_BAR], 1, 16);
    p_[P_LENGTH] = constrain(p_[P_LENGTH], 0, 256);
    p_[P_TEMPO_SRC] = constrain(p_[P_TEMPO_SRC], 0, (int)TEMPO_SRC_COUNT - 1);
    p_[P_BPM] = p_[P_BPM] ? constrain(p_[P_BPM], 400, 3000) : 0;
    p_[P_FOLLOW] = constrain(p_[P_FOLLOW], 0, 1);
    p_[P_PPQN] = constrain(p_[P_PPQN], 1, 24);
    for (int p = P_LEVEL_A; p <= P_LEVEL_Y; ++p) p_[p] = constrain(p_[p], 0, 1000);
    p_[P_LAYER] = constrain(p_[P_LAYER], 0, 1);
    return true;
  }

  // ---- projects page
  int PrjRows() const { return 1 + projects_.count(); }

  void OpenProjects() {
    projects_.Scan();
    prj_cursor_ = constrain(prj_cursor_, 0, PrjRows() - 1);
    const int i = project_[0] ? projects_.Find(project_) : -1;
    if (i >= 0 && prj_cursor_ == 0) prj_cursor_ = i + 1;
  }

  void DrawProjectsPage() const {
    if (!files_.card()) {
      graphics.setPrintPos(2, 25);
      graphics.print("No SD card");
      return;
    }
    if (naming_) {
      // the name, the letter being changed underlined
      graphics.setPrintPos(2, 14);
      graphics.print("Name:");
      for (int i = 0; i < breaks::BreakProjects::kEditLen; ++i) {
        const int x = 2 + i * 10, y = 30;
        graphics.setPrintPos(x + 2, y);
        graphics.print(name_[i] == ' ' ? '.' : name_[i]);
        if (i == name_pos_) graphics.invertRect(x, y - 2, 10, 11);
      }
      graphics.setPrintPos(2, 55);
      graphics.print("Z: save  L: cancel");
      return;
    }
    if (files_.state() != breaks::BreakFiles::IDLE) {
      graphics.setPrintPos(2, 20);
      graphics.print("Loading into ");
      graphics.print((char)"ABXY"[files_.loading_slot()]);
      graphics.drawFrame(2, 32, 124, 8);
      graphics.drawRect(4, 34, files_.progress() * 120 / 100, 4);
      return;
    }
    const int rows = PrjRows();
    const int first = constrain(prj_cursor_ - 2, 0, rows > 4 ? rows - 4 : 0);
    for (int r = 0; r < 4 && first + r < rows; ++r) {
      const int row = first + r;
      const int y = 13 + r * 10;
      graphics.setPrintPos(2, y);
      if (row == 0) {
        graphics.print("+ Save new project");
      } else {
        const char *n = projects_.name(row - 1);
        graphics.print(!strcasecmp(n, project_) ? "*" : " ");
        graphics.print(n);
      }
      if (row == prj_cursor_) graphics.invertRect(0, y - 1, 128, 9);
    }
    graphics.setPrintPos(2, 55);
    if (millis() < confirm_until_) graphics.print(confirm_save_ ? "Hold Z again: save" : "Z again: load");
    else if (prj_msg_) graphics.print(prj_msg_);
    else graphics.print(prj_cursor_ ? "Z load  hold: save over" : "Z: name and save");
  }

  void ProjectAction(bool hold) {
    if (!files_.card() || files_.busy()) return;
    prj_msg_ = nullptr;
    if (prj_cursor_ == 0) {
      if (hold) return;
      projects_.FreshName(name_, sizeof(name_));
      for (size_t i = strlen(name_); i < sizeof(name_) - 1; ++i) name_[i] = ' ';
      name_[sizeof(name_) - 1] = 0;
      name_pos_ = 0;
      naming_ = true;
      return;
    }
    const int row = prj_cursor_;
    if (millis() < confirm_until_ && confirm_row_ == row && confirm_save_ == hold) {
      confirm_until_ = 0;
      if (hold) SaveProject(projects_.name(row - 1));
      else LoadProject(projects_.name(row - 1));
    } else {
      confirm_row_ = row;
      confirm_save_ = hold;
      confirm_until_ = millis() + 3000;
    }
  }

  void SaveProject(const char *name_in) {
    char name[breaks::BreakProjects::kNameMax + 1];
    snprintf(name, sizeof(name), "%s", name_in);
    breaks::BreakProjects::Tidy(name);
    char path[64];
    breaks::BreakProjects::PathOf(name, path, sizeof(path));
    if (!breaks::BreakProjects::MakeDir()) {
      prj_msg_ = "Can't make folder";
      return;
    }
    char was[sizeof(project_)];
    snprintf(was, sizeof(was), "%s", project_);
    snprintf(project_, sizeof(project_), "%s", name);  // (written into the file)
    if (!WriteSession(path)) {
      snprintf(project_, sizeof(project_), "%s", was);
      prj_msg_ = "Write failed";
      return;
    }
    MarkDirty();  // the settings file remembers the project too
    projects_.Scan();
    const int i = projects_.Find(name);
    prj_cursor_ = i >= 0 ? i + 1 : 0;
    snprintf(toast_buf_, sizeof(toast_buf_), "SAVED");
    Toast(toast_buf_);
  }

  void LoadProject(const char *name) {
    char path[64];
    breaks::BreakProjects::PathOf(name, path, sizeof(path));
    char old[kSlots][sizeof(saved_paths_[0])];
    for (int s = 0; s < kSlots; ++s)
      snprintf(old[s], sizeof(old[s]), "%s", files_.file(s).path[0] ? files_.file(s).path : saved_paths_[s]);
    ResetParams();
    for (int s = 0; s < kSlots; ++s) saved_paths_[s][0] = 0;
    restore_on_ = -1;
    if (!ReadSession(path)) {
      prj_msg_ = "Can't read it";
      return;
    }
    snprintf(project_, sizeof(project_), "%s", name);
    // settings now; samples that changed reload (the same ones keep playing)
    for (int p = 0; p < breaks::P_COUNT; ++p) Post(breaks::CMD_PARAM, p, p_[p]);
    files_.normalise_ = normalise_;
    files_.mono_ = mono_;
    PushTrim();
    for (int s = 0; s < kSlots; ++s) {
      if (!saved_paths_[s][0]) {
        if (old[s][0]) files_.Clear(s);
      } else if (strcmp(saved_paths_[s], old[s])) {
        files_.Load(saved_paths_[s], s);
      }
    }
    if (restore_on_ < 0) restore_on_ = 0xF;
    MarkDirty();
    Toast("LOADED");
  }

  void NameKey(bool left, int delta) {
    if (left) {
      name_pos_ = constrain(name_pos_ + delta, 0, breaks::BreakProjects::kEditLen - 1);
    } else {
      const int n = breaks::BreakProjects::CharCount();
      int c = breaks::BreakProjects::CharIndex(name_[name_pos_]) + delta;
      c = ((c % n) + n) % n;
      name_[name_pos_] = breaks::BreakProjects::kChars[c];
    }
  }

  void FinishName(bool save) {
    naming_ = false;
    if (!save) return;
    char n[sizeof(name_)];
    snprintf(n, sizeof(n), "%s", name_);
    breaks::BreakProjects::Tidy(n);
    if (projects_.Find(n) >= 0) {
      // taken: confirm before saving over it
      prj_cursor_ = projects_.Find(n) + 1;
      confirm_row_ = prj_cursor_;
      confirm_save_ = true;
      confirm_until_ = millis() + 3000;
      prj_msg_ = nullptr;
      return;
    }
    SaveProject(n);
  }

  // ---- drawing helpers (as in Tape: label | value | CV box)
  static constexpr int kValueX = 52, kBoxX = 112;

  static void MoreBelow() {
    graphics.drawLine(122, 60, 125, 63);
    graphics.drawLine(125, 63, 128, 60);
  }

  void DrawModRow(int row, const char *label, const char *text, int bar, int dest, int sel_col) const {
    const int y = 13 + row * 10;
    graphics.setPrintPos(2, y);
    graphics.print(label);
    if (bar >= 0) {
      graphics.drawFrame(kValueX, y, 52, 7);
      if (bar > 0) graphics.drawRect(kValueX + 1, y + 1, bar * 50 / 100, 5);
    } else {
      graphics.setPrintPos(kValueX, y);
      graphics.print(text);
    }
    if (dest >= 0) {
      const CvAssign &a = cv_[dest];
      if (a.src) {
        graphics.drawBitmap8(kBoxX, y, 8, a.src == kSrcLfo ? kLfoIcon : PARAM_MAP_ICONS + 8 * a.src);
        const float v = cv_volts_[a.src - 1] * a.amt * 0.01f;
        const int h = constrain((int)lroundf(v * 4.0f), -9, 9);
        if (h) graphics.drawLine(kBoxX + 7, y + 4, kBoxX + 7, y + 4 - h);
      } else if (sel_col == 1) {
        graphics.drawFrame(kBoxX, y, 7, 7);
      }
    }
    if (sel_col == 0) graphics.invertRect(0, y - 1, dest >= 0 ? kBoxX - 2 : 128, 9);
    if (sel_col == 1) graphics.invertRect(kBoxX - 1, y - 1, 10, 9);
  }

  static int Pct(int32_t v) { return (int)((v + 5) / 10); }

  // "L", in PARAM_MAP_ICONS' style, for a box the LFO drives
  static constexpr uint8_t kLfoIcon[8] = {0x00, 0x00, 0x00, 0x3e, 0x20, 0x20, 0x00, 0x00};

  // ---- FX page
  static int FxParam(int row) {
    static const int8_t map[FX_ROWS] = {
      breaks::P_VOLUME, breaks::P_SHUFFLE, breaks::P_REPEAT, breaks::P_REPEAT_DIV, breaks::P_REVERSE,
      breaks::P_FILTER, breaks::P_BITS, breaks::P_RATE, breaks::P_COMP, -1,
      breaks::P_LEVEL_A, breaks::P_LEVEL_B, breaks::P_LEVEL_X, breaks::P_LEVEL_Y, -1, -1
    };
    return map[row];
  }
  static int FxDest(int row) {
    static const int8_t map[FX_ROWS] = {
      CVD_VOLUME, CVD_SHUFFLE, CVD_REPEAT, CVD_REPEAT_DIV, CVD_REVERSE, CVD_FILTER, CVD_BITS, CVD_RATE, CVD_COMP,
      CVD_SLOT, CVD_LEVEL_A, CVD_LEVEL_B, CVD_LEVEL_X, CVD_LEVEL_Y, -1, -1
    };
    return map[row];
  }
  static int Stops(int dest) { return dest < 0 ? 1 : 2; }

  void MoveFxCursor(int delta) {
    for (; delta > 0; --delta) {
      if (fx_col_ + 1 < Stops(FxDest(fx_row_))) ++fx_col_;
      else if (fx_row_ + 1 < FX_ROWS) { ++fx_row_; fx_col_ = 0; }
    }
    for (; delta < 0; ++delta) {
      if (fx_col_ > 0) --fx_col_;
      else if (fx_row_ > 0) { --fx_row_; fx_col_ = Stops(FxDest(fx_row_)) - 1; }
    }
    if (fx_row_ < fx_scroll_) fx_scroll_ = fx_row_;
    if (fx_row_ >= fx_scroll_ + 5) fx_scroll_ = fx_row_ - 4;
  }

  void EditCvBox(int dest, int delta) {
    CvAssign &a = cv_[dest];
    if (amt_edit_) {
      for (int n = delta < 0 ? -delta : delta; n > 0; --n) {
        const int mag = a.amt < 0 ? -a.amt : a.amt;
        const bool out = (delta > 0) == (a.amt >= 0);
        const int m = out ? mag : mag - 1;
        const int step = m < 100 ? 5 : m < 200 ? 10 : 25;
        a.amt = (int16_t)constrain(a.amt + (delta > 0 ? step : -step), -500, 500);
      }
    } else {
      a.src = (int8_t)constrain(a.src + delta, 0, kSrcLfo);
    }
    MarkDirty();
  }

  int CursorBox() const {
    if (page_ == PAGE_FX && fx_col_ == 1) return FxDest(fx_row_);
    return -1;
  }

  static const char *LfoRateName(int r) {
    static const char *const n[kLfoRates] = {"1/16", "1/8", "1/4", "1/2", "1 bar", "2 bars", "4 bars", "8 bars"};
    return n[constrain(r, 0, kLfoRates - 1)];
  }
  static const char *LfoShapeName(int s) {
    static const char *const n[breaks::LFO_SHAPES] = {"sine", "triangle", "saw up", "saw down", "square", "random"};
    return n[constrain(s, 0, (int)breaks::LFO_SHAPES - 1)];
  }

  static const char *RepeatName(int d) {
    static const char *const n[] = {"1/8", "1/16", "1/32", "1/64"};
    return n[constrain(d, 0, 3)];
  }

  void DrawFxPage() const {
    static const char *const labels[FX_ROWS] = {
      "Volume", "Shuffle", "Repeat", "Rpt size", "Reverse", "Filter", "Bits", "Rate", "Comp", "Slot",
      "Level A", "Level B", "Level X", "Level Y", "LFO rate", "LFO shape"
    };
    char buf[12];
    for (int r = 0; r < 5; ++r) {
      const int i = fx_scroll_ + r;
      if (i >= FX_ROWS) break;
      const int sel = i == fx_row_ ? fx_col_ : -1;
      const int p = FxParam(i);
      switch (i) {
        case FX_REPEAT_DIV: DrawModRow(r, labels[i], RepeatName(p_[p]), -1, FxDest(i), sel); break;
        case FX_LFO_RATE: DrawModRow(r, labels[i], LfoRateName(lfo_rate_), -1, -1, sel); break;
        case FX_LFO_SHAPE: DrawModRow(r, labels[i], LfoShapeName(lfo_shape_), -1, -1, sel); break;
        case FX_FILTER: {
          const int f = p_[breaks::P_FILTER];
          if (f > -20 && f < 20) snprintf(buf, sizeof(buf), "off");
          else snprintf(buf, sizeof(buf), "%s %d%%", f < 0 ? "LP" : "HP", Pct(f < 0 ? -f : f));
          DrawModRow(r, labels[i], buf, -1, FxDest(i), sel);
          break;
        }
        case FX_SLOT:
          snprintf(buf, sizeof(buf), "%c", deck_ ? "ABXY"[deck_->engine().slot()] : '-');
          DrawModRow(r, labels[i], buf, -1, FxDest(i), sel);
          break;
        default: DrawModRow(r, labels[i], nullptr, Pct(p_[p]), FxDest(i), sel); break;
      }
    }
    if (fx_scroll_ + 5 < FX_ROWS) MoreBelow();
  }

  void EditFx(int delta) {
    if (fx_col_ > 0) {
      EditCvBox(FxDest(fx_row_), delta);
      if (!cv_[FxDest(fx_row_)].src) amt_edit_ = false;
      return;
    }
    const int p = FxParam(fx_row_);
    if (fx_row_ == FX_SLOT) {
      SelectSlot(constrain((deck_ ? deck_->engine().slot() : 0) + delta, 0, kSlots - 1));
    } else if (fx_row_ == FX_REPEAT_DIV) {
      SetParam(p, constrain(p_[p] + delta, 0, 3));
    } else if (fx_row_ == FX_LFO_RATE) {
      lfo_rate_ = constrain(lfo_rate_ + delta, 0, kLfoRates - 1);
      MarkDirty();
    } else if (fx_row_ == FX_LFO_SHAPE) {
      lfo_shape_ = constrain(lfo_shape_ + delta, 0, (int)breaks::LFO_SHAPES - 1);
      MarkDirty();
    } else if (fx_row_ == FX_FILTER) {
      SetParam(p, constrain(p_[p] + delta * 20, -1000, 1000));
    } else {
      SetParam(p, constrain(p_[p] + delta * 20, 0, 1000));
    }
  }

  // ---- CV page: read-only overview of the inputs and what they drive
  static const char *CvDestName(int d) {
    static const char *const n[CVD_COUNT] = {
      "Volume", "Shuffle", "Repeat", "Reverse", "Filter", "Bits", "Rate", "Comp", "Slot",
      "Level A", "Level B", "Level X", "Level Y", "Rpt size"
    };
    return n[d];
  }

  void DrawCvPage() const {
    for (int r = 0; r < 5; ++r) {
      const int i = cv_scroll_ + r;
      if (i > kCvIns) break;
      const int y = 13 + r * 10;
      graphics.setPrintPos(2, y);
      if (i == kCvIns) {
        graphics.print("LFO");
      } else {
        graphics.print("CV");
        graphics.print(i + 1);
      }
      const int v = constrain((int)lroundf(cv_volts_[i] * 2.0f), -10, 10);
      graphics.drawVLine(31, y, 7);
      if (v > 0) graphics.drawRect(32, y + 2, v, 3);
      if (v < 0) graphics.drawRect(31 + v, y + 2, -v, 3);
      int first = -1, count = 0;
      for (int d = 0; d < CVD_COUNT; ++d)
        if (cv_[d].src == i + 1) { if (first < 0) first = d; ++count; }
      graphics.setPrintPos(46, y);
      if (first < 0) {
        graphics.print("-");
      } else {
        graphics.print(CvDestName(first));
        if (count > 1) { graphics.print(" +"); graphics.print(count - 1); }
      }
    }
    if (cv_scroll_ + 5 < kCvIns + 1) MoreBelow();
  }

  // ---- SD page
  void DrawSdPage() const {
    if (!files_.card()) {
      graphics.setPrintPos(2, 25);
      graphics.print("No SD card");
      return;
    }
    if (files_.state() != breaks::BreakFiles::IDLE) {
      graphics.setPrintPos(2, 20);
      graphics.print("Loading into ");
      graphics.print((char)"ABXY"[files_.loading_slot()]);
      graphics.drawFrame(2, 32, 124, 8);
      graphics.drawRect(4, 34, files_.progress() * 120 / 100, 4);
      return;
    }
    // the folder, then four rows of it
    graphics.setPrintPos(2, 13);
    const char *d = files_.dir();
    const size_t l = strlen(d);
    graphics.print(l > 20 ? d + l - 20 : d);
    graphics.drawHLine(0, 21, 128);
    const int rows = files_.count();
    if (!rows) {
      graphics.setPrintPos(2, 25);
      graphics.print("(no WAVs here)");
    }
    for (int r = 0; r < 3 && sd_scroll_ + r < rows; ++r) {
      const int i = sd_scroll_ + r;
      const int y = 24 + r * 10;
      graphics.setPrintPos(2, y);
      if (files_.is_dir(i)) graphics.print("/");
      char name[21];
      snprintf(name, sizeof(name), "%s", files_.entry(i));
      graphics.print(name);
      if (i == sd_cursor_) graphics.invertRect(0, y - 1, 128, 9);
    }
    graphics.setPrintPos(2, 55);
    if (files_.message()[0] && millis() - message_at_ < 3000) graphics.print(files_.message());
    else if (rows && !files_.is_dir(sd_cursor_)) { graphics.print("Z: load into "); graphics.print((char)"ABXY"[target_]); }
    else if (rows) graphics.print("Z: open");
  }
  uint32_t message_at_ = 0;

  void SdScroll(int delta) {
    const int rows = files_.count();
    if (!rows) return;
    sd_cursor_ = constrain(sd_cursor_ + delta, 0, rows - 1);
    if (sd_cursor_ < sd_scroll_) sd_scroll_ = sd_cursor_;
    if (sd_cursor_ >= sd_scroll_ + 3) sd_scroll_ = sd_cursor_ - 2;
  }

  void SdAction() {
    if (files_.state() != breaks::BreakFiles::IDLE) return;
    if (files_.Enter(sd_cursor_)) {
      sd_cursor_ = sd_scroll_ = 0;
    } else if (files_.LoadEntry(sd_cursor_, target_)) {
      MarkDirty();  // the slot's file goes in the settings
    }
    message_at_ = millis();
  }

  // ---- settings page
  static const char *TempoName(int t) {
    static const char *const n[] = {"auto", "MIDI", "clock", "trigger", "internal"};
    return n[constrain(t, 0, 4)];
  }
  static const char *TrName(int j) {
    static const char *const n[TR_JOB_COUNT] = {"off", "loop trig", "clock", "repeat", "next slot", "rand slot"};
    return n[j];
  }
  static int IndexOf(const int *list, int n, int v) {
    for (int i = 0; i < n; ++i) if (list[i] == v) return i;
    return 0;
  }
  static void PrintLength(int q) {
    if (!q) { graphics.print("whole"); return; }
    if (q == 1) { graphics.print("1/4 beat"); return; }
    if (q == 2) { graphics.print("1/2 beat"); return; }
    graphics.print(q / 4);
    graphics.print(q == 4 ? " beat" : " beats");
  }

  void DrawSettings() const {
    using namespace breaks;
    static const char *const labels[SET_COUNT] = {
      "Slots", "Clock in", "Tempo", "BPM", "MIDI start", "Beats/bar", "Length", "Slice", "Shuffle",
      "Reroll", "Switch", "Stretch", "Grain", "Normalise", "Load as", "Trim to", "Clock PPQN",
      "TR1", "TR2", "TR3", "TR4"
    };
    static const char *const ports[PORT_COUNT] = {"any", "DIN", "USB dev", "USB host"};
    static const char *const slices[] = {"1/4", "1/8", "1/16"};
    static const char *const switches[] = {"next bar", "next beat", "instant"};
    for (int row = 0; row < 5; ++row) {
      const int i = set_scroll_ + row;
      if (i >= SET_COUNT) break;
      const int y = 13 + row * 10;
      graphics.setPrintPos(2, y);
      graphics.print(labels[i]);
      graphics.setPrintPos(66, y);
      switch (i) {
        case SET_SLOTS: graphics.print(p_[P_LAYER] ? "layer" : "switch"); break;
        case SET_CLOCK_PORT: graphics.print(ports[clock_port_]); break;
        case SET_TEMPO: graphics.print(TempoName(p_[P_TEMPO_SRC])); break;
        case SET_BPM:
          if (!p_[P_BPM]) graphics.print("sample");
          else { graphics.print((int)(p_[P_BPM] / 10)); graphics.print("."); graphics.print((int)(p_[P_BPM] % 10)); }
          break;
        case SET_FOLLOW: graphics.print(p_[P_FOLLOW] ? "follow" : "ignore"); break;
        case SET_BPB: graphics.print((int)p_[P_BEATS_PER_BAR]); break;
        case SET_LENGTH: PrintLength(p_[P_LENGTH]); break;
        case SET_SLICE: graphics.print(slices[p_[P_SLICE]]); break;
        case SET_SHUFFLE_MODE: graphics.print(p_[P_SHUFFLE_MODE] ? "window" : "slices"); break;
        case SET_REROLL: graphics.print(p_[P_REROLL] ? "each loop" : "fixed"); break;
        case SET_SWITCH: graphics.print(switches[p_[P_SWITCH]]); break;
        case SET_STRETCH: graphics.print(p_[P_REPITCH] ? "repitch" : "stretch"); break;
        case SET_GRAIN: graphics.print((int)p_[P_GRAIN]); break;
        case SET_NORMALISE: graphics.print(normalise_ ? "on" : "off"); break;
        case SET_MONO: graphics.print(mono_ ? "mono" : "stereo"); break;
        case SET_TRIM: graphics.print(trim_bars_ ? "bars" : "beats"); break;
        case SET_PPQN: graphics.print((int)p_[P_PPQN]); break;
        default: graphics.print(TrName(tr_job_[i - SET_TR1])); break;
      }
      if (i == set_cursor_) graphics.invertRect(0, y - 1, 128, 9);
    }
    if (set_scroll_ + 5 < SET_COUNT) MoreBelow();
  }

  void EditSetting(int delta) {
    using namespace breaks;
    switch (set_cursor_) {
      case SET_SLOTS: SetParam(P_LAYER, delta > 0); break;
      case SET_CLOCK_PORT: clock_port_ = constrain(clock_port_ + delta, 0, (int)PORT_COUNT - 1); MarkDirty(); break;
      case SET_TEMPO: SetParam(P_TEMPO_SRC, constrain(p_[P_TEMPO_SRC] + delta, 0, (int)TEMPO_SRC_COUNT - 1)); break;
      case SET_BPM: {
        // 0 = the sample's own; else 40.0 .. 300.0 in whole BPM
        int b = p_[P_BPM];
        if (!b) b = delta > 0 ? (deck_ ? (int)lroundf(deck_->engine().bpm()) * 10 : 1200) : 0;
        else b += delta * 10;
        if (b && b < 400) b = 0;
        SetParam(P_BPM, constrain(b, 0, 3000));
        break;
      }
      case SET_FOLLOW: SetParam(P_FOLLOW, delta > 0); break;
      case SET_BPB:
        SetParam(P_BEATS_PER_BAR, constrain(p_[P_BEATS_PER_BAR] + delta, 1, 16));
        PushTrim();
        break;
      case SET_LENGTH:
        SetParam(P_LENGTH, kLengths[constrain(IndexOf(kLengths, kNumLengths, p_[P_LENGTH]) + delta, 0, kNumLengths - 1)]);
        break;
      case SET_SLICE: SetParam(P_SLICE, constrain(p_[P_SLICE] + delta, 0, 2)); break;
      case SET_SHUFFLE_MODE: SetParam(P_SHUFFLE_MODE, delta > 0); break;
      case SET_REROLL: SetParam(P_REROLL, delta < 0); break;  // left: each loop, right: fixed
      case SET_SWITCH: SetParam(P_SWITCH, constrain(p_[P_SWITCH] + delta, 0, 2)); break;
      case SET_STRETCH: SetParam(P_REPITCH, delta > 0); break;
      case SET_GRAIN:
        SetParam(P_GRAIN, kGrains[constrain(IndexOf(kGrains, kNumGrains, p_[P_GRAIN]) + delta, 0, kNumGrains - 1)]);
        break;
      case SET_NORMALISE:
        normalise_ = delta > 0;
        files_.normalise_ = normalise_;  // (from the next load)
        MarkDirty();
        break;
      case SET_MONO:
        mono_ = delta > 0;
        files_.mono_ = mono_;  // (from the next load)
        MarkDirty();
        break;
      case SET_TRIM:
        trim_bars_ = delta < 0;  // left: bars, right: beats
        PushTrim();  // (from the next load)
        MarkDirty();
        break;
      case SET_PPQN:
        SetParam(P_PPQN, kPpqns[constrain(IndexOf(kPpqns, kNumPpqns, p_[P_PPQN]) + delta, 0, kNumPpqns - 1)]);
        break;
      default: {
        int &j = tr_job_[set_cursor_ - SET_TR1];
        j = constrain(j + delta, 0, (int)TR_JOB_COUNT - 1);
        MarkDirty();
        break;
      }
    }
  }

  // loops are trimmed to whole bars (Beats/bar) or whole beats
  void PushTrim() { files_.trim_unit_ = trim_bars_ ? (int)p_[breaks::P_BEATS_PER_BAR] : 1; }

  // ---- system page
  void DrawSystem() const {
    graphics.setPrintPos(1, 14);
    graphics.print("PSRAM ");
    if (external_psram_size) {
      // what's free, as seconds of 44.1k stereo / mono
      graphics.print((int)external_psram_size);
      graphics.print("MB free ");
      const float st = files_.free_seconds(2), mo = files_.free_seconds(1);
      graphics.print((int)st);
      graphics.print("s/");
      graphics.print((int)mo);
      graphics.print("s");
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

  void SwitchFirmware(int choice) {
    AudioNoInterrupts();
    OC::calibration_data.set_bootchoice(choice);
    OC::calibration_save();
    SCB_AIRCR = 0x05FA0004;
    while (true) { }
  }

  // ---- main page
  static char SourceGlyph(breaks::TempoSrc s) {
    switch (s) {
      case breaks::TEMPO_MIDI: return 'M';
      case breaks::TEMPO_CLOCK: return 'C';
      case breaks::TEMPO_TRIG: return 'T';
      default: return 'I';
    }
  }

  void DrawTabs() const {
    const int box = CursorBox();
    if (amt_edit_ && box >= 0) {
      const CvAssign &a = cv_[box];
      char buf[20];
      if (a.src == kSrcLfo) snprintf(buf, sizeof(buf), "LFO  %+d%%", a.amt);
      else snprintf(buf, sizeof(buf), "CV%d  %+d%%", a.src, a.amt);
      graphics.setPrintPos(64 - (int)strlen(buf) * 3, 1);
      graphics.print(buf);
      graphics.invertRect(0, 0, 128, 10);
      return;
    }
    char sd_tab[6] = "SD>A";
    sd_tab[3] = "ABXY"[target_];
    const char *const tabs[PAGE_COUNT] = {"", "FX", "CV", sd_tab, "PRJ", "SET", "SYS"};
    int x = 1;
    for (int p = PAGE_FX; p < PAGE_COUNT; ++p) {
      const int w = (int)strlen(tabs[p]) * 6;
      graphics.setPrintPos(x, 1);
      graphics.print(tabs[p]);
      if (p == page_) graphics.invertRect(x - 1, 0, w + 1, 10);
      x += w + 5;
    }
    graphics.drawHLine(0, 10, 128);
  }

  void DrawHeader() const {
    if (page_ != PAGE_MAIN) {
      DrawTabs();
      return;
    }
    const uint32_t now = millis();
    const int active = deck_ ? deck_->engine().slot() : 0;
    const int pending = deck_ ? deck_->engine().pending_slot() : -1;
    // slots: playing inverted, about to change blinking; layer mode: focus underlined
    const bool layered = deck_ && deck_->engine().layered();
    for (int s = 0; s < kSlots; ++s) {
      const int x = 1 + s * 8;
      graphics.setPrintPos(x, 1);
      const bool loaded = slots_[s].ready;
      graphics.print(loaded ? (char)"ABXY"[s] : '.');
      const bool on = deck_ && deck_->engine().layer_on(s);
      const bool changing = layered ? deck_->engine().toggle_pending(s) : s == pending;
      if (changing ? (on != (bool)(now & 0x80)) : on) graphics.invertRect(x - 1, 0, 7, 9);
      if ((layered && s == active) || now < gate_flash_until_[s]) graphics.drawHLine(x - 1, 9, 7);
    }
    if (!deck_) return;
    const breaks::BreakEngine &e = deck_->engine();
    // tempo, its source, and bar.beat of the loop
    graphics.setPrintPos(38, 1);
    const int tenths = (int)lroundf(e.bpm() * 10.0f);
    graphics.print(tenths / 10);
    graphics.print(".");
    graphics.print(tenths % 10);
    graphics.setPrintPos(74, 1);
    graphics.print(SourceGlyph(e.tempo_source()));
    graphics.setPrintPos(92, 1);
    if (!e.running()) {
      graphics.print(e.waiting() ? "WAIT" : "STOP");
    } else {
      const int bpb = p_[breaks::P_BEATS_PER_BAR];
      const int beat = (int)floor(e.beat());
      graphics.print(beat / bpb + 1);
      graphics.print(".");
      graphics.print(beat % bpb + 1);
    }
    graphics.drawHLine(0, 10, 128);
  }

  // waveform of the active slot, the loop window and the playhead
  void DrawWave(int y0, int h) const {
    if (!deck_) return;
    const breaks::BreakEngine &e = deck_->engine();
    const int s = e.slot();
    const breaks::Slot &sl = slots_[s];
    const int mid = y0 + h / 2;
    if (!sl.ready) {
      graphics.setPrintPos(10, mid - 8);
      if (files_.loading_slot() == s) {
        graphics.print("Loading...");
        graphics.drawFrame(10, mid + 2, 108, 6);
        graphics.drawRect(11, mid + 3, files_.progress() * 106 / 100, 4);
      } else {
        graphics.print("Slot ");
        graphics.print((char)"ABXY"[s]);
        graphics.print(" is empty");
        graphics.setPrintPos(10, mid + 2);
        graphics.print("hold ");
        graphics.print((char)"ABXY"[s]);
        graphics.print(" to load");
      }
      return;
    }
    const breaks::SlotFile &f = files_.file(s);
    for (int c = 0; c < breaks::kOverview; ++c) {
      const int a = f.overview[c] * (h / 2) / 255;
      if (a > 0) graphics.drawVLine(c, mid - a, 2 * a + 1);
      else graphics.setPixel(c, mid);
    }
    // beat ticks along the bottom (a tail past the loop has none)
    const float beats = sl.beats;
    const float bw = (float)(sl.fpb() * 128.0 / sl.frames);  // pixels a beat
    for (int b = 0; b <= (int)beats; ++b) {
      const int x = constrain((int)(b * bw), 0, 127);
      graphics.drawVLine(x, y0 + h + 1, (b % p_[breaks::P_BEATS_PER_BAR]) ? 1 : 3);
    }
    // the loop window: a bar under the ticks
    const float st = e.loop_start(), len = e.loop_length();
    const int x0 = (int)(st * bw);
    int x1 = (int)((st + len) * bw);
    if (x1 > 128) x1 = 128;
    if (x1 > x0) graphics.drawHLine(x0, y0 + h + 4, x1 - x0);
    // the playhead
    const int px = (int)(e.head() * 128.0 / sl.frames);
    graphics.invertRect(constrain(px, 0, 127), y0, 1, h + 1);
  }

  void DrawFooter() const {
    if (!deck_) return;
    const breaks::BreakEngine &e = deck_->engine();
    // the two knobs: volume and shuffle
    // (left encoder: shuffle; right: volume)
    graphics.setPrintPos(1, 56);
    graphics.print(p_[breaks::P_SHUFFLE_MODE] ? "W" : "S");
    graphics.drawFrame(8, 57, 22, 6);
    graphics.drawRect(9, 58, Pct(p_[breaks::P_SHUFFLE]) * 20 / 100, 4);
    graphics.setPrintPos(34, 56);
    graphics.print("V");
    graphics.drawFrame(41, 57, 22, 6);
    graphics.drawRect(42, 58, Pct(p_[breaks::P_VOLUME]) * 20 / 100, 4);
    // what's happening
    graphics.setPrintPos(67, 56);
    if (e.repeating()) graphics.print("RPT");
    else if (e.reversed()) graphics.print("REV");
    else {
      char name[11];
      snprintf(name, sizeof(name), "%s", files_.file(e.slot()).name);
      graphics.print(name);
    }
    if (e.limiting()) graphics.drawRect(125, 56, 3, 7);  // output limiter at work
  }

  void DrawMain() const {
    DrawWave(13, 34);
    DrawFooter();
    if (audio_error_) {
      graphics.clearRect(20, 20, 88, 13);
      graphics.drawFrame(20, 20, 88, 13);
      graphics.setPrintPos(64 - (int)strlen(audio_error_) * 3, 23);
      graphics.print(audio_error_);
    }
    if (toast_ && millis() < toast_until_) {
      graphics.clearRect(24, 20, 80, 13);
      graphics.drawFrame(24, 20, 80, 13);
      graphics.setPrintPos(64 - (int)strlen(toast_) * 3, 23);
      graphics.print(toast_);
    }
  }

  void SelectSlot(int s) {
    if (!slots_[s].ready) {
      snprintf(toast_buf_, sizeof(toast_buf_), "%c EMPTY", "ABXY"[s]);
      Toast(toast_buf_);
      return;
    }
    Post(breaks::CMD_SELECT, 0, s);
  }

  // ---- CV, in the core ISR
  static float Volts(int32_t pitch, float deadband) {
    const float v = pitch * (1.0f / kVolt);
    return (v > -deadband && v < deadband) ? 0.0f : v;
  }

  void ProcessCv(OC::IOFrame *io) {
    const auto &pv = io->cv.pitch_values;
    breaks::Mods m;
    float volts[kCvIns + 1];
    for (int i = 0; i < kCvIns; ++i) {
      volts[i] = Volts(pv[i], 0.03f);
      cv_volts_[i] = volts[i];
    }
    // the LFO, synced to the loop (it restarts with it), as -5..+5 V
    {
      const double cyc = deck_->engine().beat() / kLfoBeats[lfo_rate_];
      volts[kCvIns] = 5.0f * breaks::Lfo(lfo_shape_, cyc, (int64_t)floor(cyc));
      cv_volts_[kCvIns] = volts[kCvIns];
    }
    // 5 V = the whole range (filter: -5 .. +5 V sweeps it)
    for (int d = CVD_VOLUME; d <= CVD_COMP; ++d) {
      const CvAssign a = cv_[d];
      if (!a.src) continue;
      m.add[d] = (int32_t)(volts[a.src - 1] * a.amt * 0.01f * 200.0f);
    }
    for (int k = 0; k < kSlots; ++k) {
      const CvAssign a = cv_[CVD_LEVEL_A + k];
      if (a.src) m.level_add[k] = (int32_t)(volts[a.src - 1] * a.amt * 0.01f * 200.0f);
    }
    // repeat size: 5 V x 100 % = the whole range (1/8 .. 1/64), up or down
    if (cv_[CVD_REPEAT_DIV].src) {
      const CvAssign a = cv_[CVD_REPEAT_DIV];
      m.repeat_div_add = (int32_t)lroundf(volts[a.src - 1] * a.amt * 0.01f * (3.0f / 5.0f));
    }
    // slot: 0 .. 5 V picks A .. Y
    if (cv_[CVD_SLOT].src) {
      const float v = volts[cv_[CVD_SLOT].src - 1] * cv_[CVD_SLOT].amt * 0.01f;
      m.slot = (int8_t)constrain((int)(v * (kSlots / 5.0f)), 0, kSlots - 1);
    }
    deck_->SetCv(m);
  }

  // CV outs: 1 loop start, 2 slice, 3 beat, 4 bar (10 ms triggers);
  // 5 loop ramp, 6 envelope (0-5 V), 7 repeat gate, 8 slot (A=0 .. Y=3 V)
  void ProcessOuts(OC::IOFrame *io) {
    const breaks::BreakEngine &e = deck_->engine();
    const uint32_t tick = io->tick;
    const uint32_t counts[4] = {e.loops(), e.steps(), e.beats_count(), e.bars_count()};
    uint32_t *last[4] = {&last_loops_, &last_steps_, &last_beats_, &last_bars_};
    for (int k = 0; k < 4; ++k) {
      if (counts[k] != *last[k]) trig_until_[k] = tick + OC_CORE_ISR_FREQ / 100;
      *last[k] = counts[k];
      io->outputs.set_pitch_value(k, (int32_t)(trig_until_[k] - tick) > 0 && e.running() ? 5 * kVolt : 0);
    }
    if (DAC_CHANNEL_COUNT < 8) return;
    const int spl = e.steps_per_loop();
    const float phase = spl > 0 ? (float)fmod(e.beat(), (double)e.loop_length()) / e.loop_length() : 0.0f;
    io->outputs.set_pitch_value(4, (int32_t)(phase * 5 * kVolt));
    io->outputs.set_pitch_value(5, (int32_t)(constrain(e.envelope() * 2.0f, 0.0f, 1.0f) * 5 * kVolt));
    io->outputs.set_pitch_value(6, e.repeating() ? 5 * kVolt : 0);
    io->outputs.set_pitch_value(7, e.slot() * kVolt);
  }

  // ---- MIDI realtime messages, read in the core ISR
  void OnMidiRealtime(uint8_t type) {
    switch (type) {
      case 0xF8: deck_->ClockEvent(AudioBreakDeck::MIDI_TICK, micros()); break;
      case 0xFA: deck_->ClockEvent(AudioBreakDeck::MIDI_START, micros()); break;
      case 0xFB: deck_->ClockEvent(AudioBreakDeck::MIDI_CONTINUE, micros()); break;
      case 0xFC: deck_->ClockEvent(AudioBreakDeck::MIDI_STOP, micros()); break;
      default: break;
    }
  }
  // MIDI is read on its own timer, ahead of the audio ISR, so ticks are
  // stamped when they arrive (app Process now runs from the main loop)
  IntervalTimer midi_timer_;
  static AppBreaks *midi_app_;
  static void MidiTimerISR() { if (midi_app_) midi_app_->ReadMidi(); }

  void ReadMidi() {
    const int src = clock_port_;
    if (MIDI_Uses_Serial8) {
      while (MIDI1.read()) {
        if (src == PORT_ANY || src == PORT_DIN) OnMidiRealtime(MIDI1.getType());
      }
    }
    while (usbMIDI.read()) {
      if (src == PORT_ANY || src == PORT_USB) OnMidiRealtime(usbMIDI.getType());
    }
    for (int h = 0; h < 2; ++h) {
      while (usbHostMIDI[h].read()) {
        if (src == PORT_ANY || src == PORT_HOST) OnMidiRealtime(usbHostMIDI[h].getType());
      }
    }
  }

  void ProcessGates(OC::IOFrame *io) {
    // Process runs from the main loop, behind the audio: stamp edges with the
    // time of their core tick, not now
    const uint16_t age = (uint16_t)((uint16_t)OC::CORE::ticks - OC::CORE::process_tick);
    const uint32_t at = micros() - (uint32_t)age * OC_CORE_TIMER_RATE;
    bool repeat = false;
    uint32_t edges = 0;
    for (int t = 0; t < 4; ++t) {
      const OC::DigitalInput in = static_cast<OC::DigitalInput>(t);
      const bool rose = io->digital_inputs.triggered(in);
      if (rose) edges |= 1u << t;
      switch (tr_job_[t]) {
        case TR_LOOP: if (rose) deck_->ClockEvent(AudioBreakDeck::LOOP_TRIG, at); break;
        case TR_CLOCK: if (rose) deck_->ClockEvent(AudioBreakDeck::PULSE, at); break;
        case TR_REPEAT: repeat |= io->digital_inputs.raised(in); break;
        case TR_NEXT: if (rose) deck_->Trigger(AudioBreakDeck::TRIG_NEXT); break;
        case TR_RANDOM: if (rose) deck_->Trigger(AudioBreakDeck::TRIG_RANDOM); break;
        default: break;
      }
    }
    deck_->SetRepeatGate(repeat);
    if (edges) gate_edges_ |= edges;
  }

  void CloseMenu() {
    if (page_ != PAGE_MAIN) last_menu_ = page_;
    page_ = PAGE_MAIN;
    amt_edit_ = false;
  }

  // In the menu: A / B step through the pages, X / Y pick the target slot
  void OnMenuButton(int b, const UI::Event &event) {
    if (event.type != UI::EVENT_BUTTON_PRESS) return;
    amt_edit_ = false;
    naming_ = false;
    constexpr int kMenuPages = PAGE_COUNT - 1;
    if (b < 2) {
      const int p = (page_ - 1 + (b ? 1 : kMenuPages - 1)) % kMenuPages;
      page_ = static_cast<Page>(p + 1);
    } else {
      target_ = (target_ + (b == 3 ? 1 : kSlots - 1)) % kSlots;
    }
  }

  void OnSlotButton(int s, const UI::Event &event) {
    const bool z_held = event.mask & OC::CONTROL_BUTTON_Z;
    if (event.type == UI::EVENT_BUTTON_PRESS && !z_held) {
      if (p_[breaks::P_LAYER] && slots_[s].ready) Post(breaks::CMD_TOGGLE, 0, s);  // layer: mute / unmute
      else SelectSlot(s);
    } else if (event.type == UI::EVENT_BUTTON_PRESS && z_held) {
      // Z + slot: empty it
      z_combo_ = true;
      files_.Clear(s);
      saved_paths_[s][0] = 0;
      MarkDirty();
      snprintf(toast_buf_, sizeof(toast_buf_), "CLEAR %c", "ABXY"[s]);
      Toast(toast_buf_);
    } else if (event.type == UI::EVENT_BUTTON_LONG_PRESS && !z_held) {
      // hold: browse for a sample for this slot
      target_ = s;
      page_ = PAGE_SD;
      files_.Scan();
      sd_cursor_ = constrain(sd_cursor_, 0, files_.count() ? files_.count() - 1 : 0);
    }
  }
};

constexpr const char *AppBreaks::kBootNames[];
constexpr int AppBreaks::kLengths[];
constexpr int AppBreaks::kGrains[];
constexpr int AppBreaks::kPpqns[];
constexpr float AppBreaks::kLfoBeats[];
constexpr uint8_t AppBreaks::kLfoIcon[];

AppBreaks *AppBreaks::midi_app_ = nullptr;

FLASHMEM void AppBreaks::Init() {
  ResetParams();
  LoadSettings();
  files_.normalise_ = normalise_;
  files_.mono_ = mono_;
  PushTrim();
  SetupAudio();
  if (deck_) {
    midi_app_ = this;
    midi_timer_.begin(MidiTimerISR, kMidiPollUs);
    midi_timer_.priority(kMidiPollPrio);
    files_.Init(deck_, slots_, kSampleRate, PsramPool());
    // the samples the slots had last time, ready but not playing
    Post(breaks::CMD_WAIT_START, 0, 0);
    for (int s = 0; s < kSlots; ++s)
      if (saved_paths_[s][0]) files_.Load(saved_paths_[s], s);
  }
}

FLASHMEM void AppBreaks::HandleAppEvent(OC::AppEvent event) {
  if (event == OC::APP_EVENT_RESUME) boot_cursor_ = OC::calibration_data.bootchoice();
}

void AppBreaks::Loop() {
  // a held repeat ends when the button is up, release event or not (turning the
  // encoder while it's held makes the UI swallow the release)
  if (l_held_ && !OC::ui.read_immediate(OC::CONTROL_BUTTON_L)) {
    l_held_ = false;
    Post(breaks::CMD_REPEAT_HOLD, 0, 0);
  }
  if (page_ == PAGE_PROJECTS && prev_page_ != PAGE_PROJECTS) OpenProjects();
  prev_page_ = page_;
  if (deck_) {
    const bool was_busy = files_.busy();
    files_.Step();
    // a session's layer mutes, once its samples are in
    if (restore_on_ >= 0 && !files_.busy()) {
      Post(breaks::CMD_SET_ON, 0, restore_on_);
      restore_on_ = -1;
    }
    if (was_busy && !files_.busy()) {
      message_at_ = millis();
      MarkDirty();  // remember the slots' files
      if (strncmp(files_.message(), "Loaded", 6)) Toast(files_.message());  // a load that failed
    }
    if (settings_dirty_ && !files_.busy() && millis() - settings_changed_ > 3000) SaveSettings();
  }
  const uint32_t edges = gate_edges_;
  if (edges) {
    gate_edges_ = 0;
    const uint32_t now = millis();
    for (int t = 0; t < 4; ++t)
      if (edges & (1u << t)) gate_flash_until_[t] = now + 60;
  }
}

void AppBreaks::DrawMenu() const {
  DrawHeader();
  switch (page_) {
    case PAGE_MAIN: DrawMain(); break;
    case PAGE_FX: DrawFxPage(); break;
    case PAGE_CV: DrawCvPage(); break;
    case PAGE_SD: DrawSdPage(); break;
    case PAGE_PROJECTS: DrawProjectsPage(); break;
    case PAGE_SETTINGS: DrawSettings(); break;
    default: DrawSystem(); break;
  }
}

void AppBreaks::DrawScreensaver() const {
  DrawWave(10, 40);
}

void AppBreaks::Process(OC::IOFrame *ioframe) {
  if (!deck_) return;
  ProcessGates(ioframe);
  ProcessCv(ioframe);
  ProcessOuts(ioframe);
}

FLASHMEM void AppBreaks::HandleButtonEvent(const UI::Event &event) {
  switch (event.control) {
    case OC::CONTROL_BUTTON_A:
    case OC::CONTROL_BUTTON_B:
    case OC::CONTROL_BUTTON_X:
    case OC::CONTROL_BUTTON_Y: {
      const int s = event.control == OC::CONTROL_BUTTON_A ? 0 : event.control == OC::CONTROL_BUTTON_B ? 1
                  : event.control == OC::CONTROL_BUTTON_X ? 2 : 3;
      if (page_ == PAGE_MAIN) OnSlotButton(s, event);
      else OnMenuButton(s, event);
      break;
    }

    case OC::CONTROL_BUTTON_Z:
      if (event.type == UI::EVENT_BUTTON_DOWN) {
        z_combo_ = false;
      } else if (z_combo_) {
        // Z was a modifier for this press
      } else if (page_ == PAGE_SYSTEM) {
        if (event.type == UI::EVENT_BUTTON_PRESS) SwitchFirmware(boot_cursor_);
      } else if (page_ == PAGE_SD) {
        if (event.type == UI::EVENT_BUTTON_PRESS) SdAction();
      } else if (page_ == PAGE_PROJECTS) {
        if (naming_) { if (event.type == UI::EVENT_BUTTON_PRESS) FinishName(true); }
        else if (event.type == UI::EVENT_BUTTON_PRESS) ProjectAction(false);
        else if (event.type == UI::EVENT_BUTTON_LONG_PRESS) ProjectAction(true);
      } else if (event.type == UI::EVENT_BUTTON_PRESS) {
        // tap: back to the top of the loop
        Post(breaks::CMD_RESTART, 0);
        Toast("RESTART");
      } else if (event.type == UI::EVENT_BUTTON_LONG_PRESS && deck_) {
        const bool run = !deck_->engine().running();
        Post(breaks::CMD_TRANSPORT, 0, run);
        Toast(run ? "START" : "STOP");
      }
      break;

    case OC::CONTROL_BUTTON_L:
      if (naming_) {
        if (event.type == UI::EVENT_BUTTON_PRESS) FinishName(false);  // cancel
        break;
      }
      if (page_ != PAGE_MAIN) {
        if (event.type == UI::EVENT_BUTTON_PRESS) CloseMenu();  // back to the main page
        break;
      }
      if (event.type == UI::EVENT_BUTTON_DOWN && (event.mask & OC::CONTROL_BUTTON_Z)) {
        // Z + left push: a new shuffle
        z_combo_ = true;
        Post(breaks::CMD_REROLL, 0);
        Toast("REROLL");
      } else if (event.type == UI::EVENT_BUTTON_DOWN) {
        // held: beat repeat
        l_held_ = true;
        Post(breaks::CMD_REPEAT_HOLD, 0, 1);
      }
      if (l_held_ && (event.type == UI::EVENT_BUTTON_PRESS || event.type == UI::EVENT_BUTTON_LONG_RELEASE)) {
        l_held_ = false;
        Post(breaks::CMD_REPEAT_HOLD, 0, 0);
      }
      break;

    case OC::CONTROL_BUTTON_R:
      if (event.type == UI::EVENT_BUTTON_PRESS) {
        if (page_ == PAGE_MAIN) {
          page_ = last_menu_;
        } else {
          const int box = CursorBox();
          amt_edit_ = box >= 0 && cv_[box].src && !amt_edit_;
        }
      } else if (event.type == UI::EVENT_BUTTON_LONG_PRESS && page_ != PAGE_MAIN) {
        CloseMenu();
      }
      break;

    default: break;
  }
}

FLASHMEM void AppBreaks::HandleEncoderEvent(const UI::Event &event) {
  const bool left = event.control == OC::CONTROL_ENCODER_L;
  switch (page_) {
    case PAGE_MAIN:
      // right: volume (the same side as Tape's level); left: shuffle
      if (!left) {
        SetParam(breaks::P_VOLUME, constrain(p_[breaks::P_VOLUME] + event.value * 20, 0, 1000));
        snprintf(toast_buf_, sizeof(toast_buf_), "VOL %d%%", Pct(p_[breaks::P_VOLUME]));
      } else {
        // turned while held for a repeat: the UI sends 10x steps then; undo that
        const int v = (l_held_ && (event.value >= 10 || event.value <= -10)) ? event.value / 10 : event.value;
        SetParam(breaks::P_SHUFFLE, constrain(p_[breaks::P_SHUFFLE] + v * 20, 0, 1000));
        snprintf(toast_buf_, sizeof(toast_buf_), "%s %d%%", p_[breaks::P_SHUFFLE_MODE] ? "WINDOW" : "SHUFFLE",
                 Pct(p_[breaks::P_SHUFFLE]));
      }
      Toast(toast_buf_);
      break;
    case PAGE_FX:
      if (left) {
        amt_edit_ = false;
        MoveFxCursor(event.value);
      } else {
        EditFx(event.value);
      }
      break;
    case PAGE_CV:
      cv_scroll_ = constrain(cv_scroll_ + event.value, 0, kCvIns + 1 - 5);
      break;
    case PAGE_SD:
      SdScroll(event.value);
      break;
    case PAGE_PROJECTS:
      if (naming_) NameKey(left, event.value);
      else {
        prj_cursor_ = constrain(prj_cursor_ + event.value, 0, PrjRows() - 1);
        prj_msg_ = nullptr;
      }
      break;
    case PAGE_SETTINGS:
      if (left) {
        set_cursor_ = constrain(set_cursor_ + event.value, 0, (int)SET_COUNT - 1);
        if (set_cursor_ < set_scroll_) set_scroll_ = set_cursor_;
        if (set_cursor_ >= set_scroll_ + 5) set_scroll_ = set_cursor_ - 4;
      } else {
        EditSetting(event.value);
      }
      break;
    case PAGE_SYSTEM:
      if (!left) boot_cursor_ = (boot_cursor_ + kBootChoices + event.value) % kBootChoices;
      break;
    default: break;
  }
}

void AppBreaks::GetIOConfig(OC::IOConfig &ioconfig) const { }
void AppBreaks::DrawDebugInfo() const { }
size_t AppBreaks::SaveAppData(util::StreamBufferWriter &) const { return 0; }
size_t AppBreaks::RestoreAppData(util::StreamBufferReader &) { return 0; }
