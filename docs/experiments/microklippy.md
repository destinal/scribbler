# microklippy

microklippy is a native Klipper host: it does what Klippy does (reads
printer.cfg, talks to the controller boards, plans the motion and turns it
into steps) without Python. It is written in Rust, licensed under the GNU GPL
v3 like Klipper, and aimed at boards of the ESP32-P4's class: two RISC-V cores
at 400 MHz with a single-precision FPU. Its code is at
[github.com/destinal/microklippy](https://github.com/destinal/microklippy).

Phase 1, a desktop prototype, is done: microklippy connects to a board,
configures it exactly as Klipper does, keeps its clock and homes the printer.
Phase 2, motion, is done too: it prints a real slicer file with the same
steps as Klipper, with pressure advance, input shaping and arcs, on cartesian
and CoreXY printers. This page says why the idea is plausible, how scribbler
serves as the bench, and what has been measured.

## Why it is plausible

- **The heavy parts of Klippy are already C.** Step compression, the move
  queue ordering, the iterative step solver, the serial queue with its
  retransmission and the trigger dispatch for homing all live in Klipper's
  `chelper` library. Python plans and coordinates. A port moves Python's part
  and keeps the algorithms; microklippy's step compression is a line-by-line
  port of `stepcompress.c` and gives the same commands for the same step times.
- **Time in integers, geometry in float32.** Time is a 64-bit count of a fixed
  host tick (1 ns); each board's clock relates to it by integer offsets and
  rates, and the clock synchronisation (Klipper's decaying regression) is done
  in integers. Only positions within one move segment are float32, relative to
  the segment's start; positions between moves are 64-bit integers
  (1e-9 mm). Nothing needs a double-precision FPU, which the P4 lacks.
- **Two cores, one job each.** The motion core owns the board lines, clock
  sync, the trapezoid queue, step generation and compression, the boards' move
  queues and the homing trigger dispatch. It never waits for the planning core
  (printer.cfg, G-code, look-ahead, homing logic, later the network): it reads
  one input queue and answers on another. On the desktop they are threads; on
  the P4 they become tasks pinned to the two cores.
- **The boards stay as they are.** microklippy speaks Klipper's MCU protocol:
  the board's data dictionary read at connect (zlib JSON), Klipper's framing,
  sequence numbers, retransmission and CRC. Any board flashed with Klipper
  works unchanged.

## scribbler as the bench

The question for every step is "does the board receive what it would receive
from Klipper?" scribbler answers it by running both hosts against the same
emulated board and recording the line.

### Klipper's side: a generic Klipper printer and the logic analyzer

Klipper runs where it would on real hardware, inside an emulated printer
computer: a generic Klipper printer on a BigTreeTech CB1 (BTT's CB1 image
V2.3.4 with Klipper v0.12.0-125), driving a BTT Octopus v1.1 whose STM32F446
is simulated with Klipper's own firmware build for it. The printer.cfg is
Klipper's `config/generic-bigtreetech-octopus-v1.1.cfg` with its `serial:`
set to the simulated board's `/dev/serial/by-id` name
(`usb-Klipper_stm32f446xx_3A0028001951303439363932-if00`) and a
`[virtual_sdcard]` added.

    scribbler create octopus generic-cb1 CB1_Debian11_Klipper_kernel5.16_20240319.img \
        cfg=octopus-v1.1.cfg fw.mcu=klipper-octopus-v1.1.bin run=simulated --unproven
    scribbler set octopus outside=off
    scribbler start octopus
    scribbler wait octopus ready --timeout 300

The logic analyzer records the line with Klipper's messages decoded. A
`FIRMWARE_RESTART` makes Klipper reset the board and connect again, so the
capture holds the whole connection, the configuration and the homing:

    scribbler capture octopus start --signals line,endstops,steps,motion
    scribbler gcode octopus FIRMWARE_RESTART
    scribbler wait octopus ready --timeout 120
    scribbler gcode octopus G28
    scribbler capture octopus stop

The decoded messages are in
`$SCRIBBLER_WORK/machines/octopus/captures/TIME/messages.txt`.

### microklippy's side: the same board alone, its line on a socket

microklippy runs on the desktop, so it needs the board without the printer
computer. `scribbler board` does that: it runs one chip of a printer by itself,
from the printer's own description, and serves the chip's serial line on a
Unix socket (or a local TCP port with `--port N`):

    scribbler board octopus
    # Chip "mcu" of octopus is running by itself (simulated).
    # Its serial line: unix:$SCRIBBLER_WORK/machines/octopus/run-board/serial.sock
    microklippy octopus-v1.1.cfg --serial mcu=unix:$SCRIBBLER_WORK/machines/octopus/run-board/serial.sock \
        --log mkl.log -c G28
    scribbler board octopus stop

The printer must be off. The chip runs as the printer has it: simulated, the
Octopus's USB line is moved to a UART for the run; emulated (Klipper's own
firmware build, which talks USB), scribbler enumerates the chip's USB device
and passes its serial data on, as /dev/ttyACM0 would. Both give the same
homing (below). The board's axes start where the printer's do (the
description's `start`), so both hosts home from the same place; each
`scribbler board` starts the simulated machine afresh.

### Comparing

microklippy's `--log` writes its line in the same form as the capture's
`messages.txt`, and its `tools/compare_wirelogs.py` compares the two:

    python3 tools/compare_wirelogs.py messages.txt mkl.log

It checks the configuration command by command; the initial commands; and
for each homing move the trigger set-up (`trsync_start`,
`stepper_stop_on_trigger`, `trsync_set_timeout`, `endstop_home`), the enable
pin, the steps (rebuilt from `queue_step` and `set_next_step_dir` as step
times from the move's first step), how many steps came before the trigger,
the retract, and everything sent after the trigger. Absolute clocks are not
compared: they depend on when each host started its moves.

### Comparing a print

For phase 2 both hosts print the same file. Klipper's printer gets it
uploaded while it is off (`scribbler upload octopus benchy.gcode`), and the
capture runs from a `FIRMWARE_RESTART` to the end of the print:

    scribbler capture octopus start --signals line,steps,endstops
    scribbler gcode octopus FIRMWARE_RESTART
    scribbler wait octopus ready --timeout 180
    scribbler gcode octopus "SDCARD_PRINT_FILE FILENAME=benchy.gcode"
    scribbler wait octopus printing --timeout 120
    scribbler wait octopus print-done --timeout 1800
    scribbler gcode octopus M400
    scribbler capture octopus stop

The `M400` lets the moves still queued run before the capture stops.
microklippy prints the file on the board alone, with
`microklippy octopus-v1.1.cfg --serial mcu=unix:... --file benchy.gcode`.
It can also record its true step times before compression
(`MKL_RAW_STEPS=FILE`) and its move queues (`MKL_TRAPQ_LOG=FILE`).

Three comparisons follow:

- `tools/compare_steps.py` rebuilds each stepper's steps, as the board runs
  them, from both lines.
- With `--raw`, it compares microklippy's true step times with the steps
  Klipper sent.
- `tools/klipper-check --replay` runs microklippy's recorded queues through
  Klipper's own step solver, compiled from Klipper's C, and compares the
  steps.

Klipper's printer should be freshly started, so that both hosts home from
the same place.

## Results so far

On the simulated Octopus v1.1 with Klipper v0.12's firmware, against Klipper
v0.12 on the emulated CB1:

- **Connect, identify, clock sync.** The dictionary is read in 40-byte pieces
  (3236 bytes), the clock synchronised with `get_uptime` and eight
  `get_clock` queries, then one query every 0.98 s. microklippy is ready
  0.43 s after it starts; Klipper took 2.1 s from its reset command to the
  same point.
- **Configuration.** The board reports the same configuration CRC as with
  Klipper, `finalize_config crc=2352425235`: the same 23 commands and 19
  object ids in the same order (steppers, endstops, trsyncs, enable pins,
  heater and fan PWM, ADC inputs), and the same initial commands, including
  the thermistors' ADC limits (`min_value=10757 max_value=32331` for the bed,
  `1503`/`32303` for the hot end).
- **Homing.** G28 takes 13.9 s with microklippy and 14.0 s with Klipper.
  The stepper positions afterwards are the same: X -8000, Y -8000, Z -7800.
  All six homing moves (first and second homing of each axis) match:
  - the trigger set-up commands are identical, apart from absolute clocks;
  - the number of steps before each trigger is the same (8000 and 400 on X
    and Y, 7800 and 2000 on Z);
  - everything sent after each trigger is identical (`trsync_trigger`,
    `endstop_home` stopping, `stepper_get_position`, `endstop_query_state`,
    `reset_step_clock`);
  - step times, from each move's first step, are within 1.6 us of Klipper's
    on the homing moves and within 7.1 us on the retracts, where the
    compressor chose different but equally valid sequences (Klipper allows
    each step 25 us). Each side sent 301 `queue_step` commands for the
    homing, the same number for every move; 255 to 268 of them (depending
    on the run) are identical in interval, count and add.
- **CPU.** One run (connect, configure, G28): 33 ms of processor time over
  14.7 s. Measured per thread in another run: the motion core 21 ms, the
  planning core 5 ms, the line's reader 7 ms.
- **The board emulated.** With the Octopus emulated instead (Klipper's own
  firmware build on scribbler's STM32F446, over USB through `scribbler
  board`), microklippy's homing compares the same with Klipper's: the same
  commands, steps and triggers, step times within 7.1 us.
- **Also working.** G0/G1 through the look-ahead, G4, G90/G91, G92, M400, M84,
  M114, M105 (temperatures read), a second start with the board still
  configured (the CRC checked and the restart commands sent, as Klipper does).

### Phase 2: printing

**What microklippy does now:**

- extrusion with pressure advance and its smoothing;
- Klipper's look-ahead and timing on real slicer G-code;
- G2/G3 arcs, as Klipper's `[gcode_arcs]` does them;
- input shaping (zv, mzv, zvd, ei, 2hump_ei, 3hump_ei);
- cartesian and CoreXY kinematics;
- heaters under PID or watermark control with verify_heater, and fans with
  kick start.

**The bench.** Both hosts print the first three layers of an OrcaSlicer
3DBenchy (about 3200 lines, three minutes) on the simulated Octopus. The
settings are pressure advance 0.04 and shaping mzv at 50/45 Hz, plus four
cartesian variants: no shaping, zv, ei, and mzv with five G2/G3 arcs
before the layers. A CoreXY printer on the
same board prints mzv and no shaping. Klipper's printer uses fast heating,
which changes no step.

**The gate**, agreed with the owner:

- Every stepper takes the same number of steps in the same directions as
  with Klipper. The only allowed differences are forward-back pairs that
  one host's step+dir+step filter cancelled and the other's kept; these are
  listed, and the net position is the same.
- microklippy's true (uncompressed) step times lie within 25 us plus the
  solver difference measured for that move (the next point's bound) of the
  steps Klipper sent. Klipper places each step up to 25 us from its own
  true time, and the two true times differ by the solver difference.
- The step solver alone stays under 1 us of Klipper's own C on the same
  moves, at the 99.9th percentile. Single steps where a stepper is nearly
  still can differ by a few microseconds, which the point above then
  allows.
- A step whose time moves far more than its neighbours' for a
  nanosecond-scale change in the input timing is listed, not failed (added
  2026-12-11). The test is a second replay of the print's move queues
  through Klipper's C, with each shaper frequency scaled by 1.00002, which
  moves the shaper's pulses by up to about 150 ns. Without shaping, the
  moves from that step's move on start 100 ns later instead. A step is
  listed when its time moves by more than 20 us and by more than ten times
  as much as each of its two neighbours'. On microklippy's own queue,
  Klipper's C must still place it within a few microseconds.
- The cost per step says which processors can do it.

**Results**, from the end of homing on, about 650,000 steps a print:

- **Counts and directions** are exact in all seven prints, but for two
  forward-back pairs on X (one in the mzv print, one in the arcs print).
  Klipper kept each pair, less than 1.5 ms apart, and microklippy's filter
  cancelled it.
- **True step times against Klipper's sent steps** are within 25.9 us on
  every stepper of the five cartesian prints and the unshaped CoreXY print.
  The steps the board ran for each host are within 25.5 us of each other.
- **One step listed as nearly still**, accepted by the owner: on the
  CoreXY print with mzv, B belt step 72562 (of 258,196).
  - It is 52.85 us from Klipper's step, where gate 1's bound is 28.8 us.
  - B turns round there and crosses the same step boundary twice, 15.8 ms
    apart, while x and y, shaped at different frequencies, nearly cancel.
  - With shaper_freq_x scaled from 50 to 50.001 Hz, it moves by 83.1 us,
    against 3.1 and 0.13 us for its neighbours.
  - On microklippy's own moves, Klipper's C places it within 3.8 us. So the
    difference comes from the move times (double precision in Klipper, whole
    nanoseconds in microklippy), not from the solver.
- **The solver alone.** Replayed through Klipper's C, every print's queues
  give identical counts and directions, with a 99.9th percentile of at most
  0.47 us.
  - The worst single steps are 3.9 us at an X reversal, 1.1 us on the
    extruder, and 20 us on CoreXY belt steps 12 to 52 ms apart (under 0.002
    of a step).
- **Time.** Both hosts print each file in about 180 s without a stall.
  microklippy's motion core used 0.5 to 1.1 s of processor time per print
  on the desktop.

**Cost.** The step solver and compressor, run under QEMU's user-mode
emulators, take this many instructions a step on cartesian X with mzv
(solver + compressor):

- ESP32-P4 (riscv32imafc): 926 + 196;
- RP2350 (Cortex-M33): 884 + 230;
- ESP32-S3 (Xtensa LX7): 1350 + 207.

All three have a single-precision FPU and none for double precision. At 1.2
to 2.0 cycles an
instruction, one P4 core manages 178,000 to 297,000 shaped steps a second
(137,000 to 228,000 on a shaped CoreXY belt), against the 50,000 or so a
fast printer needs. The RP2350 and the S3 manage 49,000 to 128,000, which
is enough but leaves little room once shaping is on. microklippy's README
has the full table, the per-chip estimates and how good they are.

Not done yet: more than one board, probes and bed meshes, sensorless homing,
TMC drivers, macros, a network API, the P4 itself.

## Next phases

microklippy's `docs/roadmap.md` has them:

- printer features: probes, TMC drivers, several boards, macros;
- the ESP32-P4 itself;
- a light web interface;
- a Raspberry Pi Pico 2 side target;
- stock vendor printers;
- a Klipper Proxy.

## Trying it

    git clone https://github.com/destinal/microklippy
    cd microklippy
    cargo build --release
    cargo test --workspace

Then set up the bench above and run `target/release/microklippy` against it.
The repository's `docs/testing-with-scribbler.md` repeats the steps.
