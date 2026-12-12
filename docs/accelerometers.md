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
- [Work that needs phase: the export, motor phase, planted disturbances](#work-that-needs-phase-the-export-motor-phase-planted-disturbances)
- [The Nebula Pad's accelerometer](#the-nebula-pads-accelerometer)
- [An accelerometer on a chip's SPI controller: the SV08 and the EBB36](#an-accelerometer-on-a-chips-spi-controller-the-sv08-and-the-ebb36)
- [Timing between chips](#timing-between-chips)
- [Known limits and open questions](#known-limits-and-open-questions)
- [Where it lives in the code](#where-it-lives-in-the-code)
- [Helping](#helping)

## Which printers, which sensors

The accelerometer chip is emulated at register level. The printer's own firmware talks to it over
SPI exactly as on the real board. Klipper's `ACCELEROMETER_QUERY`, `TEST_RESONANCES`,
`SHAPER_CALIBRATE` and the makers' own self-checks (Creality's input-shaping step) all run unchanged.

Three sensors are modelled: the ADXL345, the LIS2DW12 and the LSM6DSO. The SC7A20 that a U1 tool
head may carry in place of an LIS2DW12 is not.

In the last column, **emulated** means the chips ran the maker's own firmware, and **simulated**
means our model of that firmware ran instead (docs/fidelity.md). "Not checked" means no such run
has been recorded.

| Printer | Sensor(s) | Where | Seen in the emulator |
|---|---|---|---|
| Ender-3 V3 KE | ADXL345 | on a cable from the Nebula Pad, read by Klipper's process on the pad (spidev2.0); the screen has the owner put it on the tool head for X, then on the bed for Y, so it feels both | Emulated: `SHAPER_CALIBRATE`, mzv 52.6 / 43.8 Hz, PSD peaks 51.5 / 42.1 Hz; the screen's vibration test (2026-12-11, below). Simulated: not checked |
| CR-10 SE | 2 x ADXL345 | `[adxl345 x]` on the tool head's chip; `[adxl345 y]` on the Nebula Pad's SPI, on the bed (Y only) | X: emulated, the self-check's input shaping, mzv 47.2 and 53.6 Hz (2026-12-01); simulated, `SHAPER_CALIBRATE AXIS=X`, mzv 53.6 Hz (2026-12-04). Y: simulated chips, `SHAPER_CALIBRATE AXIS=Y`, mzv 44.0 and 42.6 Hz, PSD peaks 42.1 and 41.2 Hz in two runs (2026-12-11; time slowed up to 20 times at moments) |
| Ender-3 V3 SE (SimpleAF) | ADXL345 | on a cable from the Nebula Pad (spidev2.0), as on the KE; SimpleAF's configuration has it with the KE's axes_map | not checked yet: a new printer of this model starts at SimpleAF's first-start screens, and Klipper runs once SimpleAF is set up (the e3v3se-simpleaf recipe); the sensor is described and served |
| K1 | ADXL345 | the nozzle board, on another chip than the motors | Emulated: the self-check's input shaping, ei 52.4 Hz, and a sweep with nothing set by hand, ei 52.2 Hz (2026-12-01). Simulated: not checked |
| K1 Max | ADXL345 | the nozzle board | Emulated: the self-check's input shaping, ei 52.6 Hz, and a sweep with nothing set by hand, ei 52.2 Hz (2026-12-01). Simulated: not checked |
| K1C | ADXL345 | the nozzle board | Emulated: the self-check's input shaping and `SHAPER_CALIBRATE` on both axes (2026-12-06, below); with SimpleAF (Kalico), `SHAPER_CALIBRATE AXIS=X` (2026-12-04). Simulated: `SHAPER_CALIBRATE AXIS=X`, ei 63.8 Hz (2026-12-03); `AXIS=Y`, ei 52.4 Hz in every run, as emulated (2026-12-10) |
| K1 SE | ADXL345 | the nozzle board | Emulated: the self-check's input shaping ended in "Move queue overflow" (2026-12-01), the K1C's fault before the fix of 2026-12-03; not run since. Simulated: not checked |
| K1C on the CFS-C line | ADXL345 | the nozzle board | Emulated: the self-check's input shaping, ei 53.4 Hz (2026-12-01). Simulated: not checked |
| Hi | 2 x LIS2DW12 | X on the tool head's chip, Y on the chip under the bed | Emulated: `ACCELEROMETER_QUERY` on both and Creality's INPUTSHAPER (2026-11-29); `SHAPER_CALIBRATE AXIS=X` (2026-12-04); the self-check's input shaping (2026-12-06, below). Simulated: INPUTSHAPER, zv 52.4 / mzv 44.0 Hz (2026-12-05) |
| Ender-3 V4 | 2 x LIS2DW12 | as on the Hi: X on the tool head's chip, Y on the chip under the bed | Emulated: the self-check's input shaping, zv 52.6 / 43.4 Hz (2026-12-01). Simulated: not offered for this printer |
| K2 | LIS2DW12 | the tool head's chip | Emulated: the self-check's input shaping (2026-11-29); INPUTSHAPER, zv 52.4 / 43.4 Hz (2026-12-05). Simulated: the same, zv 52.4 / 43.4 Hz (2026-12-05) |
| K2 Pro | LIS2DW12 | the tool head's chip | Emulated: the self-check's input shaping (2026-11-29); INPUTSHAPER, zv 52.4 / 43.4 Hz (2026-12-05). Simulated: the same (2026-12-05) |
| K3 | LSM6DSO | the tool head's chip; also used for its sensorless "knock" homing | Emulated: the self-check's input shaping (2026-12-02); knock homing (2026-12-06, below). Simulated: knock homing (2026-12-06); input shaping not checked |
| SPARKX i7 | 2 x LIS2DW12 | X on the tool head's chip, Y on the chip under the bed | Emulated: the self-check's input shaping (2026-11-30). Simulated: not offered for this printer |
| SPARKX i8 | 2 x LIS2DW12 | X on the tool head's chip, Y on the chip under the bed (the i7's board) | Emulated: the self-check's input shaping (2026-12-01). Simulated: not offered for this printer |
| SV08 | ADXL345 | the tool head's chip (an STM32F103), its SPI2 | Sovol's own menu items from the knob (Advanced: "Auto-Calibrate", "Belt test"), both run `SHAPER_CALIBRATE`. Emulated: mzv 52.6 / 43.8 Hz, PSD peaks 51.6 / 42.2 Hz (Auto-Calibrate) and 51.5 / 42.2 Hz (Belt test, which shows "x 52.6, y 43.8" on the LCD). Simulated: the same recommendations, peaks 51.6 / 42.2 Hz, in both (2026-12-11, below) |
| U1 | LIS2DW12 or SC7A20 in each tool head; only the first head's is in Snapmaker's configuration. The LIS2DW12 is modelled, the SC7A20 is not | the tool head's chip, its SPI1 | Emulated: `SHAPER_CALIBRATE`, mzv 53.6 / 44.2 Hz (2026-12-03), and the vibration step of Snapmaker's first-start calibration (2026-12-03). Simulated: `SHAPER_CALIBRATE`, the same (2026-12-05) |
| Creator 5 | LIS2DW12 | the eBoard on the carriage (an N32G455), its SPI1 | not checked |
| Creator 5 Pro | LIS2DW12 | the eBoard on the carriage (an N32G455), its SPI1 | On OpenCreator (Kalico). Emulated: `ACCELEROMETER_QUERY`, `SHAPER_CALIBRATE`, mzv 51.4 / 39.6 Hz (2026-12-04). Simulated: `SHAPER_CALIBRATE`, mzv 51.6 / 41.0 Hz (2026-12-04) |
| Creator 5 (OpenCreator from Scratch) | as the Creator 5 | as the Creator 5 | not checked |
| Creator 5 Pro (OpenCreator from Scratch) | as the Creator 5 Pro | as the Creator 5 Pro | not checked |
| A generic Klipper printer with an EBB36 | ADXL345 | the EBB36's chip (an STM32G0B1), software SPI or its SPI2 | On a CB1 with an Octopus: `SHAPER_CALIBRATE`, zv 51.8 / mzv 43.6 Hz, PSD peaks 51.6 / 42.2 Hz (2026-12-11, below). The EBB36's chip is always simulated |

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
| When a sample is taken | The mean over the chip's sample interval, at the chip's nominal rate, no jitter | A profile's `sensor` block: clock error, extra filter delay, jitter. **Accelerometers that sample at the exact instant (less faithful)**: `scribbler set ID accel_exact=on` |
| The drivers' electrical phase (MSCNT, MSCURACT) | Counted from the step pulses; Klipper can read it | - |
| Disturbances (the motors' position error, torque ripple, belt teeth, fans, the extruder) | None | A profile's `disturbances` block |
| The synchronised export | Off | `scribbler vib ID start --export` |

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

The accelerometers' settings are in the printer window's **Tweaks** tab, in the group
**Accelerometers** (shown only on printers that have one), and on the launcher's **Settings**
page, in "Faster, less faithful". They take effect at the next start.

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
- **Accelerometers that sample at the exact instant (less faithful)**: a switch, off by default,
  shown the same way. Each sample is then the head's acceleration at one instant, with the
  sensor's clock exactly on time (see [the ideal sensor](#the-ideal-sensor)).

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

## Work that needs phase: the export, motor phase, planted disturbances

Input shaping only needs the spectra. Some tools need more: a motor-phase correction such as
FieldShaper fits the head's motion against each motor's electrical phase, and checking such a
tool needs to know the true answer. For that the emulator offers four things, all off unless you
ask for them, except the drivers' phase, which costs nothing measurable and is what the real
driver has.

### The drivers' electrical phase

A Trinamic driver keeps a microstep counter, MSCNT (0 to 1023, one turn of the current vector,
which is four full steps), and the coil currents it sets from it, MSCURACT. The emulated TMC2209
and TMC2240 now count MSCNT from the step pulses, as the chip does:

- each pulse moves it by 2^MRES (one at 256 microsteps, 16 at 16 microsteps);
- down while DIR is high and up while it is low, turned round by GCONF's `shaft` bit;
- 0 at power-on;
- MRES from CHOPCONF when GCONF's `mstep_reg_select` is set (Klipper sets it), else from the MS
  pins.

MSCURACT gives CUR_A and CUR_B, 248 times the sine and cosine of the phase, as 9-bit signed
fields: the shape of the driver's default table, not its exact entries. Klipper reads both:
`DUMP_TMC STEPPER=stepper_x` shows them, and Klipper's own phase logic (`tmc.py`) uses MSCNT.

Checked on an emulated K1C, whose X and Y drivers run at 32 microsteps (8 a pulse), with
`DUMP_TMC STEPPER=stepper_x` after each move:

| after | MSCNT, stepper_x | MSCURACT |
|---|---|---|
| homing, then the middle of the bed | 16 | CUR_A 25, CUR_B 247 |
| X + 0.2 mm (32 pulses) | 272 | 247, -25 |
| X + 0.8 mm more (one electrical turn) | 272 | 247, -25 |
| Y + 0.2 mm (CoreXY: both motors turn) | 528 (stepper_y: 544) | -25, -247 |

Counting costs about 3.5 ns a pulse (measured on its own on this host); a K1C stepping at 150 mm/s
makes about 48 000 pulses a second, so that is about 0.02 % of a core.

### What the drivers report while the motor moves

The emulated TMC2209 and TMC2240 also tell the firmware how the motor moves, as the chips do
(TMC2209 datasheet, TSTEP and DRV_STATUS; the TMC2240's are alike). Until 2026-12-11 DRV_STATUS
always said "standing still, stealthChop, hold current", so a tool that reads it while moving
(a phase-correction plugin does, once per cruise) saw stealthChop on a spreadCycle driver.

| Read | What it reports |
|---|---|
| `TSTEP` | the time between two 1/256 microsteps in the driver's clocks (12 MHz; the TMC2240's 12.5 MHz), from the step input: the gap between its last two pulses, or the time since the last once that's longer; 2^20 - 1 standing |
| `stst` | standing still: 2^20 clocks (about 87 ms) after the last step pulse; the TMC2240's SPI status byte says the same |
| `stealth` | stealthChop is on (a TMC2209's `en_spreadcycle` clear, a TMC2240's `en_pwm_mode` set) and the motor is no faster than `TPWMTHRS` (`TSTEP >= TPWMTHRS`; 0 means no limit) |
| `CS_ACTUAL` | `IRUN` while moving and for `TPOWERDOWN` x 2^18 clocks after `stst`, then one step down every `IHOLDDELAY` x 2^18 clocks to `IHOLD`; `IHOLD` before the first step |

Not modelled: CoolStep (with it on, a real driver lowers the current while the load is light), and
the temperature, short-circuit and open-load flags, which stay 0.

### Planted disturbances

A resonance profile can carry a `disturbances` list. Each term is a sine with an amplitude and a
phase, periodic in something the printer does:

| `kind` | What it is | Its size | Periodic in |
|---|---|---|---|
| `motor` | a motor's position error (the VFA a FieldShaper-like tool corrects) | `um` | `per`: `electrical` (MSCNT; the default), `rev` (a pulley turn, `period_mm`, default 40) or `mm` (`period_mm`) |
| `belt` | a belt's teeth | `um` | the motor's travel, `period_mm` (default 2: a GT2 belt) |
| `ripple` | a motor's torque ripple | `mms2` | as `motor` |
| `extruder` | the extruder motor's ripple, felt by the head | `mms2` | the extruder's electrical phase, or `per` |
| `fan` | a fan's imbalance | `mms2` | the fan's speed (`hz`; default its modelled speed), while it runs |

More keys: `motor` (`x`, `y`, `z`, `e`; on CoreXY `a` and `b` mean the same as `x` and `y`),
`harmonic` (1 is the period itself, 4 with `electrical` is the full-step period), `phase_deg`,
`dir` (a force's direction on the printer's axes; default along the motor's travel), `fan` (the
fan's number) and `plane` (the two directions a fan's force turns between; default X and Z).

    {"modes": [...],
     "disturbances": [
       {"kind": "motor", "motor": "a", "harmonic": 4, "um": 3, "phase_deg": 40},
       {"kind": "belt", "motor": "b", "um": 2},
       {"kind": "fan", "fan": 0, "mms2": 400}
     ]}

How they enter the model:

- **Position errors are added to the motor's stepped place at every microstep**, so they are
  exact at any speed. Nothing is sampled on a time grid: at 300 mm/s the electrical period on a
  K1 is 375 Hz, which a 1 ms grid would alias. On CoreXY the motor's error goes half into X and
  half into Y, as the belts do.
- **Forces push each mode** (a mass on a spring pushed by f sits f / w² further), solved exactly
  over each step like the rest of the model; a fan's turning force in steps of 20 µs.
- A sensor sees them through the modes, the head's recorder through the modes and the position
  errors.

The stand-alone test checks each kind against the answer a mass on a spring must give: planted
at a known amplitude and phase, found again within 2 % and 2° (`qemu/hw/arm/fieldshaper_test.c.inc`).

### Errors that change with speed and direction

A real motor's error isn't the same at every speed: its size and phase move with the load angle
and the back-EMF, and differ by direction, which is why a phase-correction tool keeps a table per
speed and direction. A term without the keys below is the same at every speed, as before. With
them, scribbler models where the error comes from, because that decides how it changes.

What a step-timing correction has to cancel is the error as the step commands see it. So what
matters is whether a source enters the motor the way the steps do:

| `source` | What it stands for | How it changes |
|---|---|---|
| `drive` (default) | the driver's own waveform: its sine table, a mismatch between the two coils, a current offset | Not at all. It's made from the commanded angle, so it goes through the current loop and the rotor exactly as the steps and any correction do: a lag or a drop in current shifts both alike |
| `rotor` | a torque tied to the rotor's own angle: detent torque, the magnetic circuit's non-linearity | The rotor trails the current by the load angle δ: `sin δ = sin(friction_deg + drag_deg · v/100) / I(v)`, held below 0.9. The term sits at the rotor's angle, so its phase moves by −h·δ, one way going up and the other way going down, and its size grows to `um / (I(v) cos δ)`, since the magnetic spring holding the rotor weakens |
| `emf` | the back-EMF's own harmonics, which the current loop doesn't fully reject | It grows with speed (`um` is its size at 100 mm/s), changes sign with direction (half a turn more going down), and lags by the current loop's delay: −h·ω·`lag_us` |

`I(v) = 1 / sqrt(1 + (v / corner_mms)²)` is the current the driver keeps once the back-EMF uses up
its supply voltage (without `corner_mms` it never falls). The motor's values go in a `motors`
block; δ is in electrical degrees:

    "motors": {"a": {"friction_deg": 3, "drag_deg": 8, "corner_mms": 150, "lag_us": 60}}

Two more keys on a `motor` or `ripple` term:

- `moving`: `"+"` or `"-"`: the term acts only while its motor turns that way (its count going up
  or down; up is Klipper's positive direction for that stepper).
- `speeds`: `[[mm/s, um, phase_deg], ...]`, a measured table instead of the model, by the motor's
  speed, linear in between (the phase the shorter way round) and held beyond the ends. With
  `moving`, a table for each direction. A phase-correction plugin's own calibration table, with
  the sign flipped (phase + 180°), is such a table.

The speed is each motor's step rate smoothed over 3 ms, about what the rotor's inertia does.
A pure delay in the current loop doesn't change the correction on its own: it delays the error and
the correction alike, which is why `lag_us` only acts on `emf` terms here.

Why the default stays constant: real calibrations show the driver's waveform errors (mostly H1
and H2) nearly flat over speed, and the plugin's own documentation says so. The speed dependence
comes from the other sources, and a profile has to say how big they are; nothing in the default
model guesses that.

The stand-alone test checks each source's size and phase at given speeds and both directions, the
table's interpolation, and a `rotor` term at 20 mm/s through the mode against the answer a mass
on a spring gives.

**Checked with a phase-correction plugin** (2026-12-11; tetsu97's klipper-phase-correction v0.16.0
at 136ece2, Klipper v0.14.0 on a generic CB1 printer with an emulated Octopus v1.1, CoreXY, TMC2209
in spreadCycle at 16 microsteps, the ADXL345 on the Octopus's EXP2; no speed-ups; host load 7 to
22 from other work). The profile planted six terms:

    "motors": {"a": {"friction_deg": 3, "drag_deg": 8, "corner_mms": 150, "lag_us": 60},
               "b": {"friction_deg": 2, "drag_deg": 5, "corner_mms": 200, "lag_us": 40}},
    A: H1 3 um at 40 (drive), H2 1.5 um at -60 (emf), H4 1.2 um at 120 (rotor)
    B: H1 2.5 um at -100 (rotor), H2 1.5 um at 30 (drive), H4 a table: 0.6 um at -30 (10 mm/s),
       1.4 um at 20 (100 mm/s), 0.8 um at 80 (200 mm/s)

- **The true head** (`fsx.py kat` over strokes at 20 to 200 mm/s, both ways): every term within
  2 % and 0.7° of the model at each window's speed and direction.
- **The plugin's calibration** (`PHASE_CORRECTION_CALIBRATE`, 13 speeds from 10 to 220 mm/s): its
  tables follow the planted dependence, as the correction that cancels it (size, phase + 180°).
  Over the 140 table points where the planted term is 0.5 µm or more, the median error is 4.2 % in
  size and 2.4° in phase; 137 are within 15°. For example (found, then the planted term at that
  speed and direction, phases in degrees):

  | Term | 20 mm/s | 52 mm/s | 100 mm/s | 180 mm/s |
  |---|---|---|---|---|
  | A H4 rotor, + | 1.17 µm at -77 / 1.21 at 101 | 1.38 at -96 / 1.28 at 90 | 1.71 at -118 / 1.48 at 67 | 2.54 at -154 / 2.12 at 9 |
  | A H4 rotor, - | 1.25 at -50 / 1.21 at 139 | 1.32 at -31 / 1.28 at 150 | 1.93 at -1 / 1.48 at 173 | 1.97 at 43 / 2.12 at -129 |
  | A H2 emf, + | 0.32 at 115 / 0.30 at -61 | 0.83 at 115 / 0.78 at -63 | 1.34 at 112 / 1.50 at -65 | 3.06 at 116 / 2.70 at -70 |
  | A H2 emf, - | 0.26 at -57 / 0.30 at 121 | 0.70 at -53 / 0.78 at 123 | 1.66 at -51 / 1.50 at 125 | 2.87 at -58 / 2.70 at 130 |
  | B H1 rotor, + | 2.61 at 80 / 2.52 at -103 | 2.58 at 75 / 2.59 at -105 | 2.90 at 73 / 2.82 at -108 | 3.46 at 70 / 3.48 at -115 |
  | B H1 rotor, - | 2.42 at 85 / 2.52 at -97 | 2.62 at 85 / 2.59 at -95 | 2.76 at 87 / 2.82 at -92 | 3.83 at 99 / 3.48 at -85 |

  The plugin's "pos" tables are the motor's count going up (scribbler's "+"). The largest misses
  are where the motor's harmonic sits far above the frame's modes, so the head hardly moves
  (A H4 above 150 mm/s: 20 to 25 % in size, up to 17°), and at 220 mm/s, the top of the run.
- **`PHASE_CORRECTION_VERIFY`** (10 to 220 mm/s, 3 repeats): motor vibration −94 % on A (2.63 to
  0.15 µm) and −92 % on B (2.55 to 0.21 µm), all vibration from 20 Hz up −68 % and −66 %.
- No "stealthChop while measuring" note (the drivers' DRV_STATUS now reports spreadCycle), and no
  "Move queue overflow" up to 220 mm/s with the plugin's 2 µs step compression.

**What it costs.** Nothing unless a profile plants speed-dependent terms: the model and its speed
estimate only run for a printer whose profile has `source`, `moving` or `speeds`, and only in a
model that is following the steps (an accelerometer measuring, the vibration recorder, the
export). With six planted terms, four of them speed-dependent, each step costs a follower about
216 ns instead of 103 ns (measured on its own, one core of the development machine). On the
emulated Octopus during strokes at 20 to 200 mm/s with the vibration recorder on, perf put the
model at about 1.6 % of the chip emulator's processor time, about 0.15 % of one core; the printer's
own computer's emulator is not touched. The drivers' live DRV_STATUS costs a clock read and two
stores a step, about 0.2 % of the chip emulator, within the measurement's noise, and is always on,
as it is what the chips report. Neither needs a switch.

### The sensor's timing

A profile's `sensor` block changes when the samples are taken:

- `odr_error_ppm`: the sensor's clock runs fast (positive) or slow by so many parts per million.
- `delay_us`: a delay of its filter beyond the model's (the mean over each sample interval).
- `jitter_us`: a random error of each sample's instant (Gaussian, this standard deviation).

    "sensor": {"odr_error_ppm": 800, "delay_us": 150, "jitter_us": 5}

The default is the chip as modelled: its nominal rate, each sample the mean over its interval,
no jitter. A real sensor's clock error is a property of the part; the datasheets give no figure
to copy, so the default does not guess one.

### The ideal sensor

**Accelerometers that sample at the exact instant (less faithful)** (`scribbler set ID
accel_exact=on`, the next start) takes each sample at an instant instead of averaging over its
interval, with the sensor's clock exactly on time. Combined with **Accelerometers without their
noise** it gives the model's acceleration with nothing of the sensor in it: what a known-answer
check needs.

### The synchronised export

    scribbler vib ID start [FILE] --export [--head-us N] [--no-klipper]
    scribbler vib ID stop
    scribbler vib ID export-summary [FILE-export.json]

Beside the recording, it writes:

- `FILE-export.json`: the index. It says which file is which chip's, the clock, the units, and
  the settings the printer runs with.
- `FILE-export-chipN.fsx`, one per chip, written by that chip's emulator:
  - **every step pulse** of the motors on that chip (X, Y, Z and the extruder): its time, its
    direction, the motor's count after it, and the driver's MSCNT and MSCURACT;
  - **every accelerometer sample as the chip made it**: raw, as the firmware will read it, and the
    same without noise or offsets in mm/s²; and a second record when the firmware takes it out
    of the chip (a sample without one was lost);
  - **the true head**, every `--head-us` (default 1000 µs): where the steps put it, and how far
    the model moved it from there (µm);
  - **the chip's clock** every 100 ms: its cycle counter, which is the clock Klipper keeps for that
    chip, against the shared clock.
- `FILE-export-klipper.jsonl`: what Klipper commanded, from its API socket: the toolhead's
  trapezoid queue (`motion_report/dump_trapq`) and each stepper's step queue
  (`motion_report/dump_stepper`), as Klipper sent them, and its MCUs' `CLOCK_FREQ`.
  `--no-klipper` leaves it out.

**One clock.** Every time in the `.fsx` files is in nanoseconds on the printer's shared clock, the
one the logic analyzer (`scribbler capture`) uses, so the step pulses line up with a capture of
the same run exactly. Klipper's print time is its main MCU's clock divided by that MCU's
`CLOCK_FREQ`; the main MCU's clock records map it onto the shared clock too.

**The format.** A `.fsx` file is a 32-byte header (`SCRIBBLER-FSX`, version 1, record size 32,
the length of a JSON text), the JSON text (the chip, its motors with steps per mm and pins, its
sensors), then 32-byte little-endian records, each starting with an i64 time and a u8 kind. The
full layout is at the top of `qemu/hw/arm/fieldshaper.c.inc`.

**Reading it.** `tools/fsx.py` reads everything (plain Python; run it with `python3 -I`):

    python3 -I tools/fsx.py info FILE-export.json
    python3 -I tools/fsx.py csv FILE-export.json -o DIR          # each stream as CSV
    python3 -I tools/fsx.py capture-check FILE-export.json CAPTURE_DIR
    python3 -I tools/fsx.py kat FILE-export.json --profile PLANTED.json

and from Python, `fsx.load(index)` gives the steps, samples, reads, the head, Klipper's commanded
moves and step queues, each with its time on the shared clock. The Rust reader is
`host/core/src/fsx.rs`.

**`kat`, the known-answer check**: for each planted term in the profile, it locks in on the term's
own phase (MSCNT, the travel or the fan's turn) in quarter-second windows of steady speed (the
same speed for 0.15 s before, so the start's ringing has died away, and for 30 ms after), divides by what the
model must give at that frequency, and says how far the amplitude and phase found are from the
planted ones: from the true head, from the noise-free samples and from the raw ones.

**Checked on an emulated K1C** (golden k1c-stock, chips emulated, fast heating on, the profile
below with three planted terms, CoreXY):

    {"modes": [{"hz": 52, "damping": 0.07, "drive": [1, 0, 0], "sense": [1, 0, 0]},
               {"hz": 43, "damping": 0.07, "drive": [0, 1, 0], "sense": [0, 1, 0]}],
     "disturbances": [
       {"kind": "motor", "motor": "a", "harmonic": 1, "um": 3, "phase_deg": 40},
       {"kind": "motor", "motor": "b", "harmonic": 4, "um": 2, "phase_deg": -70},
       {"kind": "belt", "motor": "a", "period_mm": 2, "um": 1.5, "phase_deg": 10}]}

- **Moves at steady speed** (X and Y in turn, 50 and 150 mm/s, `ACCELEROMETER_MEASURE` on,
  `--head-us 200`), with `scribbler capture ID start --signals steps` running at the same time:
  - every step edge in the export was at the same nanosecond as in the capture: 217 580 for X,
    243 170 for Y, 289 for Z;
  - every step Klipper queued met a pulse 0.29 µs later (1st to 99th percentile 0.26 to 0.30 µs,
    at most 9.4 µs): the MCU's own timer and interrupt latency, so Klipper's step queue is on the
    shared clock too;
  - `fsx.py kat` found the planted terms again:

    | term | planted | from the true head | from the sensor, noise-free | from the sensor, raw |
    |---|---|---|---|---|
    | A, electrical, 3 µm at 40° | 3 µm, 40° | 3.018 µm, 40.5° | 2.988 µm, 39.7° | 2.985 µm, 39.7° |
    | B, 4th harmonic, 2 µm at -70° | 2 µm, -70° | 2.061 µm, -66.6° | 1.974 µm, -70.3° | 1.979 µm, -69.6° |
    | A's belt, 2 mm, 1.5 µm at 10° | 1.5 µm, 10° | 1.448 µm, 10.4° | 1.508 µm, 10.2° | 1.497 µm, 8.1° |

    All within the check's tolerance: 5 % and 5° (15 % and 15° for the raw sensor). At 150 mm/s
    the electrical frequencies are 187 and 750 Hz, far above the modes, where the head barely
    moves; the check weights each window by how much the model says should show there.
  - The same moves again on a fresh copy, after bringing in the simulated plastic work: the
    capture and Klipper's queue agreed the same way, and every term passed again (largest errors
    1.3 % and 0.4° from the sensor, 3.1 % and 1.7° from the raw one). The host was busy (the sensor's
    emulator gave up waiting for the motors' steps 12 times), and one such give-up put a jolt of
    160 m/s² into the sensor during a steady move. The check now leaves out a window far louder
    than the others at its speed, or far from the others' finding, and says how many it left out.
- **`SHAPER_CALIBRATE AXIS=X` with the export on**: 470 s on the host, 310 s of the printer's
  time; Klipper fitted ei at 60.6 Hz. The export held 410 483 steps, 427 068 accelerometer
  samples (each read by Klipper) and Klipper's whole step queue. Every one of the 202 926 X,
  202 410 Y and 5 147 Z step edges again matched the capture to the nanosecond.

  For the first 93 s every step Klipper queued met its pulse 0.29 µs later, as above. **From
  then on, every step came 12.257 ms later than Klipper's queue says**, the same for the rest of
  the run, and Klipper reported nothing on screen. The MCU's clock ran straight (its clock records
  show no jump) and neither side was wrong: Klipper's step queue had **run dry**. The emulated
  board fell so far behind that the next move reached the MCU about 12 ms after its first step
  was due. Klipper's own firmware stops the printer at that ("Timer too close"). Creality's MCU
  firmware on the K1 family and the KE only logs that line and starts the move at once, and
  because each step is timed from the one before, every later step of that motor stays that much
  behind. X fell 12.257 ms behind and Y 12.839 ms; a clock jump would have moved both alike.
  The only trace on the printer is a `#output: Timer too close` line in klippy.log.

  The same thing happens on demand with time slowing turned off (`lag_slow=1`): moves came
  up to 0.9 s late, and X and Y fell 0.97 s and then 2.65 s more behind. Since 2026-12-08 the
  emulator slows the printer's time whenever a chip's queued steps reach less than 0.5 s ahead
  while the board is busy and a motor is still at speed where they end (a run of moves that ends
  at rest is left alone; `SCRIBBLER_REACH_GUARD=0` turns the slowing off), and it logs each move that
  still arrives late ("Klipper late at ...: a move of stepper N came ... ms after its first step
  was due"). `fsx.py klipper-check` lists every lasting shift with its time and size, and exits
  with an error if it finds one.

**What it costs.** The same moves (about 26 s of the printer's time, the sensor read 3200 times
a second) were run six times in turn on the K1C, on a busy host (load 16 to 26), and the
emulators' processor time read from the system:

| | stepping chip's emulator, s | sensor chip's emulator, s |
|---|---|---|
| nothing recorded | 8.19, 7.50 | 45.2, 36.9 |
| the recorder | 8.24, 7.86 | 41.4, 38.0 |
| the recorder and the export | 7.91, 8.25 | 38.7, 39.4 |

The export's cost is smaller than the spread from the host's other work. Its files grow by
about 0.8 MB a second while the head moves fast and the sensor is read (32 bytes a step, a
sample, a read, and a head record every `--head-us`), and by little while the printer stands
still.

### Testing a phase-correction tool (A/B)

`scribbler shaper-ab` runs any calibration as a variant with `--custom-cmd "CMD {id}"`, `{id}`
being the copy of the golden printer. To compare a tool such as FieldShaper with Klipper's own:

1. Make a printer from a golden one and install the tool on it yourself, the way its instructions
   say. scribbler never writes the printer's files, so this is your step: in the printer's shell
   (the printer window's Shell tab, or `scribbler adb ID`) or over its web interface.
2. Switch it off and save it as your own golden printer: `scribbler snapshot ID my-k1c-fs`.
3. Give it the profile to test against, with the disturbances you want the tool to find:
   `--set resonance=PLANTED.json`.
4. Run, for example:

       scribbler shaper-ab my-k1c-fs --variants none,klipper,custom --repeats 3 \
         --custom-cmd "scribbler gcode {id} FIELDSHAPER_CALIBRATE" \
         --set resonance=PLANTED.json --set fast_heat=on --export

   (`FIELDSHAPER_CALIBRATE` stands for whatever command the tool gives Klipper.)

The table adds, for every run, how much of X's motion shows in Y and back (`moves: X into Y %`,
`moves: Y into X %`: the RMS of the other axis's deviation over the moving axis's own, while only
one axis moves, from 0.3 s after the other stopped), and with `--export` the head's motion at each motor's electrical period
(`moves: VFA X/A um`, `moves: VFA Y/B um`; harmonics 1, 2 and 4 and the belt's 2 mm teeth are in
`report.json`). A tool that corrects the motors' error should bring the VFA figures down against
`none` while leaving the residual vibration no worse.

**Tried on the emulated K1C** with the planted profile above, one run each of `none` and of a
`--custom-cmd` that only set Klipper's shaper by hand (`SET_INPUT_SHAPER SHAPER_FREQ_X=52
SHAPER_FREQ_Y=43`, standing in for a tool, with a viewing window opened by `--start-cmd`). It ran
to the end in 9 minutes; the residual vibration fell to 8 % of `none`'s; the head's motion at
A's electrical period stayed about the same (4.6 and 4.5 µm: a shaper does not correct a motor's
error, as expected), and X into Y was 4.7 and 5.9 %, Y into X 2.6 and 3.6 % (worked out from the run's files afterwards: the
rule first used found no moment when only one axis moved and showed `-`). FieldShaper itself
was not installed for this test.

## The Nebula Pad's accelerometer

The Ender-3 V3 KE, the Ender-3 V3 SE with the Nebula kit and the CR-10 SE (its Y sensor) have an
ADXL345 on a cable that plugs into the Nebula Pad, not into a controller chip:

- **Its wiring.** The pad's device tree has an SPI bus that Linux works by hand on four pins
  (`spi-gpio`: SCK PE16, MOSI PE17, MISO PE18, select PE21), with `/dev/spidev2.0` on it.
  Klipper's process on the pad reads it (`[mcu rpi]`, `[adxl345] cs_pin: rpi:None`,
  `spi_bus: spidev2.0`), and so does Creality's factory test, `/usr/bin/gsensor_test`.
- **What it rides on.** The screen's vibration test (Settings, "Optimization of vibration
  veins") asks the owner to put the sensor on the tool head, measures X, then asks for it on the
  bed and measures Y. On the KE and the V3 SE the emulated sensor therefore feels both axes, as
  if it were moved when asked. The CR-10 SE's measures Y only (`accel_chip_y`), so it sits on
  the bed.
- **How it is emulated.** The pad's emulator puts the bits together into bytes. The sensor and
  the motion it feels are the same model as every other accelerometer's. The emulator of the
  printer's first chip keeps it, since only the chips' emulator has that model; the two pass
  the bytes through a small shared file (`world.hostspi`). After a read's first byte the sensor
  answers the rest of the read at once, so a measurement costs one exchange.
- **Its speed.** On the real pad, 1.2 GHz cores bang the bits fast enough for 3200 measurements
  a second. The emulated pad reads one in 0.7 to 0.9 ms (each pin change is a device access).
  The sensor's queue then fills, measurements are lost, and Klipper's process on the pad gets
  no time for anything else ("Lost communication with MCU 'rpi'"). So time passes slower for
  the whole printer while the queue keeps filling, and faster again once it stays short, as for
  a chip that falls behind (docs/fidelity.md, Time). Klipper sees none of it. In the run below
  the factor stayed between 1 and 6, and `SHAPER_CALIBRATE` took 10 minutes on the host.
- **Its clock.** The emulator that keeps the sensor takes its timers late at times, by
  milliseconds where a simulated chip's model works in the same loop. So each measurement is
  made as at the moment it was due, and those due are made before every read. Before that was
  so, the CR-10 SE (simulated chips) lost measurements and found its Y mode at 38.4 Hz instead
  of 43.

**Checked on an emulated KE** (a new stock KE, firmware 1.1.0.12, chips emulated, fast heating
on, 2026-12-11):

- `/usr/bin/gsensor_test`: "device id=0xe5", "gsensor test success!".
- `ACCELEROMETER_QUERY`: 306, 259, 9622 mm/s² (gravity on the chip's x, which is the printer's Z
  by the KE's axes_map z,y,x).
- `G28`, then `SHAPER_CALIBRATE`: PSD peaks at **51.5 Hz in X and 42.1 Hz in Y** (the model's
  modes: 52 and 43 Hz; the bins are 1.56 Hz apart). Klipper recommended **mzv 52.6 Hz in X and
  mzv 43.8 Hz in Y**, as on the other printers with the default modes (the Hi: zv 51.8 / mzv
  43.8 Hz).
- After the first-start self-check (Z offset 1.700, the mesh), the screen's vibration test
  (Settings, "Optimization of vibration veins"; "Installed", "Start detecting" for the head,
  then the same for the bed): both steps passed, mzv 52.2 Hz in X and mzv 43.8 Hz in Y, saved
  to printer.cfg by the screen; 12 minutes on the host.

## An accelerometer on a chip's SPI controller: the SV08 and the EBB36

- **The SV08.** Its ADXL345 sits on the tool head board, on the STM32F103's SPI2 (select PB12).
  Sovol's `[adxl345]` names no bus, so Klipper takes the chip's first one, which on an STM32F1 is
  SPI2. The emulated chip's SPI2 sends each byte to whatever device is selected on that bus,
  as the U1's and the Creator 5's chips already did for their LIS2DW12s. A simulated chip finds
  the sensor by its select line, whichever bus it is on.
- **The EBB36 (v1.2).** Its ADXL345 is wired to PB12 (select), PB10 (clock), PB11 (MOSI) and PB2
  (MISO), which are the STM32G0B1's SPI2 pins. BTT's sample configuration reads it by software
  SPI on those pins; Klipper's own sample uses the chip's SPI2 under a name that lists the pins
  (`spi_bus: spi2_PB2_PB11_PB10`). Both are imported as the same part on the board's `ACCEL`
  connector. The EBB36's chip is always simulated, and its sensor answers either way.
- **The chips' lines.** In the first simulated run of Sovol's Auto-Calibrate, the main chip shut
  down 53 Hz into the Y sweep ("Move queue overflow"): its emulator had fallen 45 ms behind on a
  busy host, and the moves Klipper sent for places that were about to free up arrived before
  the chip's clock had got there. A chip's UART has held each byte until the machine's time
  reaches the moment it came since 2026-12-03; now so do a simulated chip's USB and CAN lines
  and the emulated STM32F103's USB cable. The emulated Belt test had failed the same way at
  29 Hz (the chip 60 ms behind, host load 15) before that.

**Checked on an SV08** (Sovol's image 2.3.3, chip firmware 7.22, fast heating on, 2026-12-11; host
load 5 to 15 from other work). Both items were chosen from the knob, through the window:

| Run | Chips | `ACCELEROMETER_QUERY` (mm/s²) | Recommended | PSD peaks | Time |
|---|---|---|---|---|---|
| Auto-Calibrate | simulated | 259, -444, 10955 | mzv 52.6 Hz in X, mzv 43.8 Hz in Y | 51.6 / 42.2 Hz | 9 min |
| Belt test | simulated | - | the same; the LCD shows "x 52.6, y 43.8" after the restart | 51.6 / 42.2 Hz | 10 min |
| Auto-Calibrate | emulated | -37, -370, 10457 | mzv 52.6 / mzv 43.8 Hz | 51.6 / 42.2 Hz | 11 min |
| Belt test | emulated | - | the same, and the same on the LCD | 51.5 / 42.2 Hz | 10.5 min |

The model's modes are the defaults, 52 Hz in X and 43 Hz in Y. Klipper's spectrum has bins about
1.56 Hz apart, and the peaks land on the bins at 51.6 and 42.2 Hz, as on the KE (51.5 / 42.1).
Auto-Calibrate ends with `SAVE_CONFIG`, which writes the shaper into printer.cfg as on the real
printer. The Belt test saves the two frequencies in `saved_variables.cfg` (`x_freq`, `y_freq`)
and restarts the firmware, after which a delayed macro puts them on the LCD.

**Checked on a generic printer** (`generic-cb1`: BTT's CB1 image V2.3.4, an Octopus v1.1 on USB,
emulated, and an EBB36 v1.2 on CAN at 1 Mbit/s, simulated; Klipper v0.12.0-125 on both chips;
fast heating on, 2026-12-11). The configuration is a Voron 2.4's with BTT's sample `[adxl345]`
(software SPI on PB10 / PB11 / PB2) and `[resonance_tester] accel_chip: adxl345`. The import
put the sensor on `ebbcan.ACCEL` (12 of the chip's 12 lines on the EBB36's connectors; before,
8 of 12, and the chip fell back to a bare board). `can0` was brought up over adb as BTT's
instructions have the owner do. `ACCELEROMETER_QUERY`: 74, -37, 10917 mm/s². `G28`, then
`SHAPER_CALIBRATE`: zv 51.8 Hz in X, mzv 43.6 Hz in Y, PSD peaks 51.6 / 42.2 Hz, 6 min.
Klipper's form, `spi_bus: spi2_PB2_PB11_PB10`, imports to the same part, but that Klipper's
firmware does not have the bus yet ("Unknown spi_bus"), as on a real EBB36 with that build.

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
| The Nebula Pad's accelerometer | `qemu/hw/mips/x2000_spi_pins.c` (the pad's bus), `qemu/hw/arm/host_accel.c.inc` (the sensor, kept by chip 0's emulator; slowing time while it is read too slowly), `qemu/hw/misc/scribbler_host_spi.h` (the shared file) |
| An accelerometer on a chip's SPI controller | `qemu/hw/arm/stm32_usbfs.c` (the STM32F103's SPI2, and its USB cable held while the chip is behind), `qemu/hw/arm/printer_boards.c` (`board_spi_bus_byte()`), `qemu/hw/arm/klipper_sim_board.c.inc` (a simulated chip's: `sim_spi()`; its USB and CAN lines held: `sim_line_rx()`) |
| Profile format and the hardware-description hook | `host/core/parts/README.md` |
| `scribbler vib` | `host/core/src/vib.rs`, `host/cli/src/main.rs`; the sensors' files: `qemu/hw/arm/printer_boards.c` (`AccelLog`) |
| Profile fitting | `tools/resonance-fit.py` |
| A/B harness | `host/core/src/shaper_ab.rs` (`scribbler shaper-ab`; `tools/shaper-ab.py` calls it) |
| Drivers' phase, disturbances, sensor timing, the export | `qemu/hw/arm/fieldshaper.c.inc` (the emulator's part, the file format), `fieldshaper_model.c.inc` (the terms), `fieldshaper_desc.c.inc` (the profile), `fieldshaper_test.c.inc` (the known answers) |
| Reading the export | `host/core/src/fsx.rs`, `tools/fsx.py` |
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
