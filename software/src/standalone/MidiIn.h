#pragma once
// Shared by the standalone images (Tape, Breaks): reads every MIDI port on a
// timer of its own, ahead of the audio ISR, so clock ticks are stamped when
// they arrive (app Process runs from the main loop on main-dev). Every port is
// read so its buffer can't fill; only the chosen one is passed on.

#include <Arduino.h>
#include "../HSMIDI.h"

namespace sa {

enum MidiPort : uint8_t { PORT_ANY, PORT_DIN, PORT_USB, PORT_HOST, PORT_COUNT };

inline const char *MidiPortName(int p) {
  static const char *const n[PORT_COUNT] = {"any", "DIN", "USB dev", "USB host"};
  return n[p < 0 || p >= PORT_COUNT ? 0 : p];
}

class MidiIn {
public:
  using Handler = void (*)(uint8_t type);  // a message's type (0xF8 clock ...)

  // Start reading. `port` is the app's setting (a MidiPort), read every poll.
  void Begin(Handler on_message, const int *port) {
    handler_ = on_message;
    port_ = port;
    Self() = this;
    timer_.begin(Isr, kPollUs);
    timer_.priority(kPrio);  // (all timers share one priority: the core ISR's)
  }

private:
  static constexpr uint32_t kPollUs = 200;
  static constexpr int kPrio = 112;  // above the audio ISR (208)

  static MidiIn *&Self() { static MidiIn *s = nullptr; return s; }
  static void Isr() { if (Self()) Self()->Read(); }

  void Pass(int from, uint8_t type) {
    const int p = *port_;
    if (p == PORT_ANY || p == from) handler_(type);
  }

  void Read() {
    if (MIDI_Uses_Serial8) {
      while (MIDI1.read()) Pass(PORT_DIN, MIDI1.getType());
    }
    while (usbMIDI.read()) Pass(PORT_USB, usbMIDI.getType());
    for (int h = 0; h < 2; ++h) {
      while (usbHostMIDI[h].read()) Pass(PORT_HOST, usbHostMIDI[h].getType());
    }
  }

  IntervalTimer timer_;
  Handler handler_ = nullptr;
  const int *port_ = nullptr;
};

}  // namespace sa
