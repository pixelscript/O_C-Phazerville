---
layout: default
---
# Breaks

_Breaks_ is a breakbeat sampler for the O.R.N.8 (Teensy 4.1). Load breaks from
the SD card, and it plays them in time with your clock, stretched without
changing pitch, chopped up and rearranged as you turn the Shuffle knob.

Breaks is its own firmware. It lives in the multiboot image next to
Phazerville and Tape, in the slot the boot menu calls **Y: Breaks**.

- **Four sample slots** (A B X Y) sharing the PSRAM: each takes just what its
  sample needs. With 16 MB that's about **80 seconds of stereo** in all (or
  about **135 seconds** with samples loaded as mono). Play one at a time,
  switching on the next bar (or beat, or at once), or **layer** them, each
  muted and unmuted on the bar and looping its own length.
- **Time matching**: each break is stretched to the tempo with Capicola's
  keyframe time stretcher, so it keeps its pitch. Or repitch it like a
  sampler, the jungle way.
- **Tempo** from MIDI clock, a pulse clock on a gate input, the time between
  loop triggers, or a set BPM.
- **Loop trigger**: each trigger restarts the loop, and the time between two
  triggers sets the loop length.
- **Shuffle** cuts the break into slices on the beat grid and rearranges them,
  or slides the loop window through the sample.
- Beat effects: **beat repeat**, **slice reverse**, **DJ filter**, **bit crush**,
  **compressor**, and an output limiter.
- Phazerville-style **CV boxes**, eight CV outs (loop / slice / beat / bar
  triggers and more), and four gate inputs with selectable jobs.

### Getting in and out

- **Into Breaks:** hold **Z** while powering on, press **Y**. Keep holding Z as
  you press Y to make Breaks the firmware the module always starts in.
- **Back to Phazerville or Tape:** on the **System** page, turn the right
  encoder to the one you want and press **Z**. Or power on holding Z and pick
  another slot.
- The **HW debug** screen that used to be on Y: hold **X and Y** together in
  the boot menu.

Breaks reads Phazerville's calibration and never changes Phazerville's
settings or presets. Its own settings live on the SD card in
`/BREAKS/SETTINGS.TXT`, which also remembers which file each slot had, so the
slots load again when you power on.

At power-on Breaks loads the last session but **waits** (the header shows
*WAIT*). It starts on the first of: MIDI Start, a MIDI or pulse clock tick, a
loop trigger, or a tap on **Z**. If your sequencer sends clock while it's
stopped, Breaks will start as soon as it hears it.

### Samples

Put WAV files anywhere under `/BREAKS/` on the SD card. Folders are just for
browsing, so organise them as you like, by tempo for instance:

```
/BREAKS/90/think 98bpm.wav
/BREAKS/170/amen_170.wav
/BREAKS/170/apache 172.5 bpm.wav
```

The **file name gives the tempo**: a number followed by `bpm`, or else the last
number between 50 and 250 in the name. Files **don't need trimming**: Breaks
plays the whole bars that fit at that tempo and treats anything past them (a
ring-out, a stray half beat) as a **tail** that never plays. **Settings › Trim
to** picks whole bars (of Settings › Beats/bar) or whole beats. A file within
a tenth of a beat of whole beats is taken as exactly that long, so a tempo
rounded in the name doesn't matter. The beat ticks under the waveform stop
where the loop ends.

With no tempo in the name, Breaks takes the whole length to be 1, 2, 4 … 64
beats, whichever gives a tempo nearest 120.

WAV: 16, 24 or 32-bit PCM, or 32-bit float, mono or stereo, any sample rate.
Breaks are **normalised** as they load (Settings › Normalise).

**Memory.** The four slots share the PSRAM. A sample takes 2 bytes a frame
per channel, plus its keyframes for the stretcher (about another 0.75 bytes a
frame on drums). Mono files stay mono, and **Settings › Load as: mono** folds
stereo files to mono as they load, for about half the room; a mono slot plays
on both outputs. A sample that won't fit isn't cut short: the load is refused
with how much room is left (*Full: 12.3s free*), and the slot stays empty.
Loading over a slot, or emptying it (Z + slot), frees its memory first.

### Controls

| Control | Action |
| --- | --- |
| **A / B / X / Y** | Play that slot (from the next bar: Settings › Switch). In **layer** mode: mute / unmute it, on the same timing. |
| **Hold A / B / X / Y** | Browse the SD card for a sample for that slot. |
| **Z** held + **A/B/X/Y** | Empty that slot. |
| **Left encoder** | **Shuffle** (you can turn it while holding a repeat). |
| **Right encoder** | **Volume** (the same side as Tape's level). |
| **Left push** (hold) | **Beat repeat** while held. |
| **Z** held + **left push** | **Reroll**: a new shuffle. |
| **Z** (tap) | Stop / start (as in Tape). The loop trigger and MIDI Start bring it back to the top. |
| **Right push** | Open the **menu** (at the page you were last on). |
| **Z** held + **right push** | Phazerville's app menu (Setup / About: calibration etc.). |

### The main page

The top line shows the four slots (playing ones inverted, one about to change
blinking, `.` for empty; in layer mode the one the screen follows is
underlined), the **tempo** and where it comes from (**M**
MIDI, **C** pulse clock, **T** loop trigger, **I** internal), and the
**bar.beat** of the loop.

Below is the **waveform** of the playing sample (in layer mode, the slot you
last pressed) with the **playhead**. The
ticks under it are beats (taller on each bar), and the line under those is
the **loop window**.

At the bottom: **S**huffle (**W** in window mode), **V**olume, and the sample's
name, or **RPT** / **REV** while a beat repeats or a slice plays backwards. A
small block at the far right means the output limiter is working.

### The menu

**A / B** step through the pages, **X / Y** pick the slot the SD page loads
into. **Left push** goes back to the main page.

Pages: **FX**, **CV**, **SD**, **PRJ** (projects), **SET** (settings), **SYS** (system). On the FX
page the left encoder moves the cursor and the right encoder changes the value
under it; on the SD page either encoder scrolls.

### Timing

**Tempo** (Settings › Tempo, normally *auto*) comes from the first of these
that is running:

1. **MIDI clock** (Settings › Clock in picks the port: DIN, USB device, USB
   host or any). MIDI Start brings the loop back to the top and plays from the
   downbeat, and Start / Stop run the transport (Settings › MIDI start). The
   tempo holds while the clock is stopped, so after a Start the loop is on
   the beat at once.
2. A **pulse clock** on a gate input given the *clock* job (Settings › TR1-4;
   TR2 by default). Settings › Clock PPQN says how many pulses make a beat.
3. The **loop trigger** (TR1 by default), when no clock is running: the time
   between two triggers is the loop's length, which sets the tempo.
4. **Internal**: Settings › BPM, or the sample's own tempo.

**The loop trigger** always restarts the loop. While a clock gives the tempo,
the time between two triggers **sets the loop length**, rounded to ¼, ½, 1, 2,
4 … 64 beats. Without a trigger, the loop is Settings › Length long (the whole
sample by default). Changing Length forgets the triggers' length.

After a stop (MIDI Stop, Z, or the clock pausing) the first trigger only
restarts the loop: the length and tempo the triggers set before stay until the
next trigger measures a full loop.

### Projects

The **PRJ** page saves the whole session under a name: the four slots'
samples, their levels and which are on, layer mode, the FX, shuffle, tempo
and sync settings, and the CV assignments. Projects are kept in
`/BREAKS/PROJECTS` as text files (the SD page doesn't list that folder).

- **+ Save new project**, then **Z**: name it. The left encoder moves along the
  name, the right encoder changes the letter, **Z** saves, **left push**
  cancels. A name that's taken asks first.
- On a project, **Z** twice loads it. Samples that are already in the same
  slot keep playing; the rest load in.
- On a project, **hold Z** twice saves the current session over it.

The project you loaded or saved last is marked with \*.

### Layers

**Settings › Slots: layer** plays the slots together. Every loaded slot starts
playing; **A / B / X / Y** then mute and unmute them, waiting for the next bar
(or beat, or at once: Settings › Switch). Each has a **Level** on the FX page,
with a CV box. A slot you load in layer mode joins in.

Each layer keeps **its own length**:

- With **Length** on *whole* and no loop trigger, each layer loops its own
  sample: a 1-bar loop comes round four times under a 4-bar break.
- With a loop trigger, or a set Length, that length is a **cycle** every layer
  restarts on. A longer layer plays its first part (or, in window mode, the
  part Shuffle picks); a shorter one loops inside it.

Shuffle, Repeat, Reverse and the effects are shared. Repeats and reverses fall
on the same beats in every layer, so they chop together. Back in *switch*
mode, the slot you last pressed plays on its own.

The audio CPU on the System page is worth a look with four layers stretching.

### Shuffle

The sample is cut into **slices** (Settings › Slice: 1/4, 1/8 or 1/16 notes).

- **Slices mode**: Shuffle is the chance each slice is swapped for another
  slice of the sample. Turning it up adds swaps and keeps the ones you had.
  With Settings › Reroll on *each loop* the pattern changes every time round;
  on *fixed* it stays until you reroll (Z + left push).
- **Window mode** (Settings › Shuffle): Shuffle moves the loop window through
  the sample, a beat at a time. Use it with a loop shorter than the sample (a
  trigger length, or Settings › Length) to pick which part of the break loops.

Each slice starts exactly on its beat: a new grain fades in a millisecond
early so the hit lands on time.

### FX page

| Row | What it does |
| --- | --- |
| **Volume** | Output level. |
| **Shuffle** | As the left encoder. |
| **Repeat** | Chance that a beat **repeats** its first part. |
| **Rpt size** | What repeats: 1/8, 1/16, 1/32 or 1/64 note. Also the size for the left push and the repeat gate. Its CV box moves it up or down (5 V × 100 % = the whole range); a new size takes over at the next repeat, so a held repeat can sweep from 1/8 down to 1/64. |
| **Reverse** | Chance that a slice plays **backwards**. |
| **Filter** | DJ filter: left of centre is low pass, right is high pass. |
| **Bits** | Bit crush, down to 3 bits. |
| **Rate** | Sample-rate reduction. |
| **Comp** | Compressor: more is a lower threshold (4:1, auto make-up, stereo-linked). |
| **Slot** | The slot playing (layer mode: the one the screen follows). Its CV box picks a slot by voltage (0-5 V: A … Y). |
| **Level A … Y** | Each slot's level, mostly for layer mode. |
| **LFO rate** | The LFO's cycle: 1/16 note to 8 bars. |
| **LFO shape** | sine, triangle, saw up, saw down, square, random (a new value each cycle). |

A held repeat (left push, or a gate) starts on the next repeat-size boundary
and repeats from there until you let go; then the loop carries on where it
would have been.

### CV

Each FX row has a **CV box**, as in Phazerville: move the cursor right onto
it, turn the right encoder to pick an input (CV1-8), and **right push** to set
its amount (-500 … +500 %) in the header. 5 V × 100 % is the whole range of
the value. The **CV** page shows what each input is doing.

After CV8 the source list has the **LFO** (**L** in the box). It's synced
to the loop: it restarts with the loop trigger and follows the clock, so a
1-bar LFO always starts on the downbeat. It swings -5 … +5 V, so at 100 % it
sweeps a value's whole range both ways. Rate and shape are the last two rows
of the FX page. Point it at **Rpt size** for repeats that tighten and loosen
on their own, or at Filter, Shuffle or a slot's level.

**Gate inputs** TR1-4 each have a job (Settings › TR1-4): *loop trig*,
*clock*, *repeat* (while high), *next slot*, *rand slot*, or *off*. Defaults:
TR1 loop trigger, TR2 clock, TR3 repeat, TR4 next slot.

**CV outs:**

| Out | Signal |
| --- | --- |
| 1 | Loop start trigger (of the slot followed) |
| 2 | Slice trigger |
| 3 | Beat trigger |
| 4 | Bar trigger |
| 5 | Loop ramp, 0-5 V |
| 6 | Output envelope, 0-5 V |
| 7 | Repeat gate |
| 8 | Slot playing, or followed in layer mode (A 0 V … Y 3 V) |

### Stretching

**Settings › Stretch** picks how a break meets the tempo:

- **stretch** (the default) keeps its pitch. This is the keyframe time
  stretcher from Hermetic Modular's **Capicola** (by Matthew Nielsen): it
  finds the peaks and valleys of the sample when it loads, then plays grains
  of it that follow the tempo, each grain spanning a number of those peaks.
  Busy material gets short grains, sparse material long ones, so drums stay
  tight. **Settings › Grain** sets that number: lower is tighter and grainier,
  higher is smoother.
- **repitch** speeds the sample up or down like a turntable.

### Settings page

| Setting | Options |
| --- | --- |
| Slots | switch (one plays), layer (any play together) |
| Clock in | MIDI port to follow: any, DIN, USB dev, USB host |
| Tempo | auto, MIDI, clock, trigger, internal |
| BPM | The internal tempo, or *sample* (the sample's own) |
| MIDI start | *follow*: Start / Stop run the transport; *ignore* |
| Beats/bar | 1-16 |
| Length | Loop length without triggers: whole sample, or ¼ … 64 beats |
| Slice | 1/4, 1/8, 1/16 |
| Shuffle | slices, window |
| Reroll | each loop, fixed |
| Switch | Slot changes on the next bar, next beat, or instantly |
| Stretch | stretch, repitch |
| Grain | 8-256 keyframes |
| Normalise | Level breaks as they load (from the next load) |
| Load as | stereo, or mono: stereo files folded to mono, half the memory (from the next load) |
| Trim to | bars or beats: what a file with a tail loops (from the next load) |
| Clock PPQN | Pulses per beat on the clock input: 1, 2, 4, 8, 24 |
| TR1-4 | The job of each gate input |

### System page

PSRAM size and the room left for samples (seconds of 44.1 kHz stereo / mono),
**audio CPU** (now and peak), and the **boot target**: turn the right encoder and press Z to restart into it.

### Building

```
cd software && pio run -e T41 -e T41_audio -e T41_TAPE -e T41_BREAKS
```

Build all four: the last one writes the combined `o_C-phazerville-….hex`, with
all four slots, into `software/`. Flash that. Never flash a single slot's hex
on its own: without slot 0 the module shows a blank screen.

Tests that run on a computer:

```
cd software/test/breaks
g++ -O2 -std=c++17 -Wall -o /tmp/bet break_engine_test.cpp && /tmp/bet
g++ -O2 -std=c++17 -Wall -I. -o /tmp/bft break_files_test.cpp && /tmp/bft
```

Code shared with Tape (the MIDI clock follower, MIDI input, CV boxes, menu
tabs, CV page, System page, LFO and name editor) is in `software/src/standalone/`. A change
there changes both apps, so build and test both.

### Licence

The time stretcher (`software/src/breaks/BreakStretch.h`) is a port of
Capicola's engine and is under the **GNU AGPL v3**, as Capicola is. The rest
of Breaks is MIT, like Tape.
