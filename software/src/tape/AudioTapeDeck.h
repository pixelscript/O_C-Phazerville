// AudioTapeDeck: Teensy Audio wrapper around tape::TapeEngine.
//
// Threads:
//  - loop()/UI posts commands through a single-producer queue (Post).
//  - trigger-input actions are flagged with an atomic bitmask (Trigger).
//  - clock events, time-stamped, go through a second queue (ClockEvent), fed
//    from the MIDI timer (MIDI) and from app Process (a pulse clock).
//  - update() runs in the audio software interrupt and owns the engine.
// The UI reads engine status directly; single fields are read atomically,
// which is all the display needs.
//
// Audio is float32 at the deck's edges (the codec path on main-dev); the
// engine records and plays int16, so the deck converts in and out itself.

#pragma once

#include <Arduino.h>
#include <AudioStream.h>
#include "AudioStream_F32.h"
#include "TapeEngine.h"

class AudioTapeDeck : public AudioStream_F32 {
public:
  AudioTapeDeck() : AudioStream_F32(2, inputs_) { }

  void Init(int16_t *mem, uint32_t frames_per_track, int16_t *preroll,
            uint32_t preroll_frames, uint32_t sample_rate, uint32_t *undo_bitmap) {
    engine_.Init(mem, frames_per_track, preroll, preroll_frames, sample_rate, undo_bitmap);
  }

  // UI thread only
  bool Post(const tape::Command &c) {
    const uint32_t head = head_;
    const uint32_t next = (head + 1) % kQueueSize;
    if (next == tail_) return false;  // full: drop
    queue_[head] = c;
    __asm__ volatile("dmb" ::: "memory");
    head_ = next;
    return true;
  }
  void Post(tape::CommandType type, int track, int32_t arg = 0) {
    Post(tape::Command{type, (uint8_t)track, arg});
  }

  static constexpr uint32_t kResetBit = 1u << 8;  // Trigger(kResetBit): reset loops

  // Any context (ISR-safe): request CMD_ACTION on tracks in `mask`
  void Trigger(uint32_t mask) {
    __atomic_fetch_or(&pending_actions_, mask, __ATOMIC_RELAXED);
  }

  // MIDI realtime messages; MIDI timer only (single producer)
  // CLOCK_PULSE: a pulse clock's pulse, from app Process
  enum ClockMsg : uint8_t { CLOCK_TICK, CLOCK_START, CLOCK_CONTINUE, CLOCK_STOP, CLOCK_PULSE };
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
  void SetCv(const tape::Mods &m) {
    __asm__ volatile("" ::: "memory");
    cv_ = m;
    __asm__ volatile("" ::: "memory");
  }

  const tape::TapeEngine &engine() const { return engine_; }

  virtual void update() override {
    // commands first, so an action lands at the start of this block
    while (tail_ != head_) {
      engine_.Apply(queue_[tail_]);
      tail_ = (tail_ + 1) % kQueueSize;
    }
    {
      __asm__ volatile("" ::: "memory");
      const tape::Mods m = cv_;  // a torn copy is harmless: it's refreshed every tick
      engine_.SetMods(m);
    }

    // MIDI clock: convert arrival time to a frame on the engine timeline. The
    // input block we're about to process covers roughly the last block period,
    // so "now" is about one block past the engine's current frame.
    const uint32_t now_us = micros();
    const double block_end = (double)engine_.now() + AUDIO_BLOCK_SAMPLES;
    while (ev_tail_ != ev_head_) {
      const ClockEv &ev = events_[ev_tail_];
      const double frame = block_end - (double)(uint32_t)(now_us - ev.us) * (AUDIO_SAMPLE_RATE_EXACT / 1e6);
      switch (ev.msg) {
        case CLOCK_TICK: engine_.OnClockTick(frame); break;
        case CLOCK_START: engine_.OnClockStart(); break;
        case CLOCK_CONTINUE: engine_.OnClockContinue(); break;
        case CLOCK_STOP: engine_.OnClockStop(); break;
        case CLOCK_PULSE: engine_.OnPulse(frame); break;
      }
      ev_tail_ = (ev_tail_ + 1) % kEventQueueSize;
    }

    const uint32_t actions = __atomic_exchange_n(&pending_actions_, 0u, __ATOMIC_RELAXED);
    for (int k = 0; k < tape::kTracks; ++k) {
      if (actions & (1u << k)) engine_.Apply(tape::Command{tape::CMD_ACTION, (uint8_t)k, 1});  // from a trigger
    }
    if (actions & kResetBit) engine_.Apply(tape::Command{tape::CMD_RESET_LOOPS, 0, 0});

    audio_block_f32_t *in_l = receiveReadOnly_f32(0);
    audio_block_f32_t *in_r = receiveReadOnly_f32(1);
    audio_block_f32_t *out_l = allocate_f32();
    audio_block_f32_t *out_r = allocate_f32();
    if (out_l && out_r) {
      if (in_l) ToI16(in_l->data, il_);
      if (in_r) ToI16(in_r->data, ir_);
      engine_.Process(in_l ? il_ : nullptr, in_r ? ir_ : nullptr, ol_, or_, AUDIO_BLOCK_SAMPLES);
      for (int i = 0; i < AUDIO_BLOCK_SAMPLES; ++i) {
        out_l->data[i] = ol_[i] * (1.0f / 32768.0f);
        out_r->data[i] = or_[i] * (1.0f / 32768.0f);
      }
      transmit(out_l, 0);
      transmit(out_r, 1);
    }
    if (out_l) release(out_l);
    if (out_r) release(out_r);
    if (in_l) release(in_l);
    if (in_r) release(in_r);
  }

private:
  static constexpr uint32_t kQueueSize = 32;
  static constexpr uint32_t kEventQueueSize = 64;  // ~10 blocks of clock at 300 bpm
  struct ClockEv { ClockMsg msg; uint32_t us; };
  ClockEv events_[kEventQueueSize];
  volatile uint32_t ev_head_ = 0;
  volatile uint32_t ev_tail_ = 0;
  audio_block_f32_t *inputs_[2];
  int16_t il_[AUDIO_BLOCK_SAMPLES], ir_[AUDIO_BLOCK_SAMPLES];
  int16_t ol_[AUDIO_BLOCK_SAMPLES], or_[AUDIO_BLOCK_SAMPLES];
  tape::TapeEngine engine_;

  // float (full scale +/-1) to int16, rounded and saturated
  static void ToI16(const float *in, int16_t *out) {
    for (int i = 0; i < AUDIO_BLOCK_SAMPLES; ++i) {
      const float v = in[i] * 32768.0f;
      out[i] = v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int16_t)lrintf(v);
    }
  }
  tape::Command queue_[kQueueSize];
  volatile uint32_t head_ = 0;
  volatile uint32_t tail_ = 0;
  uint32_t pending_actions_ = 0;
  tape::Mods cv_;
};
