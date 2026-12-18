---
layout: default
---
# Tape

_Tape_ is a four-track stereo tape looper for the O.R.N.8 (Teensy 4.1). It's
built for real time live looping: record time synced loops on the fly,
layer them, bend them with the tape speed and mess them up a bit.

Tape is its own firmware. It lives in the multiboot image next to
Phazerville, in the slot the boot menu calls **X: Tape Looper**.

- Four stereo tracks, about **35 seconds each** with 32 MB of PSRAM.
- **Immediate**: triggers start and stop recording the instant they fire, and
  every track is exactly as long as you recorded it.
- Follows **MIDI clock** when you want it: the track buttons can land on the beat or bar, with
  loops a whole number of bars long.
- **Varispeed** with a motor that has some weight to it, reverse and tape stops.
  Recording follows the speed, as on real tape.
- **Undo / redo** of the last overdub, new loop or clear.
- Tape character: wow, flutter, drive, tone, hiss, dropouts, overdub feedback,
  generation loss, and a **bit / sample-rate crusher** (from Phazerville's
  Glitch). Per-track **Scramble** and **Stutter**.
- Each track has **its own speed** and direction, riding on the global motor.
- Phazerville-style **CV boxes**: any value can take any of the 8 CV inputs,
  with its own amount, so one input can drive many things. Eight CV outs;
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
| **A / B / X / Y** | Mute / unmute track A-D. |
| **Hold A / B / X / Y** | On that track: **record** → close the loop and **play** → **overdub** → play … The level knob follows it. It acts half a second after you press, so for tight timing use TR1-4 or Quantize (hold a moment before the beat). |
| **Z** (tap) | Tape stop / start (as in Breaks). |
| **Z** held + **A/B/X/Y** | **Clear** that track (undo brings it back). |
| **Left encoder** | Tape speed. |
| **Left push** | Reverse. By default it **stays in time**: push again and you're back where the loop would have been (see Reverse). |
| **Left hold** | **Undo** the last overdub, new loop or clear. Again to **redo**. |
| **Z** held + **left push** | Speed back to 1×, forwards. |
| **Right encoder** | Level of the selected track. |
| **Right push** | Open the **menu** (at the page you were last on). |
| **Z** held + **right push** | Phazerville's app menu (Setup / About: calibration etc.). |
| **TR1-4** | Each trigger does what holding its track's button does (record / overdub / play), **immediately** (Settings › Trig timing). |

### The menu

```
TR A  FX  CV  SD  SET  SYS        pages (the current one inverted)
```

| Control | In the menu |
| --- | --- |
| **A / B** | Previous / next page. |
| **X / Y** | Previous / next track (shown in the first tab, `TR A`). |
| **Left encoder** | Move the cursor. |
| **Right encoder** | Change the value under the cursor. |
| **Right push** | On a CV box: edit its amount (see CV). |
| **Left push**, or **right hold** | Back to the deck. |
| **Z** | Stop / start, as on the deck. **Left hold** still undoes. |

Recording, muting and Z + track to clear are on the deck (the track buttons
page and pick tracks in the menu); TR1-4 record from anywhere.

### The deck

```
PLAY 120.0  3.2   [meter]     state, tempo (or loop length), bar.beat, input level
   (reel)  x0.50  (reel)      speed, when it isn't 1x
        ---[head]---          the head lights up while recording
A> ▓▓░  B. ░░░  X* ░░░  Y- ▓  tracks: state and loop position
```

Pages: **TR** track, **FX** tape effects, **CV** inputs overview, **SD** tapes on
the card, **SET** settings, **SYS** system.

Track states: `.` empty, `R` recording, `r` recording on to the end of the
loop, `>` playing (`<` in reverse), `O` overdubbing, `-` muted, `*` waiting
for the beat/bar.

The reels turn with the motor. The tape winds from left to right as the loop
goes round, and a nearly empty reel spins faster than a full one.

### Timing

By default Tape is immediate: the **triggers** act the instant they fire,
and every loop is **its own length**, exactly as long as you recorded it.

**With a clock**: MIDI clock (DIN, USB, or a USB host device: Settings ›
Clock in), or a **pulse clock** on a CV input (Settings › Pulse in, with
Settings › Pulse PPQN pulses a beat). A pulse clock replaces MIDI clock's
ticks; MIDI Start and Stop still drive the tape. Everything below works the
same with either:

- Holding a **track button** acts on the next **beat, bar, 2 bars or 4 bars** (Settings ›
  Quantize; *off* makes it immediate too). A blinking `*` means a track is
  waiting. Set **Trig timing** to *quantized* to make the triggers wait as well.
- A hold that registers up to **150 ms after** the downbeat still counts as on
  it (it registers half a second after the button goes down).
  Tape keeps a short buffer of the input, so the start of the take isn't lost.
- Loops are whole beats/bars long and stay locked to the clock.
- **MIDI Start** sends every playing loop back (see Reset below) and plays
  from the downbeat, the motor already at speed; **Stop** stops the tape
  (Settings › MIDI start: *follow* or *ignore*). The motor's spin-up and
  slow-down still apply to play and stop from the module.
- If the clock stops for 2 seconds, Tape carries on in free timing. Loops
  stay locked through the pause: when a MIDI Start brings the clock back they
  start on the downbeat, in time, at the tempo the clock had. If the clock
  comes back without a Start, they carry on unlocked. A pulse clock has no
  Start, so its first pulse after a pause counts as the downbeat.

**Without clock** everything happens the moment you press. To have later
loops fit the first one, set **Loop length** to *fit 1st*: loops are then
rounded to whole multiples of the first loop (stop a little late and it's
trimmed; stop early and recording carries on to the end of the loop), and
with Quantize on, the track buttons wait for the first loop to come round.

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

### Reverse

By default reverse **stays in time** (Settings › Reverse: *in time*). The
tape keeps running forward underneath and only the playback head turns round:
you hear the loop backwards from the moment you pushed, and when you go
forward again the head glides back up to speed and drops (crossfaded) onto
where the loop would have been, in time with everything else. Clock sync,
quantise and the CV outs all carry on as normal while you're reversed. The
turn-round glides at the **Motor** setting's pace (*instant* flips straight
away).

Overdubs made while reversed go where you hear them, so they play backwards
when you go forward again, as on tape.

A track's own **Reverse** (Track page) works the same way.

*Free* reverse is the old behaviour: the whole tape runs backwards, and the
loops drift away from their timing.

### Track page

For the selected track (the last track button you held, or X / Y here):

- **Level**
- **Mute**: shows what you hear right now; turn to mute / unmute. Give it a
  CV box to mute from a gate (Settings › Mute CV): *gate* mutes while the CV
  is high (with a negative amount, high *un*mutes), *toggle* flips the mute
  on each trigger.
- **Speed**: this track's own speed (in the Speed knob's steps), times the
  global motor. Recording on this track follows it too.
- **Reverse**
- **Modifier**
  - *Scramble*: at each eighth of the loop, a chance (**Chance**) of playing a
    different eighth instead.
  - *Stutter*: repeat one section of the loop. **Window** sets how big:
    ½, ¼, ⅛, 1/16, 1/32 or 1/64 of the loop. **Position** chooses which
    section (e.g. 5 of 16), or *auto* to grab the one playing when you switch
    Stutter on. Give Position a CV box to scrub through the sections.

Modifiers change only what you *hear*. The tape underneath keeps moving
normally, so overdubs, sync and quantise aren't affected, and turning a
modifier off drops you straight back in time. Jumps are crossfaded.

### Tape FX page

| | |
| --- | --- |
| **Speed** | The global tape speed (the same as the deck's left encoder), here so it has a CV box. |
| **Wow** | Slow, wandering pitch wobble. Gentle at the bottom of its range, seasick at the top (up to ±5%). |
| **Flutter** | Fast pitch wobble (up to ±1.5%). |
| **Drive** | Warm saturation on the tape's output. |
| **Darkness** | Darkens the tape, down to a tired-cassette ~1.2 kHz. |
| **Hiss** | Tape hiss, only while there's tape playing. |
| **Dropouts** | Now and then the tape loses the head for a moment. |
| **Feedback** | How much of the old layer an overdub keeps (100% = sound-on-sound, lower = layers fade away). |
| **Fade** | Each overdub pass dulls the older layers a little. |
| **Bits** | Bit crusher, down to 1-bit. The steps are spread across the loop's own level, so it never vanishes, and it's level-matched so it never gets louder than the loop. |
| **Rate** | Sample-rate reduction: holds each sample for up to 16 samples. Sweeps smoothly. |
| **LFO rate** | 1/16 … 8 bars, for the LFO (see CV). |
| **LFO shape** | sine, triangle, saw up, saw down, square, random. |

Stacked overdubs saturate softly instead of clipping.

### Tapes page (SD card)

It works like the Breaks projects page:

- **+ Save new tape**, then **Z**: name it. The left encoder moves along the
  name, the right encoder changes the letter, **Z** saves, **left push**
  cancels. A name that's taken asks first.
- On a tape, **Z twice** loads it. It **replaces** the current loops; undo
  can't bring them back.
- On a tape, **hold Z twice** saves the current loops over it (tracks that
  are empty now lose their old loop).
- Saving and loading happen in the background; the loops keep playing while
  saving.

The tape you loaded or saved last is marked with \*. A tape is a folder,
`/TAPE/<name>`, with `A.WAV`-`D.WAV` (48 kHz 16-bit stereo) plus `SESSION.TXT`
(levels, modifiers, mutes). Tapes saved before they had names (`T001`,
`T002`…) are listed by their folder's name and load as before.

- **Import:** put 16-bit WAVs named `A.WAV`-`D.WAV` in a new folder in
  `/TAPE`. Mono is fine. Anything longer than a track is cut short, and a
  different sample rate just plays at a different speed.

Settings, the CV boxes and the Track/Tape FX values are remembered on the card
(`/TAPE/SETTINGS.TXT`), saved a few seconds after you change something.

### CV

Nothing is modulated until you set it up. Every value that can be modulated
has a **CV box** at the end of its row, as in Phazerville:

```
Wow       [=====     ]  3|      CV3 assigned; the line is what's coming in
Darkness  [==        ]          no CV (the box only shows when the cursor is on it)
```

- Turn the left encoder past a value onto its box, and pick the input (1-8,
  or none) with the right encoder.
- **Right push** on the box opens its **amount**, shown inverted in the top
  bar while you edit it (e.g. `CV3  +150%`): **-500% to +500%**, finer near
  zero. Negative turns the CV upside down. Push again (or move the cursor)
  to close it.
- The little line next to the number shows the modulation coming in right
  now (after the amount): up for positive, down for negative.
- After CV8 the input list has the **LFO** (**L** in the box). It's synced:
  to the clock's beats, or without a clock a bar is one master loop (with no
  loops yet it runs at 120 bpm), so a 1-bar LFO starts with the loop. It
  swings -5 … +5 V; its rate and shape are the last rows of the FX page.
- Each box picks its own input, so one CV can drive any number of values,
  each by its own amount.

What a CV does at 100%:

| Value | |
| --- | --- |
| **Speed** (FX page) | Global tape speed, **1 V/octave** (+1 V = double speed). |
| **Wow … Rate** | Adds to the control (5 V = all the way). |
| **Level** (Track) | ±20% per volt. |
| **Speed** (Track) | That track's speed, 1 V/octave. |
| **Position** (Track, Stutter) | Scrubs through the sections: 5 V moves through the whole loop. |
| **Chance** (Track, Scramble) | 5 V = 100%. |
| **Mute** (Track) | A gate: high above 1 V, low below 0.5 V (Settings › Mute CV). |

The **CV** page is an overview: each input's voltage, and what it's driving
(the first value, plus how many more).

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
| **Pulse in** | off, or CV1-8: follow a pulse clock (rising edges above 1 V) instead of MIDI clock |
| **Pulse PPQN** | 1, 2, 4, 8 or 24 pulses a beat |
| **MIDI start** | follow (Start/Stop drive the tape) or ignore |
| **Monitor in** | Pass the input through to the output. Turn off if you mult the source to your mixer too. |
| **Speed knob** | smooth / semitone / ratios |
| **Motor** | instant / fast / medium / slow |
| **Outs 5-8** | loop ramp / loop trigger |
| **Loop length** | own (each loop as long as you recorded it) / fit 1st (rounded to the first loop, without clock) |
| **Trig timing** | immediate / quantized (TR1-4 wait for the beat or bar like the track buttons) |
| **Reset in** | off / CV1-8: a rising edge (above 1 V) resets every loop |
| **Reset to** | top / as played (see Reset) |
| **Restart** | off / 1 / 2 / 4 / 8 bars: with MIDI clock, reset every loop on that bar line |
| **Reverse** | in time (the loops stay in time) / free (the tape runs backwards) |
| **Mute CV** | gate (muted while high) / toggle (each trigger flips the mute) |

### Reset: back in line with your other gear

Speed changes and own-length loops drift away from whatever else is
playing. A **reset** brings every playing loop back at once, with a short
crossfade:

- from a **CV input** (Settings › Reset in): patch a sequencer's reset or a
  bar clock;
- **every N bars** of MIDI clock (Settings › Restart), so you can bend the
  speed as much as you like and it snaps back to the top every N bars;
- on **MIDI Start**.

**Reset to** decides where the loops go:

- **top**: every loop back to its own start;
- **as played**: the first loop you recorded goes back to its start, and the
  others to where they were when it was there, keeping the offsets you
  played them with. (Loops of different lengths drift apart again, as they
  always do.)

### System page

PSRAM size and recording time per track, **audio CPU** (now and peak), and
the **boot target**: turn the right encoder and press Z to restart into it.

### Building

```
cd software && pio run -e T41 -e T41_audio -e T41_TAPE -e T41_BREAKS
```

(With `-e T41_BREAKS` last, the image also carries Breaks in slot 3; leave
it off for Phazerville and Tape only.) Flash the combined `o_C-phazerville-….hex` it writes into `software/`. Never
flash a single slot's hex on its own: without slot 0 the module shows a blank
screen.

Engine tests that run on a computer:

```
cd software/test/tape
c++ -std=c++17 -fsanitize=undefined tape_engine_test.cpp -o t && ./t
c++ -std=c++17 -I. -DTAPE_HOST_TEST tape_files_test.cpp -o f && ./f
```

Code shared with Breaks (the MIDI clock follower, MIDI input, CV boxes, menu
tabs, CV page, System page, LFO and name editor) is in `software/src/standalone/`. A change
there changes both apps, so build and test both.
