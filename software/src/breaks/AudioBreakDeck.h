// AudioBreakDeck: Teensy Audio wrapper around breaks::BreakEngine.
//
// Same threading as the Tape deck (src/tape/AudioTapeDeck.h):
//  - loop()/UI posts commands through a single-producer queue (Post).
//  - trigger-input actions are flagged with an atomic bitmask (Trigger).
//  - clock events, time-stamped, go through a second queue (ClockEvent), fed
//    from the MIDI timer and from app Process.
//  - update() runs in the audio software interrupt and owns the engine.
// The UI reads engine status directly; single fields are read atomically.
// Audio leaves as float32 (the codec path on main-dev).

#pragma once

#include <Arduino.h>
#include <AudioStream.h>
#include "AudioStream_F32.h"
#include "BreakEngine.h"

class AudioBreakDeck : public AudioStream_F32 {
public:
  AudioBreakDeck() : AudioStream_F32(0, nullptr) { }

  void Init(breaks::Slot *slots, uint32_t sample_rate) { engine_.Init(slots, sample_rate); }

  // UI thread only
  bool Post(const breaks::Command &c) {
    const uint32_t head = head_;
    const uint32_t next = (head + 1) % kQueueSize;
    if (next == tail_) return false;  // full: drop
    queue_[head] = c;
    __asm__ volatile("dmb" ::: "memory");
    head_ = next;
    return true;
  }
  bool Post(breaks::CommandType type, int track, int32_t arg = 0) {
    return Post(breaks::Command{type, (uint8_t)track, arg});
  }

  // Any context (ISR-safe)
  enum TriggerBit : uint32_t {
    TRIG_NEXT = 1u << 0,      // next slot
    TRIG_RANDOM = 1u << 1,    // a random slot
  };
  void Trigger(uint32_t mask) {
    __atomic_fetch_or(&pending_, mask, __ATOMIC_RELAXED);
  }
  void SetRepeatGate(bool on) { repeat_gate_ = on; }

  // Clock events with the time they happened (micros); any context
  enum ClockMsg : uint8_t { MIDI_TICK, MIDI_START, MIDI_CONTINUE, MIDI_STOP, PULSE, LOOP_TRIG };
  void ClockEvent(ClockMsg msg, uint32_t us) {
    uint32_t primask;
    __asm__ volatile("mrs %0, primask" : "=r"(primask));
    __disable_irq();  // two producers: the MIDI timer can interrupt app Process
    const uint32_t head = ev_head_;
    const uint32_t next = (head + 1) % kEventQueueSize;
    if (next != ev_tail_) {  // else full: drop
      events_[head].msg = msg;
      events_[head].us = us;
      __asm__ volatile("dmb" ::: "memory");
      ev_head_ = next;
    }
    if (!primask) __enable_irq();
  }

  // CV modulation from the core ISR, picked up at the next block
  void SetCv(const breaks::Mods &m) {
    __asm__ volatile("" ::: "memory");
    cv_ = m;
    __asm__ volatile("" ::: "memory");
  }

  const breaks::BreakEngine &engine() const { return engine_; }

  virtual void update() override {
    while (tail_ != head_) {
      engine_.Apply(queue_[tail_]);
      tail_ = (tail_ + 1) % kQueueSize;
    }
    {
      __asm__ volatile("" ::: "memory");
      const breaks::Mods m = cv_;  // a torn copy is harmless: refreshed every tick
      engine_.SetMods(m);
    }
    engine_.OnRepeatGate(repeat_gate_);

    // clock events: arrival time to a frame on the engine timeline (the block
    // about to be made ends about one block past the engine's frame)
    const uint32_t now_us = micros();
    const double block_end = (double)engine_.now() + AUDIO_BLOCK_SAMPLES;
    while (ev_tail_ != ev_head_) {
      const ClockEv &ev = events_[ev_tail_];
      const double frame = block_end - (double)(uint32_t)(now_us - ev.us) * (AUDIO_SAMPLE_RATE_EXACT / 1e6);
      switch (ev.msg) {
        case MIDI_TICK: engine_.OnMidiTick(frame); break;
        case MIDI_START: engine_.OnMidiStart(); break;
        case MIDI_CONTINUE: engine_.OnMidiContinue(); break;
        case MIDI_STOP: engine_.OnMidiStop(); break;
        case PULSE: engine_.OnClockPulse(frame); break;
        case LOOP_TRIG: engine_.OnLoopTrigger(frame); break;
      }
      ev_tail_ = (ev_tail_ + 1) % kEventQueueSize;
    }

    const uint32_t t = __atomic_exchange_n(&pending_, 0u, __ATOMIC_RELAXED);
    if (t & TRIG_NEXT) engine_.OnNextSlot(1);
    if (t & TRIG_RANDOM) engine_.OnRandomSlot();

    audio_block_f32_t *out_l = allocate_f32();
    audio_block_f32_t *out_r = allocate_f32();
    if (out_l && out_r) {
      engine_.Process(out_l->data, out_r->data, AUDIO_BLOCK_SAMPLES);
      transmit(out_l, 0);
      transmit(out_r, 1);
    }
    if (out_l) release(out_l);
    if (out_r) release(out_r);
  }

private:
  static constexpr uint32_t kQueueSize = 64;
  static constexpr uint32_t kEventQueueSize = 64;  // ~10 blocks of clock at 300 bpm
  struct ClockEv { ClockMsg msg; uint32_t us; };
  ClockEv events_[kEventQueueSize];
  volatile uint32_t ev_head_ = 0;
  volatile uint32_t ev_tail_ = 0;
  breaks::BreakEngine engine_;
  breaks::Command queue_[kQueueSize];
  volatile uint32_t head_ = 0;
  volatile uint32_t tail_ = 0;
  uint32_t pending_ = 0;
  volatile bool repeat_gate_ = false;
  breaks::Mods cv_;
};
