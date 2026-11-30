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
- **Immediate**: triggers start and stop recording the instant they fire, and
  every track is exactly as long as you recorded it.
- Follows **MIDI clock** when you want it: Z can land on the beat or bar, with
  loops a whole number of bars long.
- **Varispeed** with a motor that has some weight to it, reverse and tape stops.
  Recording follows the speed, as on real tape.
- **Undo / redo** of the last overdub, new loop or clear.
- Tape character: wow, flutter, drive, tone, hiss, dropouts, overdub feedback,
  generation loss, and a **bit / sample-rate crusher** (from Phazerville's
  Glitch). Per-track **Scramble** and **Stutter**.
- Each track has **its own speed** and direction, riding on the global motor.
- Eight CV ins, **each assignable** to any of 28 destinations; eight CV outs;
  four trigger inputs.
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
| **Right push** | Next page: Deck → Track → Tape FX → CV In → Tapes → Settings → System. |
| **Right hold** | Straight back to the Deck from any page. Hold again on the Deck to return to the page you were on. |
| **Z** held + **right push** | Phazerville's app menu (Setup / About: calibration etc.). |
| **TR1-4** | Each trigger does what Z does, for its own track, **immediately** (Settings › Trig timing). |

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
loop, `>` playing (`<` in reverse), `O` overdubbing, `-` muted, `*` waiting
for the beat/bar.

The reels turn with the motor. The tape winds from left to right as the loop
goes round, and a nearly empty reel spins faster than a full one.

### Timing

By default Tape is immediate: the **triggers** act the instant they fire,
and every loop is **its own length**, exactly as long as you recorded it.

**With MIDI clock** (DIN, USB, or a USB host device: choose in Settings):

- **Z** acts on the next **beat, bar, 2 bars or 4 bars** (Settings ›
  Quantize; *off* makes it immediate too). A blinking `*` means a track is
  waiting. Set **Trig timing** to *quantized* to make the triggers wait as well.
- Press up to **150 ms after** the downbeat and it still counts as on it.
  Tape keeps a short buffer of the input, so the start of the take isn't lost.
- Loops are whole beats/bars long and stay locked to the clock.
- **MIDI Start** sends playing loops back to the top; **Stop** stops the tape
  (Settings › MIDI start: *follow* or *ignore*).
- If the clock stops for 2 seconds, Tape carries on in free timing.

**Without clock** everything happens the moment you press. To have later
loops fit the first one, set **Loop length** to *fit 1st*: loops are then
rounded to whole multiples of the first loop (stop a little late and it's
trimmed; stop early and recording carries on to the end of the loop), and
with Quantize on, Z waits for the first loop to come round.

### Speed

All four tracks run off one motor, like a multitrack tape machine. Each
track also has its own **Speed** and **Reverse** (Track page) which multiply
with the motor: set B to ½ and it plays at half the speed of the others, and
the left encoder still bends all of them together.

- **Speed knob** (Settings): *smooth* (0.01 steps), *semitone*, or *ratios*
  (¼, ½, ⅔, ¾, 1, 4/3, 3/2, 2).
- **Motor** (Settings): *instant*, *fast*, *medium* or *slow*, which is how long
  the tape takes to reach a new speed, stop, or reverse.
- **Recording follows the speed:** record at ½ and play back at 1× for an
  octave up.
- Clock-synced loops drift while you're off 1×, and snap back in time (with
  a short crossfade) when you return to exactly 1×.

### Track page

For the selected track (pick it with A/B/X/Y):

- **Level**
- **Speed**: this track's own speed (in the Speed knob's steps), times the
  global motor. Recording on this track follows it too.
- **Reverse**
- **Modifier**
  - *Scramble*: at each eighth of the loop, a chance (**Chance**) of playing a
    different eighth instead.
  - *Stutter*: repeat one section of the loop. **Window** sets how big:
    ½, ¼, ⅛, 1/16, 1/32 or 1/64 of the loop. **Position** chooses which
    section (e.g. 5 of 16), or *auto* to grab the one playing when you switch
    Stutter on. Put a CV on *Stutter A-D* to scrub through the sections.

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
| **Bits** | Bit crusher: throws away up to 15 of the 16 bits. |
| **Rate** | Sample-rate reduction: holds each sample for up to 16 samples. Sweeps smoothly. |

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

Settings, the CV assignments and the Track/Tape FX values are remembered on the card
(`/TAPE/SETTINGS.TXT`), saved a few seconds after you change something.

### CV

On the **CV In** page each of the 8 inputs can be pointed at any of these
(left encoder picks the input, right encoder the destination; the bar on the
right shows what's coming in). Several inputs can share a destination: they
add up.

| Destination | |
| --- | --- |
| **Speed** | Global tape speed, **1 V/octave** (+1 V = double speed). |
| **Wow … Rate** | Adds to that Tape FX control (5 V = full). |
| **Level A-D** | Track level, ±20% per volt. |
| **Speed A-D** | That track's speed, 1 V/octave. |
| **Stutter A-D** | Scrubs the stutter section: 5 V moves through the whole loop. |
| **Chance A-D** | Scramble chance (5 V = 100%). |

Defaults: CV 1 Speed, CV 2 Wow, CV 3 Tone, CV 4 Drive, CV 5-8 Level A-D.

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
| **Loop length** | own (each loop as long as you recorded it) / fit 1st (rounded to the first loop, without clock) |
| **Trig timing** | immediate / quantized (TR1-4 wait for the beat or bar like Z) |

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
