# microklippy

microklippy is a native Klipper host: it does what Klippy does (reads
printer.cfg, talks to the controller boards, plans the motion and turns it
into steps) without Python. It is written in Rust, licensed under the GNU GPL
v3 like Klipper, and aimed at boards of the ESP32-P4's class: two RISC-V cores
at 400 MHz with a single-precision FPU. Its code is at
[github.com/destinal/microklippy](https://github.com/destinal/microklippy).

Phase 1, a desktop prototype, is done: microklippy connects to a board,
configures it exactly as Klipper does, keeps its clock and homes the printer.
This page says why the idea is plausible, how scribbler serves as the bench,
and what has been measured.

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
        cfg=octopus-v1.1.cfg fw.mcu=klipper-octopus-v1.1.bin
    scribbler set octopus outside=off
    scribbler hw octopus run mcu simulated --unproven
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
computer. scribbler's emulator can already do that: `printer-boards` runs one
chip of a printer's description, a simulated chip takes its firmware file
with `sim=`, and the first `-serial` is the chip's line. The description is
the printer's own `printer.json`; the only change is the chip's `serial`,
from its USB name to a UART, so that the simulated chip speaks on that
`-serial` instead of a USB cable:

    mkdir bench && cd bench
    python3 -c 'import json, sys
    d = json.load(open(sys.argv[1]))
    d["mcus"][0]["serial"] = "/dev/ttyS0"
    json.dump(d, open("printer.json", "w"), indent=1)' "$SCRIBBLER_WORK/machines/octopus/printer.json"
    cp ../klipper-octopus-v1.1.bin mcu.bin
    qemu-system-arm -display none -icount shift=3,sleep=on,align=on \
        -M printer-boards,desc=printer.json,chip=0,world=world,sim=mcu.bin \
        -serial unix:mcu.sock,server=on,wait=off -serial null -monitor none &

`qemu-system-arm` is scribbler's own build (`scribbler where --tools` shows
where it is). The board's axes start where the printer's do (the
description's `start`), so both hosts home from the same place, and the
`world` file holds the simulated machine. Then:

    microklippy octopus-v1.1.cfg --serial mcu=unix:bench/mcu.sock --log mkl.log -c G28

Stop the emulator by its process id when done, and delete `world*` before
starting it again so the axes start from the beginning.

The same works for any chip scribbler simulates on a UART line; for an
emulated chip, `-kernel FIRMWARE` replaces `sim=`.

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
- **Also working.** G0/G1 through the look-ahead, G4, G90/G91, G92, M400, M84,
  M114, M105 (temperatures read), a second start with the board still
  configured (the CRC checked and the restart commands sent, as Klipper does).

Not done yet: heater and fan control, extrusion, more than one board,
kinematics other than cartesian, probes and sensorless homing, TMC drivers,
input shaping, a network API, the P4 itself.

## Next phases

1. **Motion, the go/no-go.** Step generation for every kinematics, input
   shaping, pressure advance and step compression, compared with Klipper's
   steps on long prints, and timed: the motion core must keep up on a P4 core.
2. **Printer features.** Heaters, fans, probes, TMC drivers, several boards,
   macros.
3. **The ESP32-P4.** The no_std crates on the board, the two cores as tasks,
   the boards on its UARTs, USB and CAN.
4. **The web UI.** A Moonraker-compatible API, so that Mainsail and Fluidd
   work as they are.

## Trying it

    git clone https://github.com/destinal/microklippy
    cd microklippy
    cargo build --release
    cargo test --workspace

Then set up the bench above and run `target/release/microklippy` against it.
The repository's `docs/testing-with-scribbler.md` repeats the steps.
