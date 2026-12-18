#pragma once
// Shared by the standalone images (Tape, Breaks): CV boxes, the menu's tabs,
// the CV overview, and the System page. Include from an app header (it uses
// the app's graphics, PARAM_MAP_ICONS and calibration, as the apps do).

#include <stdio.h>
#include <string.h>

namespace sa {

// ---- CV boxes: every value that can be modulated picks an input and amount
static constexpr int kCvIns = 8;
static constexpr int kSrcLfo = kCvIns + 1;  // after CV1-8, for apps that have one
struct CvAssign { int8_t src; int16_t amt; };  // src 0 = none; amt -500..+500 %
static constexpr uint8_t kLfoIcon[8] = {0x00, 0x00, 0x00, 0x3e, 0x20, 0x20, 0x00, 0x00};

inline void StepCvSource(CvAssign &a, int delta, int max_src) {
  a.src = (int8_t)constrain(a.src + delta, 0, max_src);
}

// finer near zero, coarser further out, so +/-500% is quick to reach
inline void StepCvAmount(CvAssign &a, int delta) {
  for (int n = delta < 0 ? -delta : delta; n > 0; --n) {
    const int mag = a.amt < 0 ? -a.amt : a.amt;
    const bool out = (delta > 0) == (a.amt >= 0);  // moving away from zero
    const int m = out ? mag : mag - 1;
    const int step = m < 100 ? 5 : m < 200 ? 10 : 25;
    a.amt = (int16_t)constrain(a.amt + (delta > 0 ? step : -step), -500, 500);
  }
}

// "cv src amt src amt ..." in the settings files
inline void WriteCv(File &f, const CvAssign *cv, int n) {
  f.print("cv");
  for (int d = 0; d < n; ++d) f.printf(" %d %d", cv[d].src, cv[d].amt);
  f.print("\n");
}
// `p` is the text after "cv"; reads as many as there are
inline void ParseCv(const char *p, CvAssign *cv, int n, int max_src) {
  for (int d = 0; d < n; ++d) {
    int src, amt, used = 0;
    if (sscanf(p, " %d %d%n", &src, &amt, &used) != 2) break;
    cv[d] = CvAssign{(int8_t)constrain(src, 0, max_src), (int16_t)constrain(amt, -500, 500)};
    p += used;
  }
}

// ---- drawing
static constexpr int kValueX = 52, kBoxX = 112;

inline void MoreBelow() {
  graphics.drawLine(122, 60, 125, 63);
  graphics.drawLine(125, 63, 128, 60);
}

// label | value (a bar 0-100, or text) | CV box, as in Phazerville: the input's
// number as a small icon (blank until assigned) and a line showing the
// modulation coming in now. `box` null: no box; `volts` by source (src - 1).
inline void DrawModRow(int row, const char *label, const char *text, int bar, const CvAssign *box,
                       const volatile float *volts, int sel_col) {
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
  if (box) {
    if (box->src) {
      graphics.drawBitmap8(kBoxX, y, 8, box->src == kSrcLfo ? kLfoIcon : PARAM_MAP_ICONS + 8 * box->src);
      // ~4 px per volt (after the amount), up for positive, down for negative
      const float v = volts[box->src - 1] * box->amt * 0.01f;
      const int h = constrain((int)lroundf(v * 4.0f), -9, 9);
      if (h) graphics.drawLine(kBoxX + 7, y + 4, kBoxX + 7, y + 4 - h);
    } else if (sel_col == 1) {
      graphics.drawFrame(kBoxX, y, 7, 7);  // an empty box, to show where it is
    }
  }
  if (sel_col == 0) graphics.invertRect(0, y - 1, box ? kBoxX - 2 : 128, 9);
  if (sel_col == 1) graphics.invertRect(kBoxX - 1, y - 1, 10, 9);
}

// the amount being edited, in place of the tabs
inline void DrawCvAmountHeader(const CvAssign &a) {
  char buf[20];
  if (a.src == kSrcLfo) snprintf(buf, sizeof(buf), "LFO  %+d%%", a.amt);
  else snprintf(buf, sizeof(buf), "CV%d  %+d%%", a.src, a.amt);
  graphics.setPrintPos(64 - (int)strlen(buf) * 3, 1);
  graphics.print(buf);
  graphics.invertRect(0, 0, 128, 10);
}

// the menu's tabs (A / B step through them), the current one inverted
inline void DrawTabs(const char *const *tabs, int first, int count, int current, int gap) {
  int x = 1;
  for (int p = first; p < count; ++p) {
    const int w = (int)strlen(tabs[p]) * 6;
    graphics.setPrintPos(x, 1);
    graphics.print(tabs[p]);
    if (p == current) graphics.invertRect(x - 1, 0, w + 1, 10);
    x += w + gap;
  }
  graphics.drawHLine(0, 10, 128);
}

// CV page: each input's voltage and what it drives (the first, and how many
// more). `inputs` 8, or 9 with an LFO; `name(d, buf, n)` names destination d.
template <typename NameFn>
void DrawCvOverview(int scroll, int inputs, const volatile float *volts, const CvAssign *cv, int dests,
                    NameFn name) {
  char buf[16];
  for (int r = 0; r < 5; ++r) {
    const int i = scroll + r;
    if (i >= inputs) break;
    const int y = 13 + r * 10;
    graphics.setPrintPos(2, y);
    if (i == kCvIns) {
      graphics.print("LFO");
    } else {
      graphics.print("CV");
      graphics.print(i + 1);
    }
    // the input now, -5..+5 V around a centre tick
    const int v = constrain((int)lroundf(volts[i] * 2.0f), -10, 10);
    graphics.drawVLine(31, y, 7);
    if (v > 0) graphics.drawRect(32, y + 2, v, 3);
    if (v < 0) graphics.drawRect(31 + v, y + 2, -v, 3);
    int first = -1, count = 0;
    for (int d = 0; d < dests; ++d)
      if (cv[d].src == i + 1) { if (first < 0) first = d; ++count; }
    graphics.setPrintPos(46, y);
    if (first < 0) {
      graphics.print("-");
    } else {
      name(first, buf, sizeof(buf));
      graphics.print(buf);
      if (count > 1) {
        graphics.print(" +");
        graphics.print(count - 1);
      }
    }
  }
  if (scroll + 5 < inputs) MoreBelow();
}

// ---- System page: memory, CPU, and which firmware to boot into
static constexpr int kBootChoices = 4;
inline const char *BootName(int i) {
  static const char *const n[kBootChoices] = {"A Phazerville+Audio", "B Phazerville MIDI", "X Tape", "Y Breaks"};
  return n[i < 0 || i >= kBootChoices ? 0 : i];
}

// `psram` is the app's own memory line, after "PSRAM "
inline void DrawSystemPage(const char *psram, int boot_cursor) {
  graphics.setPrintPos(1, 14);
  graphics.print("PSRAM ");
  graphics.print(psram);
  graphics.setPrintPos(1, 23);
  graphics.print("CPU ");
  graphics.print((int)AudioProcessorUsage());
  graphics.print("% max ");
  graphics.print((int)AudioProcessorUsageMax());
  graphics.print("%");
  graphics.setPrintPos(1, 33);
  graphics.print("Boot into:");
  graphics.setPrintPos(7, 43);
  graphics.print(BootName(boot_cursor));
  graphics.invertRect(1, 42, 126, 9);
  graphics.setPrintPos(1, 55);
  graphics.print("Z: save + restart");
}

// Store the boot choice in the shared calibration block (only the bootchoice
// bits change) and reset; slot 0 then jumps to the chosen slot.
inline void SwitchFirmware(int choice) {
  AudioNoInterrupts();
  OC::calibration_data.set_bootchoice(choice);
  OC::calibration_save();
  SCB_AIRCR = 0x05FA0004;
  while (true) { }
}

}  // namespace sa
