# Accelerometers and resonances in scribbler

scribbler emulates 3D printers: the Linux board and every controller chip, running the maker's
firmware unmodified. This page covers the accelerometers. It explains:

- what the emulated sensors measure;
- how close that is to a real printer;
- how to give the model your own printer's resonances;
- how to compare input shapers on an emulated printer.

Status as of 2026-12-06 (release 0.1.20). The project is early, and this page says what was seen
and what wasn't.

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
SPI or I2C exactly as on the real board. Klipper's `ACCELEROMETER_QUERY`, `TEST_RESONANCES`,
`SHAPER_CALIBRATE` and the makers' own self-checks (Creality's input-shaping step) all run unchanged.

| Printer | Sensor | Where it sits |
|---|---|---|
| K1, K1 Max, K1C, K1 SE (and the CFS-C line) | ADXL345 | the nozzle board, on another chip than the motors |
| Creality Hi | 2 x LIS2DW12 | X on the tool head's chip, Y on the bed's chip |
| K2, K2 Pro | LIS2DW12 | |
| K3 | LSM6DSO | also used for its sensorless "knock" homing |
| FlashForge Creator 5 / 5 Pro | LIS2DW | |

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

Settings, on the printer window's **Tweaks** tab:

- **Accelerometers without their noise (less faithful)**: a switch, off by default; it takes
  effect at the next start.
- **Resonance profile**: shows which profile is in use, the model's or your own. Choosing a
  profile file is on the command line for now (`scribbler set ID resonance=FILE`).

Not in the GUI yet: the vibration recorder (`scribbler vib`) and the A/B shaper harness
(`tools/shaper-ab.py`). Both are command-line tools today.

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

It records what the model says the head truly does, not what a sensor reads. It only observes,
and is off unless started.

    scribbler vib ID start [FILE]     # a CSV line each millisecond of the printer's time
    scribbler vib ID stop             # ... and FILE.json, the summary
    scribbler vib ID summary [FILE]
    scribbler vib ID status

Each line holds:

- the printer's time and the host's;
- the factor by which time is slowed;
- the stepped X and Y;
- the head's deviation from them caused by the modes (µm), and its acceleration.

The summary cuts the recording into moves. For each move, and for the whole run, it gives:

- the deviation's RMS and peak;
- the **residual energy** in the 0.2 s after each move (the integral of the deviation squared);
- the frequency it rings at.

Recording costs about 0.4 % of a CPU core (0.7 % with 8 modes) and about 70 KB a second.

### A/B comparisons

    tools/shaper-ab.py GOLDEN --variants none,klipper,custom --repeats 3

For each variant and repeat, one printer at a time, it does the following:

1. Makes a copy of the golden (reference) printer.
2. Calibrates:
   - **none**: shaping off;
   - **klipper**: `SHAPER_CALIBRATE` with its defaults, then `SET_INPUT_SHAPER` with Klipper's
     recommendation;
   - **custom**: your own G-code lines (`--custom-gcode`), or your own command
     (`--custom-cmd "... {id}"`), for example a different calibration tool.
3. Runs the same moves with the recorder on: your G-code (`--gcode FILE`), or a built-in pattern
   of sharp moves with pauses.
4. Deletes the copy.

It reports per variant, over the repeats:

- the calibration's time on the printer and on the host;
- the time factor;
- Klipper's CPU time;
- the moves' residual energy, settling RMS, peaks and dominant frequency.

Options:

- `--set resonance=FILE` tests against your own profile.
- `--set fast_heat=on` speeds up heating.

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
the motors' steps through a shared history.

- It reads that history a constant **4 ms** behind on the K1 family, and **1.25 ms** behind on
  the K3. Each emulator may run up to 3 ms ahead of the host's clock before it waits (250 µs with
  a GD32H737), plus the history's 1 ms tick.
- A step written later than that is applied at once, never lost.
- A constant delay is a pure phase shift, so Klipper's spectra and `SHAPER_CALIBRATE` are
  unchanged by it. Before 2026-12-06 the same skew showed as a jitter of ±3 ms, which is
  broadband noise.

Time in the emulator can slow down when the host computer can't keep up, and every chip slows
together. The step history is kept in the printer's own time, so this does not distort the
measurements.

## Known limits and open questions

- **The default frequencies are guesses.** No printer model ships a measured profile yet.
- **Not compared with a real printer.** All results above are model against Klipper's
  measurement of the model. Comparing with a real K1 is planned.
- **The Hi's sample rate: about 392 a second, as on a real Hi.**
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
  - **Our model's mistake: the overflow count.** In the emulator, Klipper's "overflows" rise
    about 920 a minute per sensor. On the real chip, reading a sample clears the overflow flag
    (ST application note AN5038), and this firmware reads the count right after a sample, so a
    real Hi should show about 0. A fix is planned.
  - To see it on a real Hi: in `klippy.log` during `SHAPER_CALIBRATE`, the `samples size N` lines
    show N around 380-400. Or record with `ACCELEROMETER_MEASURE CHIP=x` for a few seconds: the
    time step in the CSV is about 2.5 ms (it would be 0.625 ms without the bug).
- **The GUI has no controls yet** for choosing a profile file, the vibration recorder or the A/B
  harness; they are command-line tools today.

## Where it lives in the code

| What | Where |
|---|---|
| Resonance model, sensors, step history | `qemu/hw/arm/printer_boards.c` (`ResProfile`; the ADXL345, LIS2DW and LSM6DSO models) |
| Profile format and the hardware-description hook | `host/core/parts/README.md` |
| `scribbler vib` | `host/core/src/vib.rs`, `host/cli/src/main.rs` |
| Profile fitting | `tools/resonance-fit.py` |
| A/B harness | `tools/shaper-ab.py` |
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
