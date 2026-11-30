---
layout: default
---
# Tape

_Tape_ is a four-track stereo tape looper for the O.R.N.8 (Teensy 4.1). It's
built for playing, not for careful track-building: record loops on the fly,
layer them, bend them with the tape speed and mess them up a bit.

Tape is its own firmware. It lives in the multiboot image next to
Phazerville, in the slot the boot menu calls **X: Tape Looper**.

- Four stereo tracks, about **35 seconds each** with 32 MB of PSRAM.
- Follows **MIDI clock**: actions land on the beat or bar, and loops are whole
  bars long. Without clock, the first loop you record sets the length.
- **Varispeed** with a motor that has some weight to it, reverse and tape stops.
  Recording follows the speed, as on real tape.
- **Undo / redo** of the last overdub, new loop or clear.
- Tape character: wow, flutter, drive, tone, hiss, dropouts, overdub feedback
  and generation loss. Per-track **Scramble** and **Stutter**.
- Eight CV ins and eight CV outs, four trigger inputs.
- Save and load whole tapes as WAV files on the SD card.

### Getting in and out

- **Into Tape:** hold **Z** while powering on, press **X**. Keep holding Z as
  you press X to make Tape the firmware the module always starts in.
- **Back to Phazerville:** on Tape's **System** page, turn the right encoder to
  *A Phazerville+Audio* (or *B Phazerville MIDI*) and press **Z**. The module
  restarts into it. Or power on holding Z and pick another slot.

Tape reads Phazerville's calibration (CV scaling, screen flip, encoder
direction) and never changes Phazerville's settings or presets. Its own
settings and tapes live on the SD card under `/TAPE/`.

### Controls

| Control | Action |
| --- | --- |
| **A / B / X / Y** | Select track A-D. **Hold** to mute / unmute it. |
| **Z** (tap) | On the selected track: **record** → close the loop and **play** → **overdub** → play … |
| **Z** (hold, release) | **Undo** the last overdub, new loop or clear. Again to **redo**. |
| **Z** held + **A/B/X/Y** | **Clear** that track (undo brings it back). |
| **Left encoder** | Tape speed. |
| **Left push** | Reverse (the motor runs down through zero and back up). |
| **Left hold** | Tape stop / start. |
| **Z** held + **left push** | Speed back to 1×, forwards. |
| **Right encoder** | Level of the selected track (deck page); edits values on other pages. |
| **Right push** | Next page: Deck → Track → Tape FX → Tapes → Settings → System. |
| **Z** held + **right push** | Phazerville's app menu (Setup / About: calibration etc.). |
| **TR1-4** | Each trigger does what Z does, for its own track. |

On the Track, Tape FX and Settings pages, the **left encoder** moves the
cursor and the **right encoder** changes the value.

### The deck

```
PLAY 120.0  3.2   [meter]     state, tempo (or loop length), bar.beat, input level
   (reel)  x0.50  (reel)      speed, when it isn't 1x
        ---[head]---          the head lights up while recording
A> ▓▓░  B. ░░░  X* ░░░  Y- ▓  tracks: state and loop position
```

Track states: `.` empty, `R` recording, `r` recording on to the end of the
loop, `>` playing, `O` overdubbing, `-` muted, `*` waiting for the beat/bar.

The reels turn with the motor. The tape winds from left to right as the loop
goes round, and a nearly empty reel spins faster than a full one.

### Timing

**With MIDI clock** (DIN, USB, or a USB host device: choose in Settings):

- Z and the triggers act on the next **beat, bar, 2 bars or 4 bars**
  (Settings › Quantize). A blinking `*` means a track is waiting.
- Press up to **150 ms after** the downbeat and it still counts as on it.
  Tape keeps a short buffer of the input, so the start of the take isn't lost.
- Loops are whole beats/bars long and stay locked to the clock.
- **MIDI Start** sends playing loops back to the top; **Stop** stops the tape
  (Settings › MIDI start: *follow* or *ignore*).
- If the clock stops for 2 seconds, Tape carries on in free timing.

**Without clock** the first loop sets the length. With Quantize on, later
actions wait for that loop to come round, and loops are rounded to whole
multiples of it: stop a little late and it's trimmed; stop early and
recording carries on to the end of the loop. With Quantize *off*, everything
happens the moment you press.

### Speed

All four tracks run off one motor, like a multitrack tape machine.

- **Speed knob** (Settings): *smooth* (0.01 steps), *semitone*, or *ratios*
  (¼, ½, ⅔, ¾, 1, 4/3, 3/2, 2).
- **Motor** (Settings): *instant*, *fast*, *medium* or *slow*, which is how long
  the tape takes to reach a new speed, stop, or reverse.
- **Recording follows the speed:** record at ½ and play back at 1× for an
  octave up.
- Clock-synced loops drift while you're off 1×, and snap back in time (with
  a short crossfade) when you return to exactly 1×.

### Track page

For the selected track:

- **Level**
- **Modifier**
  - *Scramble*: at each eighth of the loop, a chance (**Chance**) of playing a
    different eighth instead.
  - *Stutter*: repeat a **Window** of ½, ¼, ⅛ or 1/16 of the loop.

Modifiers change only what you *hear*. The tape underneath keeps moving
normally, so overdubs, sync and quantise aren't affected, and turning a
modifier off drops you straight back in time. Jumps are crossfaded.

### Tape FX page

| | |
| --- | --- |
| **Wow** | Slow, wandering pitch wobble. |
| **Flutter** | Fast pitch wobble. |
| **Drive** | Warm saturation on the tape's output. |
| **Tone** | Darkens the tape, down to a tired-cassette ~1.2 kHz. |
| **Hiss** | Tape hiss, only while there's tape playing. |
| **Dropouts** | Now and then the tape loses the head for a moment. |
| **Feedback** | How much of the old layer an overdub keeps (100% = sound-on-sound, lower = layers fade away). |
| **Gen loss** | Each overdub pass dulls the older layers a little. |

Stacked overdubs saturate softly instead of clipping.

### Tapes page (SD card)

- **+ Save new tape** saves every track with a loop into a new folder,
  `/TAPE/T001`, `/TAPE/T002`… as `A.WAV`-`D.WAV` (48 kHz 16-bit stereo) plus
  `SESSION.TXT` (levels, modifiers, mutes).
- Pick a saved tape and press **Z twice** to load it. It **replaces** the
  current loops; undo can't bring them back.
- Saving and loading happen in the background; the loops keep playing while
  saving.
- **Import:** put 16-bit WAVs named `A.WAV`-`D.WAV` in a new folder such as
  `/TAPE/T050`. Mono is fine. Anything longer than a track is cut short, and
  a different sample rate just plays at a different speed.

Settings and the Track/Tape FX values are remembered on the card
(`/TAPE/SETTINGS.TXT`), saved a few seconds after you change something.

### CV

| Input | |
| --- | --- |
| **CV 1** | Tape speed, **1 V/octave** (+1 V = double speed). |
| **CV 2** | + Wow (5 V = full). |
| **CV 3** | + Tone. |
| **CV 4** | + Drive. |
| **CV 5-8** | Track A-D level, ±20% per volt. |

| Output | |
| --- | --- |
| **Out 1-4** | Track A-D envelope, 0-5 V. |
| **Out 5-8** | Track A-D loop position as a 0-5 V ramp, or a trigger at the top of each loop (Settings › Outs 5-8). |

### Settings page

| | |
| --- | --- |
| **Quantize** | off / beat / bar / 2 bars / 4 bars |
| **Beats/bar** | 1-16 |
| **Clock in** | any / DIN / USB device / USB host |
| **MIDI start** | follow (Start/Stop drive the tape) or ignore |
| **Monitor in** | Pass the input through to the output. Turn off if you mult the source to your mixer too. |
| **Speed knob** | smooth / semitone / ratios |
| **Motor** | instant / fast / medium / slow |
| **Outs 5-8** | loop ramp / loop trigger |

### System page

PSRAM size and recording time per track, **audio CPU** (now and peak), and
the **boot target**: turn the right encoder and press Z to restart into it.

### Building

```
cd software && pio run -e T41 -e T41_audio -e T41_TAPE
```

Flash the combined `o_C-phazerville-….hex` it writes into `software/`. Never
flash a single slot's hex on its own: without slot 0 the module shows a blank
screen.

Engine tests that run on a computer:

```
cd software/test/tape
c++ -std=c++17 -fsanitize=undefined tape_engine_test.cpp -o t && ./t
c++ -std=c++17 -I. -DTAPE_HOST_TEST tape_files_test.cpp -o f && ./f
```
