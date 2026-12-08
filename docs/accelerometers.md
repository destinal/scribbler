# Accelerometers and resonances in scribbler

scribbler emulates 3D printers: the Linux board and every controller chip, running the maker's
firmware unmodified. This page covers the accelerometers. It explains:

- what the emulated sensors measure;
- how close that is to a real printer;
- how to give the model your own printer's resonances;
- how to compare input shapers on an emulated printer.

Status as of 2026-12-07 (after release 0.1.20). The project is early, and this page says what was
tested and what wasn't.

## Contents

- [Which printers, which sensors](#which-printers-which-sensors)
- [What the sensors measure: the resonance model](#what-the-sensors-measure-the-resonance-model)
- [Defaults and opt-in settings](#defaults-and-opt-in-settings)
- [What has been checked](#what-has-been-checked)
- [In the GUI](#in-the-gui)
- [Making a profile from a real printer](#making-a-profile-from-a-real-printer)
- [Testing input shapers](#testing-input-shapers)
- [Timing between chips](#timing-between-chips)
- [Known limits and open questions](#known-limits-and-open-questions)
- [Where it lives in the code](#where-it-lives-in-the-code)
- [Helping](#helping)

## Which printers, which sensors

The accelerometer chip is emulated at register level. The printer's own firmware talks to it over
SPI exactly as on the real board. Klipper's `ACCELEROMETER_QUERY`, `TEST_RESONANCES`,
`SHAPER_CALIBRATE` and the makers' own self-checks (Creality's input-shaping step) all run unchanged.

Three sensors are modelled: the ADXL345, the LIS2DW12 and the LSM6DSO. Some printers have one that
is not:

- the ADXL345 on the Nebula Pad itself (Ender-3 V3 KE, Ender-3 V3 SE, the CR-10 SE's second one).
  It hangs on the pad's own SPI, which is not emulated.
- the SV08's ADXL345, on a hardware SPI bus of its tool head's chip, which is not emulated either.
- the SC7A20 that a U1 tool head may carry in place of an LIS2DW12.

In the last column, **emulated** means the chips ran the maker's own firmware, and **simulated**
means our model of that firmware ran instead (docs/fidelity.md). "Not checked" means no such run
has been recorded.

| Printer | Sensor(s) | Where | Seen in the emulator |
|---|---|---|---|
| Ender-3 V3 KE | ADXL345, not modelled | on the Nebula Pad itself (Klipper's process on the pad, the pad's SPI) | none: Klipper stops at "Invalid adxl345 id", emulated and simulated (2026-12-04) |
| CR-10 SE | 2 x ADXL345, one modelled | `[adxl345 x]` on the tool head's chip; `[adxl345 y]` on the Nebula Pad, not modelled | X only. Emulated: the self-check's input shaping, mzv 47.2 and 53.6 Hz (2026-12-01). Simulated: `SHAPER_CALIBRATE AXIS=X`, mzv 53.6 Hz (2026-12-04) |
| Ender-3 V3 SE (SimpleAF) | ADXL345, not modelled | on the Nebula Pad itself, in Creality's configuration for this printer | not checked; what SimpleAF sets up for it was not looked at |
| K1 | ADXL345 | the nozzle board, on another chip than the motors | Emulated: the self-check's input shaping, ei 52.4 Hz, and a sweep with nothing set by hand, ei 52.2 Hz (2026-12-01). Simulated: not checked |
| K1 Max | ADXL345 | the nozzle board | Emulated: the self-check's input shaping, ei 52.6 Hz, and a sweep with nothing set by hand, ei 52.2 Hz (2026-12-01). Simulated: not checked |
| K1C | ADXL345 | the nozzle board | Emulated: the self-check's input shaping and `SHAPER_CALIBRATE` on both axes (2026-12-06, below); with SimpleAF (Kalico), `SHAPER_CALIBRATE AXIS=X` (2026-12-04). Simulated: `SHAPER_CALIBRATE AXIS=X`, ei 63.8 Hz (2026-12-03) |
| K1 SE | ADXL345 | the nozzle board | Emulated: the self-check's input shaping ended in "Move queue overflow" (2026-12-01), the K1C's fault before the fix of 2026-12-03; not run since. Simulated: not checked |
| K1C on the CFS-C line | ADXL345 | the nozzle board | Emulated: the self-check's input shaping, ei 53.4 Hz (2026-12-01). Simulated: not checked |
| Hi | 2 x LIS2DW12 | X on the tool head's chip, Y on the chip under the bed | Emulated: `ACCELEROMETER_QUERY` on both and Creality's INPUTSHAPER (2026-11-29); `SHAPER_CALIBRATE AXIS=X` (2026-12-04); the self-check's input shaping (2026-12-06, below). Simulated: INPUTSHAPER, zv 52.4 / mzv 44.0 Hz (2026-12-05) |
| Ender-3 V4 | 2 x LIS2DW12 | as on the Hi: X on the tool head's chip, Y on the chip under the bed | Emulated: the self-check's input shaping, zv 52.6 / 43.4 Hz (2026-12-01). Simulated: not offered for this printer |
| K2 | LIS2DW12 | the tool head's chip | Emulated: the self-check's input shaping (2026-11-29); INPUTSHAPER, zv 52.4 / 43.4 Hz (2026-12-05). Simulated: the same, zv 52.4 / 43.4 Hz (2026-12-05) |
| K2 Pro | LIS2DW12 | the tool head's chip | Emulated: the self-check's input shaping (2026-11-29); INPUTSHAPER, zv 52.4 / 43.4 Hz (2026-12-05). Simulated: the same (2026-12-05) |
| K3 | LSM6DSO | the tool head's chip; also used for its sensorless "knock" homing | Emulated: the self-check's input shaping (2026-12-02); knock homing (2026-12-06, below). Simulated: knock homing (2026-12-06); input shaping not checked |
| SPARKX i7 | 2 x LIS2DW12 | X on the tool head's chip, Y on the chip under the bed | Emulated: the self-check's input shaping (2026-11-30). Simulated: not offered for this printer |
| SPARKX i8 | 2 x LIS2DW12 | X on the tool head's chip, Y on the chip under the bed (the i7's board) | Emulated: the self-check's input shaping (2026-12-01). Simulated: not offered for this printer |
| SV08 | ADXL345, not modelled | the tool head's chip, on a hardware SPI bus | none: the emulator has no accelerometer for it |
| U1 | LIS2DW12 or SC7A20 in each tool head; only the first head's is in Snapmaker's configuration. The LIS2DW12 is modelled, the SC7A20 is not | the tool head's chip, its SPI1 | Emulated: `SHAPER_CALIBRATE`, mzv 53.6 / 44.2 Hz (2026-12-03), and the vibration step of Snapmaker's first-start calibration (2026-12-03). Simulated: `SHAPER_CALIBRATE`, the same (2026-12-05) |
| Creator 5 | LIS2DW12 | the eBoard on the carriage (an N32G455), its SPI1 | not checked |
| Creator 5 Pro | LIS2DW12 | the eBoard on the carriage (an N32G455), its SPI1 | On OpenCreator (Kalico). Emulated: `ACCELEROMETER_QUERY`, `SHAPER_CALIBRATE`, mzv 51.4 / 39.6 Hz (2026-12-04). Simulated: `SHAPER_CALIBRATE`, mzv 51.6 / 41.0 Hz (2026-12-04) |
| Creator 5 (OpenCreator from Scratch) | as the Creator 5 | as the Creator 5 | not checked |
| Creator 5 Pro (OpenCreator from Scratch) | as the Creator 5 Pro | as the Creator 5 Pro | not checked |

The Creator 5's sensor is the one OpenCreator's configuration names. FlashForge's own
configuration has its `[adxl345]` commented out; what FlashForge's firmware uses was not looked
at, and that firmware has not been run.

Not in the table: the K2 Plus, the mBox and the Ender-3 V3 Mega do not start yet (README,
Printers). Their sensors have not been looked at.

## What the sensors measure: the resonance model

An accelerometer only shows something useful if what it rides on moves like a real machine. The
emulator therefore models the machine's resonances and feeds the result into the sensor. The
model lives in `qemu/hw/arm/printer_boards.c` (`ResProfile`).

- **Modes.** Each mode is a mass on a spring, with a frequency, a damping ratio, how strongly
  each of the printer's axes drives it, and how it shows on the sensor's axes.
  - A `steps` mode hangs on the belts and follows the stepped position.
  - A `head` mode rings on the tool head and is driven by the belt modes' acceleration. So it
    couples into another axis without a steady cross-talk.
  - A grid of multipliers lets a mode change with where the head is on the bed.
  - Up to 8 modes.
- **Exact integration over the steps.** Between two motor steps the stepped position is constant,
  so the modes are solved in closed form over each stretch. No time-step error.
  - Each step is applied at the moment the motor driver made it, taken from a step history the
    chips share.
  - A sensor reading is the mean acceleration over its sample interval, as the chip's own
    filter makes it.
- **The sensor's own noise and offsets**, from the datasheets. For example, an ADXL345 at 3200
  samples/s has about 4 counts (16 mg) RMS of noise.
  - Each chip also gets a fixed zero-g offset per axis.
  - The noise generator is seeded from the printer's description, so a run repeats exactly.
  - The ADXL345's DATA_FORMAT register (range, full resolution) is honoured.
- **The K3's frame knock**, used for its sensorless homing, is modelled separately and is
  unchanged by the resonance model.

## Defaults and opt-in settings

Anything that makes the emulator less faithful is off unless you choose it, and it is shown among
the printer's tweaks when on.

| | Default | Opt-in |
|---|---|---|
| Modes | One per axis the sensor feels: 52 Hz in X, 43 Hz in Y (the Creator 5: 50 / 40), damping 0.07. These are **guesses**, not measurements of any printer. | Your own profile: `scribbler set ID resonance=FILE` (`resonance=model` goes back). Or the accelerometer part's `set.resonance` in a hardware description (host/core/parts/README.md). |
| Integration over the steps | Exact | - |
| Noise and offsets | The datasheets' | **Accelerometers without their noise (less faithful)**: `scribbler set ID accel_ideal=on` |

A shipped printer model gets a resonance profile only from measurements of a real printer of that
model, with the source named. **None has one yet.** Until then the defaults give realistic
behaviour, not your printer's numbers.

## What has been checked

All of this was on emulated printers, on 2026-12-06, with the printers' own firmware and Klipper.
What was seen before, printer by printer, is in the table under
[Which printers, which sensors](#which-printers-which-sensors).

- **K1C (ADXL345):**
  - Creality's own self-check passed, input shaping included (10 min 12 s).
  - `SHAPER_CALIBRATE`: Klipper's power spectra peak at **52.0 Hz in X and 42.9 Hz in Y**, where
    the model puts them. No "Move queue overflow".
  - Klipper recommends ei at 63.6 / 52.4 Hz, about 1.22 times the peaks. That is Klipper's own
    choice of shaper frequency, not a shift in the model.
- **Hi (two LIS2DW, each on its own chip):**
  - The self-check's input shaping ran: X through the tool head's sensor at 51.7 Hz (ZV 51.8),
    Y through the bed's at 42.9 Hz (MZV 43.8).
  - No "Move queue overflow" and no "Timer too close".
- **K3 (LSM6DSO):** knock homing found every knock in three G28 runs, at the same positions as
  before the model was added.
- **The fit tool:**
  - A test profile (48 Hz X, 43 Hz Y, 120 Hz in the head, with a position grid) was recovered
    from Klipper's raw `TEST_RESONANCES` data at **47.9 / 42.97 / 119.65 Hz**, with the grid at
    0.904 against 0.9.
  - Its self-test recovers known profiles within 0.12 % in frequency, 2.2 % in damping and 1.3 %
    in gain.
- **Input shaping works on the model:** on the K1C, with the shaper Klipper chose, the residual
  vibration after moves was **5.2 %** of what it was without shaping (601 against
  11520 µm²·s; two repeats, `tools/shaper-ab.py`).

**Not checked yet:** any comparison with a real printer's measurements. See
[Helping](#helping).

## In the GUI

The GUI has two kinds of window:

- **The launcher**: the main "scribbler" window, with the printer list and the chosen printer's
  Overview, Screen, Hardware, Settings, Files and Logs pages.
- **The printer window**: one per printer, opened with "Open screen". It has the Screen, Klipper,
  Serial console, Shell, adb, Files, USB, Tweaks and Chips tabs, and the Machine (3D) and Graphs
  panels.

Everything a real printer offers works there, because it is the printer's own software:

- **Run a calibration the way the printer's owner would:**
  - on the printer's own touchscreen (the printer window's **Screen** tab, or the launcher's
    **Screen** page), for example Creality's self-check with its input-shaping step;
  - by typing `SHAPER_CALIBRATE`, `TEST_RESONANCES AXIS=X` or `ACCELEROMETER_QUERY` into the
    Klipper command line (in the printer window's **Klipper** tab, or under the launcher's
    Screen page);
  - from Fluidd or Mainsail, through the **Web interface** link on the launcher's Overview.
- **Watch it happen**, in the printer window: the **Machine** (3D) panel follows the head through
  the test moves, and the speed graph in **Graphs** shows whether time had to slow while the
  chips worked.

The accelerometers' two settings are in the printer window's **Tweaks** tab, in the group
**Accelerometers** (shown only on printers that have one), and on the launcher's **Settings**
page, in "Faster, less faithful". Both take effect at the next start.

- **Resonance profile**: the line says which profile is in use, with its modes. **Choose a
  profile file…** reads and checks a JSON profile; a refused file shows the reason, and nothing
  changes. Then **Choose another…** or **Use model default**. **More** shows the modes (Hz,
  damping, where each rings, how it shows on the sensor, whether it changes over the bed) and the
  file's `sources`. scribbler keeps its own copy, with the file's name only: editing the file
  later changes nothing until you choose it again. The tag says *from the next start* while the
  change waits for a start, and *differs* once it is in use. Same as
  `scribbler set ID resonance=FILE` (`resonance=model` goes back).
- **Accelerometers without their noise (less faithful)**: a switch, off by default. On the
  launcher's Settings page it is one of the settings for special cases: click "Show the settings
  for special cases" to see it while it is off.

**The Vibration pane** (the vibration recorder, below) is not in any of the built-in layouts. Add
it with View › Views, or by right-clicking a tab bar or a pane's title; the first time, it docks
under Graphs. It can be pulled out as a separate window and is kept in saved layouts.
**Job › Record vibrations** opens it and starts recording.

- The top line: **Record** / **Stop**, where the file goes (the printer's folder,
  `vib/vib-TIME.csv`, unless **Change…** picks another), and while recording the printer's time
  recorded and the file's size.
- Live graphs over the last 1, 2, 10 or 60 seconds of the printer's time: the head's deviation
  from its stepped place (µm), the model's acceleration at the head (mm/s²), and each
  accelerometer's readings as the firmware took them (mm/s², noise and offsets included; only
  during a test). The moves are light bands; the gaps between them are the settling. Hovering
  shows the values at that moment.
- After **Stop**, the summary: the run's figures as tiles, the accelerometers' rates and noise,
  the moves in a table, **Show the files**, and **Summary of another recording…**.
- Closing the pane does not stop a recording. The status bar then says "Recording vibrations";
  a click on it opens the pane again. A recording started on the command line shows here too,
  and Stop works on it.

**Job › Compare input shapers (A/B)…** (also in the launcher's Printer menu) runs
`scribbler shaper-ab` (below) from a dialog: the golden printer, the variants, the repeats, the
moves, the copies' settings and the results folder. While it runs it shows each run and its step,
with **Stop after this run** and **Stop now**; it can be closed meanwhile (the status bar shows
that a comparison is running). The results: one sentence (for example "Klipper's calibration left 4.8 % of the
residual vibration of no shaping"), the table of figures as mean ± spread, the shapers Klipper
chose, and **Copy the table**. Copies a stopped comparison left behind are offered for deletion.
`--custom-cmd` and `--start-cmd` run a shell command, so they stay on the command line.

## Making a profile from a real printer

`tools/resonance-fit.py` fits the emulator's own model to Klipper's raw accelerometer data.

1. On the real printer, record raw data. Do it at one or more head positions, and for both axes:

       TEST_RESONANCES AXIS=X OUTPUT=raw_data
       TEST_RESONANCES AXIS=Y OUTPUT=raw_data

2. Fit, naming each run's axis and head position (X Y in mm):

       python3 -I tools/resonance-fit.py fit --run raw_data_x.csv x 110 110 --run raw_data_y.csv y 110 110 -o profile.json

3. Use it on an emulated printer:

       scribbler set ID resonance=profile.json

How the tool works:

- It rebuilds the moves Klipper commanded, using Klipper's own planner, and takes the response as
  the ratio of the measured to the commanded power spectrum. So no clocks need to line up.
- `--form steps` fits modes on the belts. `--form head` fits a belt mode plus modes ringing on the
  head. `--modes N` sets how many modes.
- Runs at several positions make the position grid.
- `selftest` fits known profiles back from recordings the model itself makes, with an ADXL345's
  noise.
- It needs only Python 3, with numpy for speed.

## Testing input shapers

Two tools let you compare shapers on the emulated printer: a recorder that sees the model's true
motion, and a harness that runs A/B comparisons.

### The vibration recorder

It records what the model says the head actually does, not what a sensor reads. It only observes,
and is off unless started.

    scribbler vib ID start [FILE]     # a CSV line each millisecond of the printer's time
    scribbler vib ID stop             # ... and FILE.json, the summary
    scribbler vib ID summary [FILE]
    scribbler vib ID status

Each line holds:

    printer_s,real_s,slow_pct,x_mm,y_mm,dev_x_um,dev_y_um,acc_x,acc_y

- the printer's time and the host's;
- the factor by which time is slowed (%);
- the stepped X and Y;
- the head's deviation from them caused by the modes (µm), and its acceleration (mm/s²).

Alongside it, each accelerometer's readings go into a separate file,
`FILE-accel-CHIP.csv` (a second sensor on the same chip: `-2`), written by the emulator of the
chip the sensor is on. A line for each measurement as the firmware takes it out of the chip, so
exactly what Klipper got, noise and offsets included:

    printer_s,raw_x,raw_y,raw_z,x_mms2,y_mms2,z_mms2

- the time the measurement was made, on the recorder's scale (the middle of the interval the
  chip averaged over);
- the data registers as read, and in mm/s², both on the printer's axes (the chip's axes map
  applied, so they line up with the recorder's X and Y).

A comment line gives the chip's rate and range whenever the firmware changes them. Lines appear
only while the firmware reads the sensor: during `ACCELEROMETER_MEASURE`, `TEST_RESONANCES` or
`SHAPER_CALIBRATE`. Tested: a K1C's ADXL345 at 3200 a second and the Hi's two LIS2DW12 at 392 a
second each, lined up with the recorder's acceleration within a millisecond; the Hi's also with
its X chip simulated (`chip.mcu=simulated`) instead of emulated.

The summary cuts the recording into moves. For each move, and for the whole run, it gives:

- the deviation's RMS and peak;
- the **residual energy** in the 0.2 s after each move (the integral of the deviation squared);
- the frequency it rings at.

For each accelerometer it adds how many readings, how many a second, and their noise (RMS) while
the head is still.

Recording costs about 0.4 % of a CPU core (0.7 % with 8 modes) and about 70 KB a second, plus
about 200 KB a second while an ADXL345 is read.

### A/B comparisons

    scribbler shaper-ab GOLDEN --variants none,klipper,custom --repeats 3

(`tools/shaper-ab.py` passes its arguments on to it.) For each variant and repeat, one printer at
a time, it does the following:

1. Makes a copy of the golden (reference) printer, named `shaper-ab-VARIANT-REPEAT-N` and marked
   as the comparison's own.
2. Calibrates:
   - **none**: shaping off;
   - **klipper**: `SHAPER_CALIBRATE` with its defaults, then `SET_INPUT_SHAPER` with Klipper's
     recommendation;
   - **custom**: your own G-code lines (`--custom-gcode`), or your own command
     (`--custom-cmd "... {id}"`), for example a different calibration tool.
3. Runs the same moves with the recorder on: your G-code (`--gcode FILE`), or a built-in pattern
   of sharp moves with pauses.
4. Deletes the copy (`--keep` keeps it).

It reports per variant, over the repeats:

- the calibration's time on the printer and on the host;
- the time factor;
- Klipper's CPU time;
- the moves' residual energy, settling RMS, peaks and dominant frequency.

It writes `report.json` and each run's recordings into `--out DIR` (default:
Documents/scribbler/shaper-ab-TIME), and prints the table.

Options:

- `--set resonance=FILE` tests against your own profile.
- `--set fast_heat=on` speeds up heating.
- `--progress json`: a JSON line a step, for programs (the GUI uses it). `stop-after` or
  `stop-now` on its standard input stops it after the run or at once (Ctrl+C is stop-now).
- `--start-cmd "CMD {id}"`: how each copy is started, for example in a window of your choice.
- `--leftovers` lists the copies a stopped comparison left, `--delete-leftovers` deletes them.
  Both find them by the mark only, never by name.

One comparison runs at a time.

Shaper settings go only through Klipper's commands or yours; no printer file is edited.

What it measures and what it doesn't:

- **Measured:** the vibration of the model's head. That is, how well a shaper cancels these
  modes, how long a calibration takes, and how one method compares with another on the same
  emulated printer.
- **Not measured:**
  - a real printer's vibration (only as close as the profile is to it);
  - the absolute CPU cost on the real chip. Klipper's CPU time is the emulated processor's, and
    only compares variants with each other;
  - print quality.

## Timing between chips

On many printers the accelerometer is on a different chip than the motors: the K1's nozzle board,
the Hi's tool-head and bed boards. Each chip runs in its own emulator, so the sensor's chip sees
the motors' steps through a shared history, each step stamped with the time it was made.

- **Since 2026-12-07 the sensor feels each step at the time it was made, as on the printer.**
  Before each measurement, the sensor's emulator waits until the motors' emulator has written
  its steps up to that moment. It waits only while the sensor measures, and only when the
  motors' emulator is behind it. While a sensor waits, the motors' emulator says every 0.1 ms
  how far it has got.
- **Before, the sensor read the history a fixed 4 ms behind its own time on the K1 family**
  (1.25 ms on the K3). That was the emulator's doing, not the printer's. Each emulator may run up
  to 3 ms ahead of the host's clock before it waits (250 µs with a GD32H737). The fixed delay,
  that advance plus the history's 1 ms tick, made sure the steps were written before they were
  read. On a real K1 the sensor feels the head move when its motors step.
- A wait is given up after 20 ms of the host's time, for example on a host too busy for the
  motors' emulator to keep up. Steps written later than that are applied at once, never lost.
  The emulator then does not wait again until the history has caught up by itself.
- `SCRIBBLER_ACCEL_SYNC=0` in the environment of `scribbler start` brings back the fixed delay.
- On the emulator's standard error, each time a sensor stops measuring, a line says how often
  and for how long it waited.

**Measured on an emulated K1C** (golden k1c-stock, chips emulated, fast heating on). Klipper's
own data was used: its step queue of `stepper_x` and `stepper_y` and its ADXL345 samples, both
timed by Klipper, while the head moved 100 mm back and forth (2000 mm/s², 150 mm/s, input
shaping off), first in X, then in Y. The head's acceleration was rebuilt from the steps and
compared with the sensor's below 15 Hz, under the 52 and 43 Hz modes. There a mass on a spring
follows its base in phase, so the shift between the two is the delay. The cross-correlation's
peak gives it.

| | sensor behind the steps, X | Y |
|---|---|---|
| before (the fixed delay), 4 runs | 4.0 to 5.0 ms (mean 4.5) | 4.2 to 5.2 ms (mean 4.7) |
| after, 3 runs | 0.4 to 1.4 ms (mean 0.9) | 1.0 to 1.6 ms (mean 1.3) |

The method finds a known delay within 0.03 ms on synthetic data (a 52 Hz mode, an ADXL345's
noise).

**What is left is also the emulator's, and it varies by run.** Klipper times each chip's events by
its own estimate of that chip's clock, made from the chip's answers. Each chip's emulator runs
0 to 3 ms ahead of the host, so Klipper's view of two chips is off by the difference between how
far ahead each is. While the sensor waits, its emulator cannot be ahead of the motors' one, so
that difference only adds a delay. Before, it added 0 to 1.2 ms to the 4 ms. On a real printer
the chips' clocks are physical, and Klipper's estimate of them is good to microseconds.

**What it costs: nothing that could be seen in the time of a calibration.** `SHAPER_CALIBRATE`
on both axes after a `G28` was timed on the same K1C, runs taken in turn, on a host shared with
other printers (load 11 to 22; other programs took 7 to 11 of its 20 processors):

| | `SHAPER_CALIBRATE`, s |
|---|---|
| before, 4 runs | 829.0, 724.6, 932.7, 822.6 (median 826) |
| after, 3 runs | 794.1, 863.1, 779.6 (median 794) |

Two more runs with an earlier form of the wait (without the motors' emulator's reports every
0.1 ms) took 734 and 651 s and found the same delays. The spread from the host's other work,
about 100 s each way, is far larger than any difference. While the sensor measured, its emulator
waited 28 to 31 % of the time, about 2 ms at a time. It would otherwise have run that far ahead of the host's clock, so the printer's time is not slowed
by it: time slowed as often in both (760 to 880 short slow-downs a run). The waiting does cost
the host's processor: one pair of runs, measured by the emulators' own processor time, used
21 % more in the sensor's emulator (742 s against 613 s) and 1.5 % more in all four. The last
0.3 ms of each wait is a busy wait, so that the sensor's emulator goes on as soon as it can.

A constant delay is a pure phase shift, so Klipper's spectra and `SHAPER_CALIBRATE` are the same
either way. It matters to tools that work with phase, such as a fit of the motors' own
disturbances against the sensor. Before 2026-12-06 the same skew showed as a jitter of ±3 ms,
which is broadband noise.

Time in the emulator can slow down when the host computer can't keep up, and every chip slows
together. The step history is kept in the printer's own time, so this does not distort the
measurements.

## Known limits and open questions

- **The default frequencies are guesses.** No printer model ships a measured profile yet.
- **Not compared with a real printer.** All results above are model against Klipper's
  measurement of the model. Comparing with a real K1 is planned.
- **The Hi's sample rate: about 392 a second, as on a real Hi** (the K2's firmware has the same
  driver and the same rate).
  - Klipper on the Hi asks its LIS2DW for 1600 samples a second and polls every 2.5 ms. Creality's
    accelerometer firmware reads one sample per poll. It polls again at once only when the chip's
    queue is empty: a check the wrong way round. So it gets about 392 a second while the chip's
    32-deep queue stays full, and each sample is about 20 ms old.
  - This is upstream Klipper's first `sensor_lis2dw.c` (2023). Upstream fixed it in October 2025
    ("Fix fifo_empty check on lis2dw chips", Klipper PR #7077). Creality's published source
    (`CrealityOfficial/Hi_Klipper`, `src/sensor_lis2dw.c`) still has it, and so does the firmware
    the Hi ships with. The emulator runs that firmware, so it shows the same rate. That is
    faithful.
  - The spectra still come out right. Klipper's sample times are estimates against a full queue,
    so the lag it sees between the motors and a sensor on another chip varies (2.5 to 13 ms).
  - **The overflow count: fixed on 2026-12-07.** On the real chip, reading a sample clears the
    overflow flag (ST application note AN5038), and this firmware reads the count right after a
    sample, so a real Hi should show about 0 overflows. The model left the flag set when a new
    sample arrived while the oldest was being read out, so Klipper's "overflows" rose about
    920 a minute per sensor. Now that sample leaves the queue when its read begins, as on the
    chip. Measured on a copy of the golden hi-cfs-stock (chips emulated, fast heating on), 2
    minutes of Klipper's `lis2dw/dump_lis2dw` with the head still, then
    `SHAPER_CALIBRATE ROLL_CAL=0` (what the self-check sends):

    | | samples a second (x / y) | overflows a minute (x / y) | PSD peak X, Y | shaper X, Y |
    |---|---|---|---|---|
    | before (the same emulator build without the fix) | 392.1 / 392.2 | 931 / 922 | 51.7, 42.8 Hz | zv 51.8, mzv 43.6 Hz |
    | after | 392.1 / 392.2 | 0 / 0 | 51.7, 42.9 Hz | zv 51.8, mzv 43.8 Hz |

    The firmware is handed the same samples either way. Only the overflow flag changed. A run
    on the emulators installed at the time gave 916 / 929 overflows a minute, peaks at 52.0 and
    43.2 Hz, and zv 52.2 / mzv 44.0 Hz. Those emulators were an older build.
  - To see it on a real Hi: in `klippy.log` during `SHAPER_CALIBRATE`, the `samples size N` lines
    show N around 380-400. Or record with `ACCELEROMETER_MEASURE CHIP=x` for a few seconds: the
    time step in the CSV is about 2.5 ms (it would be 0.625 ms without the bug).

## Where it lives in the code

| What | Where |
|---|---|
| Resonance model, sensors, step history | `qemu/hw/arm/printer_boards.c` (`ResProfile`; the ADXL345, LIS2DW and LSM6DSO models) |
| Profile format and the hardware-description hook | `host/core/parts/README.md` |
| `scribbler vib` | `host/core/src/vib.rs`, `host/cli/src/main.rs`; the sensors' files: `qemu/hw/arm/printer_boards.c` (`AccelLog`) |
| Profile fitting | `tools/resonance-fit.py` |
| A/B harness | `host/core/src/shaper_ab.rs` (`scribbler shaper-ab`; `tools/shaper-ab.py` calls it) |
| The GUI | `gui/tweaks.h` (the Accelerometers group, the shared profile control), `gui/vibration.h` (the Vibration pane), `gui/shaperab.h` (the A/B dialog) |
| Fidelity notes | `docs/fidelity.md` |
| Development log (what was tried and seen) | `HANDOFF.md`, "Accelerometer resonances, the vibration recorder and A/B shaper tests" and "The resonance model proven on the K1C, the Hi and the K3" |

## Helping

The single most useful contribution is **raw accelerometer data from a real printer**: Klipper's
`TEST_RESONANCES AXIS=X OUTPUT=raw_data` and `AXIS=Y`, ideally at a few head positions, with the
printer model and the positions noted. With that, a measured profile can ship for that model, and
the model can be checked against reality.

For the Creality Hi in particular, a recording from a real Hi (`ACCELEROMETER_MEASURE`, or a
`klippy.log` from `SHAPER_CALIBRATE`) would confirm the sample-rate finding above.

Issues and data: https://github.com/destinal/scribbler/issues
