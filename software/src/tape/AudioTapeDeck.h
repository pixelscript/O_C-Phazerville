// AudioTapeDeck: Teensy Audio wrapper around tape::TapeEngine.
//
// Threads:
//  - loop()/UI posts commands through a single-producer queue (Post).
//  - the core ISR flags trigger-input actions with an atomic bitmask (Trigger)
//    and passes MIDI clock messages, time-stamped, through a second
//    single-producer queue (ClockEvent).
//  - update() runs in the audio software interrupt and owns the engine.
// The UI reads engine status directly; single fields are read atomically,
// which is all the display needs.

#pragma once

#include <Arduino.h>
#include <AudioStream.h>
#include "TapeEngine.h"

class AudioTapeDeck : public AudioStream {
public:
  AudioTapeDeck() : AudioStream(2, inputs_) { }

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

  // Any context (ISR-safe): request CMD_ACTION on tracks in `mask`
  void Trigger(uint32_t mask) {
    __atomic_fetch_or(&pending_actions_, mask, __ATOMIC_RELAXED);
  }

  // MIDI realtime messages; core ISR only
  enum ClockMsg : uint8_t { CLOCK_TICK, CLOCK_START, CLOCK_CONTINUE, CLOCK_STOP };
  void ClockEvent(ClockMsg msg) {
    const uint32_t head = ev_head_;
    const uint32_t next = (head + 1) % kEventQueueSize;
    if (next == ev_tail_) return;  // full: drop
    events_[head].msg = msg;
    events_[head].us = micros();
    __asm__ volatile("dmb" ::: "memory");
    ev_head_ = next;
  }

  // CV modulation from the core ISR, picked up at the next block
  void SetCv(float speed_mul, const int32_t *fx_add, const int32_t *level_add) {
    cv_speed_mul_ = speed_mul;
    for (int i = 0; i < tape::FX_COUNT; ++i) cv_fx_[i] = fx_add[i];
    for (int k = 0; k < tape::kTracks; ++k) cv_level_[k] = level_add[k];
  }

  const tape::TapeEngine &engine() const { return engine_; }

  virtual void update() override {
    // commands first, so an action lands at the start of this block
    while (tail_ != head_) {
      engine_.Apply(queue_[tail_]);
      tail_ = (tail_ + 1) % kQueueSize;
    }
    {
      int32_t fx[tape::FX_COUNT], lv[tape::kTracks];
      for (int i = 0; i < tape::FX_COUNT; ++i) fx[i] = cv_fx_[i];
      for (int k = 0; k < tape::kTracks; ++k) lv[k] = cv_level_[k];
      engine_.SetMods(cv_speed_mul_, fx, lv);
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
      }
      ev_tail_ = (ev_tail_ + 1) % kEventQueueSize;
    }

    const uint32_t actions = __atomic_exchange_n(&pending_actions_, 0u, __ATOMIC_RELAXED);
    for (int k = 0; k < tape::kTracks; ++k) {
      if (actions & (1u << k)) engine_.Apply(tape::Command{tape::CMD_ACTION, (uint8_t)k, 0});
    }

    audio_block_t *in_l = receiveReadOnly(0);
    audio_block_t *in_r = receiveReadOnly(1);
    audio_block_t *out_l = allocate();
    audio_block_t *out_r = allocate();
    if (out_l && out_r) {
      engine_.Process(in_l ? in_l->data : nullptr, in_r ? in_r->data : nullptr,
                      out_l->data, out_r->data, AUDIO_BLOCK_SAMPLES);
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
  audio_block_t *inputs_[2];
  tape::TapeEngine engine_;
  tape::Command queue_[kQueueSize];
  volatile uint32_t head_ = 0;
  volatile uint32_t tail_ = 0;
  uint32_t pending_actions_ = 0;
  volatile float cv_speed_mul_ = 1.0f;
  volatile int32_t cv_fx_[tape::FX_COUNT] = {};
  volatile int32_t cv_level_[tape::kTracks] = {};
};
