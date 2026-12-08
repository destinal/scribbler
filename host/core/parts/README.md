# The parts library

This folder is the library a printer's hardware file draws on: chip families, boards, part types
("devices"), kits and whole-printer templates. It is compiled into the program.

**The reference for the hardware file and for every key of the library's files is
[docs/hardware-file.md](../../../docs/hardware-file.md).** The same keys are in the JSON Schema
files in [`host/core/schema/`](../schema/), which editors can use. This page covers only what
concerns the library itself: its layout, its rules, and what each template needed.

`scribbler parts [kind]` lists the library.

## Layout

```
chips/<family>.json              a chip family: pins, analogue inputs, peripherals
boards/<maker>/<board>.json      a board: chips, on-board parts, connectors
devices/<kind>/<name>.json       a part type: signals, parameters, how it is simulated
kits/<maker>/<kit>.json          parts that are added together
printers/<maker>/<model>.json    a template: a whole machine
```

## Rules for every file

- One definition per file, JSON without comments.
- `id` is the path under the kind's folder without `.json`: `boards/creality/k1-mainboard.json`
  is `creality/k1-mainboard`.
- `sources` says where the figures come from. It is required.
- `rev` is a whole number. Raise it whenever the file's meaning changes (a pin corrected, a
  default changed), not for spelling or `about` text. Printers keep the revision they took in
  their lock, and are offered the newer one.
- Only keys the schema has. A new key goes into `src/hw/netlist/schema.rs` first, with a line in
  docs/hardware-file.md.
- One form (`src/jsonfmt.rs`): two spaces of indentation, keys in their order, an array of plain
  values on one line when it fits in 120 columns, a newline at the end.
  `SCRIBBLER_FMT_JSON=write cargo test -p scribbler-core json_files` rewrites a file into it.
- A file added here is added to `src/hw/library_files.rs` too.

## Tests that hold the library

| Test | What it holds |
|---|---|
| `library_files_listed`, `library_is_valid` | Every file is compiled in and passes the library's own checks. |
| `every_library_file_keeps_to_its_schema` | Every file has only the keys and kinds of values its schema allows. |
| `the_schema_files_are_the_reader_s_key_lists` | The schema files equal what the reader checks. `SCRIBBLER_WRITE_SCHEMA=1 cargo test -p scribbler-core schema` writes them anew. |
| `every_shipped_template_reads_without_a_word` | Every template passes the strict check with no message. |
| `json_files_are_in_their_form` | The one form above. |
| the `..._byte_for_byte` tests in `src/hw/netlist/tests.rs` | Each template still gives the `printer.json` its model had before. |

## Where a template's figures come from

A template says where its figures come from with `marks` (see the reference). The shipped
templates mark as `"from-config"` what is the firmware's tuning rather than measured hardware:
each joint's `mm_per_rev` (Klipper's `rotation_distance`), each joint's `range`
(`position_min`, `position_max`) and each end switch's `at` (`position_endstop`). A figure nobody
measured is `"guessed"`.

## Notes on the templates

What each template needed, in the order they were made. Notes on how the format itself came
about are in [docs/hardware-file-history.md](../../../docs/hardware-file-history.md).

### Since phase 5: the K1C, the second template (`printers/creality/k1c.json`)

What the K1 family's boards and the bridge gained for it (each a rule of `bridge.rs`, gated by
`desc-k1c.json` and `full-k1c-stock.json` byte for byte):

- **Several chip boards**: `k1-mainboard` (mcu), `k1-nozzle-board` (nozzle), `k1-bed-board` (bed),
  each with its `HOST` connector joined to a UART connector of the host board `k1-x2000`. The
  connectors are the K1C's; where a sibling differs it is said on the connector (`note`).
- **A line between two chips is a net** of two connectors of type `"line"`
  (`{"join": ["main.PROBE_SYNC", "bed.PROBE_SYNC"]}`): the description's `"wire"`. One today.
- **A joint the frame stops**: `"hard_stops": true`, its `"range"` where the frame is - an X or Y
  joint like that with no end switch is the description's `"travel"` and `"sensorless"`.
- **A thermistor that senses no heater**: the chamber's with `"mount": {"body": "chamber"}`, else
  one of `"thermistors"` (it feels the room), named by the last word of its `"cfg"`.
- **Load cells under the bed**: `"mount": {"body": "bed", "at": [x, y, 0]}` gives each its place.
- **`fan/fan-tach`** on a connector of type `"fan-tach"` (gate, tach): a `"fans"` entry.
  **`accel/adxl345`** on one of type `"spi-soft"` (cs, clk, mosi, miso), its parameter `axes_map`
  in Klipper's wording. **`driver/tmc2209`** on board, with `uart_tx` where the UART has two pins.
- **The "guesses"** follow the machine: frame stops, the file's `"notes"`, gauges, fans' signals.
- **The config check's table** (`lint-klipper.json`) gained `multi_pin`, `temperature_sensor`,
  `adxl345` (with `axes_map`), Creality's `fan_feedback` and all of `prtouch_v2` (four gauges, the
  line's two ends), the check `sensorless`, and `"not_compared"` (printed by `hw ID lint --all`).

### The rest of the K1 family and the CR-10 SE (`printers/creality/k1.json`, `k1-se.json`, `k1-max.json`, `cr10-se.json`)

- **K1, K1 SE, K1 Max** are the K1C's machine on the same four board files, with what their own
  stock configurations say: the K1's belts move 72 mm a turn; the K1 SE has no chamber
  thermistor, chamber fan or auxiliary fan (their sockets stay free); the K1 Max is 300 mm, its
  bed's heater is on the raw pin `main.mcu.PC8` (the board's `HEATER_BED` is the others' PB10)
  and its four gauges are plugged into `STRAIN3..STRAIN0` (its configuration numbers the same
  four sockets the other way round). No new bridge rule. Gates: `desc-k1.json`, `desc-k1se.json`,
  `desc-k1max.json`. The CFS-C firmware's K1s (`k1c-cfsc`, `k1max-cfsc`) have templates of their
  own: to that firmware they are other machines (a wiper, another probe's figures, no fan signals).
- **CR-10 SE**: the Nebula Pad (`UART1`, `UART7`) with `cr10se-mainboard` and `cr10se-toolhead`,
  which gained connectors and on-board TMC2209s. One new rule: **a gauge on an analogue input**
  (`load-cell/analog` on a connector of type `"analog"`): a `"gauges"` entry with the chip's
  channel instead of an HX711's two lines, 20000 of 4095 a millimetre, and its guess. The check's
  table gained `[prtouch_v2] pres0..3_adc_pins`. Gate: `desc-cr10se.json`.

### The Creator 5 and Creator 5 Pro (`printers/flashforge/creator5.json`, `creator5-pro.json`)

Four chips on four boards (`boards/flashforge/creator5-mainboard`, `-eboard`, `-heaterboard`,
`-levelboard`) behind the X2600's UARTs, as OpenCreator's configuration for these printers has
them (the pins and figures are that configuration's; where a part physically sits is said to be
unknown in the board's note where it is). The plain Creator 5 is the Pro without the chamber's
heater, thermistor and fans. What the family needed, each a rule of the bridge or a key of the
format:

- **A board's chip may name its firmware file and its wiring**: `"firmware": {"file":
  "eBoard.hex"}` (that file of the printer's `fw/`, not a prefix) and `"wiring": "creator5"`
  (the description's `"board"`).
- **Motors the chip drives itself** (`driver/gd32-mclib`, interface `"in-chip"`, the motor a
  `motor/mclib-stepper` with its resistance, inductance and back-EMF figure): the axis entry's
  `in_chip`, `enable`, `motor {...}`; the current is the firmware's (`[mclib stepper_x]
  run_current`, read at each start as microsteps are).
- **An axis with an end switch and a frame** (`"hard_stops": true` beside an endstop part):
  `travel` and `frame_give` are carried and the axis is not homed against the frame.
- **Further hot ends** (a second to fourth `heater/hotend` with its thermistor): `"hotends"`.
  **A further heater** (`heater/generic`, rule "heater"): `"heaters"`, by its `role`.
- **A tool changer**: `mechanics.changer` (`"model": "carriage-lock"`, the lock's motor, switch,
  hold and stroke, each holder's place and its two switches) with `mechanics.tools[].nozzle`
  (each nozzle's offset) gives `"docks"`. The offsets are calibration figures (below): read from
  the configuration at each start. The holders' places are hardware (since the templates' rev 3:
  see the amendment below).
- **Switches** (`sensor/switch`, rule "switch": the door and the lid by where they are mounted),
  **analogue monitors** (`sensor/c5-monitor`, rule "monitor": `c5_sense`), **the probe**
  (`probe/c5-pin`, rule "probe", its coil a second signal) and **the calibration cup**
  (`probe/c5-level-cup`, rule "fixture"), **an accelerometer on a hardware bus** (`accel/lis2dw`:
  `"accels"`).
- The four extruders are four motors on ONE driver socket of the eBoard (`"shared": true`): the
  firmware reaches four TMC2209s on the same step, direction and UART lines; one is the axis,
  all four are in `"drivers"`.
- Not carried, and said: the fans (none has a speed signal).

The check's table gained `[board_pins]` aliases (a pin written by the configuration's own name),
`"also"` (a key content with parts of another rule), and the sections `manual_stepper`,
`heater_generic`, `probe`, `gcode_button`, `hd_home`, `lis2dw`, `heater_fan_throttled`; a part
whose own section names no pin (the firmware has the pin in its code) is not reported as unused.
Gates: `desc-c5pro.json`, `desc-c5.json`.

### The T113 family, first part: the Hi, the K2 and the K2 Pro (`printers/creality/hi.json`, `k2.json`, `k2-pro.json`)

Their board files (`hi-t113`, `hi-mainboard`, `hi-toolhead`, `hi-bed-board`; `k2-t113`,
`k2-pro-t113`, `k2-mainboard`, `k2-toolhead`) gained connectors, on-board drivers and what is
known but not modelled, from Creality's stock configurations. What these machines needed:

- **A chip with no firmware of its own** (the Hi's chip under the bed): the board's chip says
  `"stand_in": {"of": "nozzle", "cfg_name": "bed_mcu"}`; where the package has no file for it,
  that chip's firmware runs in it (`"stand_in"`, `"cfg_name"` and the guess, as cfg.rs).
- **Motors with a controller of their own** are `motor/closed-loop` on a `driver/standalone`
  socket (steps and a direction; no driver chip of the board's). One whose controller hangs
  behind the chip that steps it (the K2's extruder) names its parameter file (`"behind"`), which
  becomes that chip's `"behind"`. The controllers on the printer computer's own RS-485 line and
  the filament boxes are not parts yet (phase 7).
- **A motor's "stalled" line as the end switch** (`endstop/motor-stall`, the K2's X and Y) and
  **the filament cutter's lever** found by such a line (`filament/cutter-lever`: `at`, and with
  the lever at the low end `below`, `end`) - on the K2 both on the same connector (`"shared"`).
- **A switch read through a line** (`"via": "head.SWAP"` on the part): the Hi's X switch is on
  the tool head, whose chip copies it onto the trace to the mainboard while X is homed
  (`[io_remap]`); the firmware, and today's runtime, read it at the trace's other end.
- **A CS1237 gauge** (`load-cell/cs1237`, `[prtouch_v3]`; `read_as` "hx711" where the firmware
  reads it so), **Z limit barriers** (`sensor/z-limit`, `[z_align]`), **a speed signal with no
  fan's pin known** (`fan/tach-signal`), **the nozzle wiper** (`mechanics.wiper`), **chamber
  fans** (a `[temperature_fan]` fan mounted in the chamber, on a machine with a chamber heater),
  **an LIS2DW12 on a software bus** (`accel/lis2dw-soft`).
- The K2 Pro's one chamber thermistor is two parts on one socket (`"shared"`), because the
  configuration reads it twice with two curves: `chamber_temp` (the chamber's) and
  `chamber_heater_temp` (the chamber heater's, `thermistor/ntc-100k-mgb18`).

Acknowledged in the templates (`"ack"`, each with its reason in `"sources"`): the Hi's three
`[filament_switch_sensor filament_sensor_3..5]` on pins that are other things; the K2s' own
thermistor tables for the hot end and the bed (the simulated thermistors follow them: "thermistor_tables",
read from the configuration at each start); the K2
Pro's `[fan_feedback] fan0_pin` with two pins. The check's table gained `prtouch_v3`,
`motor_control`, `z_align`, keys that hold several pins (`"each"`) and keys the table names
although they do not end in "pin"; `io_remap` is not checked. Gates: `desc-hicfs.json`,
`desc-k2-stock.json`, `desc-k2pro-stock.json` (stock printers' own printer.json).

### The SPARKX i7 (`printers/creality/sparkx-i7.json`)

Its four board files (`i7-t113`, `i7-mainboard`, `i7-toolhead`, `i7-bed-board`) gained
connectors and on-board drivers from Creality's stock configuration. Two things are new:

- **The X switch is on the tool head and copied by that chip's own firmware** onto the line to
  the mainboard, as on the Hi (`"via": "head.SWAP"`) - but today's runtime puts the i7's switch
  at the switch itself and lets the firmware carry it across: `"set": {"via_read": "switch"}`
  (the default, `"line"`, is the Hi's: read at the line's far end).
- **The cutter's lever is found by the X driver's DIAG output** (`[limit_pos_detect]`): the
  `filament/cutter-lever` part is on `main.X_DIAG`, the same pin as the driver's `diag`
  (`"shared"` on the motor and the cutter), with `said_by` "driver".

Acknowledged in the template: `[heater_fan hotend_fan]` is written inverted, and cfg.rs
describes that fan as on with the pin high; the template says what a printer following its
printer.cfg gets today. Gate: `desc-i7-stock.json` (a stock printer's own printer.json).

### The K1 Max on the CFS-C firmware line (`printers/creality/k1max-cfsc.json`) and a part's word on its driver's lines (`"driver"`)

The CFS-C line (1.1.0.27) is another firmware on the K1 Max's three boards, so its template uses the
K1 Max's board files and differs in the parts and mechanics: X and Y at 40 mm a turn, X from -9.5,
`[prtouch_v3]` reading the bed's four HX711s (`load-cell/cs1237` with `"read_as": "hx711"`, on raw
pins of the bed's chip, numbered the other way round), a nozzle wiper, `[temperature_sensor chassis]`
on the chamber socket, no fan with a speed signal, the mainboard's fan switched with the hot-end fan.
It is the default for a new `k1max-cfsc` printer (the owner's decision).

X's and Y's mm a turn are in the template's `"calibration"` block (read from `[stepper_x]` /
`[stepper_y] rotation_distance` at each start; 40 is the fallback): this firmware ships two
configurations, printer.cfg at 40 mm a turn and printer0.cfg at 72, and changes the active one
itself - the golden printer was described at 40 at its last start and has 72 in its storage since.
The block's name is narrower than its use: it is for any figure the printer's own configuration
decides and a start must follow.

**`"driver"` on a motor part** is the part's own word on a line of its on-board driver, where this
printer's firmware is configured to use the driver otherwise than the board file has it:
`"driver": {"diag": "main.mcu.PB12", "uart_tx": null}` - a raw pin of any chip of the machine
(`board.chip.PIN`), or `null` for a line it does not use. The board file stays the board. Here:
`[tmc2209 extruder]` has `uart_pin: nozzle_mcu:PB11` alone (one wire) and `diag_pin: ^PB12` with
no chip named, which Klipper reads as the **mainboard's** PB12 - the X driver's DIAG line. That
is Creality's configuration as shipped, likely their mistake; cfg.rs reads it faithfully and the
template says the same, with `"shared": true` on the extruder and on stepper_x (one pin under two
parts is an error otherwise). A line the driver has not, or a pin that is none, is an error.

The config check: Creality's `[creality_extra_endstop]` takes the word `None` for "no further end
switch"; that is not reported as a pin the chip lacks. Against the golden printer k1max-cfsc-stock
the template is clean (71 pins and figures agree; X's and Y's mm a turn are listed as read from the
configuration at each start, not compared - the check does not report the 72 of a start that found
printer0.cfg's figures as wrong). The K1C on this line has its own template (below).


### An accelerometer's resonance profile (`set.resonance`, `src/resonance.rs`)
Every accelerometer type (`accel/adxl345`, `accel/lis2dw`, `accel/lis2dw-soft`) takes the
parameter `resonance`: how what the sensor rides on rings, mode by mode, for the emulator's
model (qemu/hw/arm/printer_boards.c, `ResProfile`). It goes into the description's `"accel"` or
`"accels"` entry as `"resonance"`; none (the default) leaves the model as it was: one mode on
each axis the sensor feels, at `resonance_hz` (else 52 Hz in X, 43 Hz in Y), damping 0.07.

```json
"accel": {"is": "accel/adxl345", "on": "nozzle.ACCEL", "set": {"axes_map": "x,-z,y",
  "resonance": {"modes": [
      {"hz": 48, "damping": 0.07, "drive": [1, 0, 0], "sense": [1, 0, 0]},
      {"hz": 120, "damping": 0.04, "drive": [1, 0, 0], "sense": [0.5, 0.2, 0], "base": "head",
       "grid": {"x": [0, 220], "hz": [1, 0.92]}}],
    "sources": ["resonance-fit.py on TEST_RESONANCES recordings of a K1C, 2026-12"]}}}
```

| Key of a mode | What | |
|---|---|---|
| `hz` | its frequency, 1 to 5000 Hz | required |
| `damping` | ratio of critical, 0 to 0.95 | 0.07 |
| `drive` | [x, y, z] (or [x, y]): how much of the printer's motion along each axis drives it | required |
| `sense` | [x, y, z] (or [x, y]): how it shows on the sensor along the printer's axes (the chip's own follow from axes_map) | required |
| `base` | `steps`: it hangs on the belts and follows the stepped position (the sensor feels the head's own acceleration at low frequencies); `head`: it rings on the head, driven by the `steps` modes' acceleration (no steady cross-talk) | `steps` |
| `grid` | `{"x": [mm...], "y": [mm...], "hz": ..., "damping": ..., "gain": ...}`: multipliers at those places, rows by Y and columns by X (a plain list when the grid goes one way), bilinear between, held beyond; at most 8 points each way | none |

At most 8 modes. The profile also takes `sources` (a list of texts) and `about`. A wrong
profile is refused when the printer starts, by its path (`parts.accel.set.resonance.modes[1].hz:
...`). A SHIPPED template carries one only from measurements of a real printer of that model,
with `sources` and `marks: {"resonance": "measured"}` (`resonance::tests::shipped_profiles_are_measured`);
none does today. The user's own goes in the printer's hardware.json, or, for any printer, in the
setting `resonance` (`scribbler set ID resonance=FILE`, a file of the profile or of
`{"resonance": profile}` as tools/resonance-fit.py writes it; `resonance=model` takes it away),
which comes before the hardware file's. Both are opt-in and shown among the tweaks.

### The last stock models

Each gate is the installed program's `describe` of the model's stock configuration with the
model's hints, and its guesses, byte for byte (the fixture `src/testdata/hw/desc-*.json` each
template's sources name; the hints are in the templates, as for the others).

- **Ender-3 V4** (`printers/creality/ender3-v4.json`): a tool head of its own
  (`boards/creality/v4-toolhead`: its fans are on the i7 head's pins, not the Hi's), the cutter's
  switch (`filament/cutter-switch`, rule "cut-switch": `cut_switch`, `cut_switch_high`), a
  filament switch that is high with filament in it (`"present": "high"`: `held_high`), the Hi's
  bed board as the stand-in it is. The cutter's lever with `"below": false` and an `"end"` says
  where X meets the frame at its low end.
- **SPARKX i8 on the i7's boards** (`sparkx-i8.json`): `i8-toolhead` in format 3; its filament
  selector (`filament/i8-selector`, rule "selector": the disc's codes and the lights' level) and
  four filament switches.
- **SPARKX i8 on its own board** (`sparkx-i8-own.json`): the T113's own RISC-V core drives the
  motors and reads the bed (`i8-t113`'s chip with `"core": true`). **A core chip** is sorted last
  among the chips (the others keep their numbers), written as the description's `"core"` and named
  in `"absent"`; whatever is on its pins is not simulated yet - an axis's step, direction and switch
  there are none, a part there is left out and reported, a line to it is left out. Its serial line
  is a net inside the host board (`host.UART5` to `host.CORE`). `i8-own-toolhead` is the head this
  board is configured with (the heater switched low, the switches and selector lines otherwise).
  The config check takes any pin of a core chip (the library does not list them).
- **Sovol SV08** (`printers/sovol/sv08.json`): **four Z motors** lifting the gantry's corners
  (`mechanics.kinematics.z_motors`: `[{"motor": part, "at": [x, y]}]`, the first the axis's own;
  `gantry_points`: the configuration's leveling points, as cfg.rs writes them), a probe beside the
  nozzle (its `mount.at`: `probe_offset`), the nozzle's pressure switch on the bed
  (`probe/sv08-pad`, rule "pad"), thermistors with the configuration's own table
  (`thermistor/table`, param `points`: `thermistor_tables`), a light strip (`led/ws2812`, rule
  "led": `leds`), the screen and its knob (`display/uc1701`, rule "display": `lcd`, its beeper the
  machine's `sound/buzzer`), an ADXL345 on a hardware SPI controller (`accel/adxl345-spi`:
  `accel_spi`), fans whose section names their speed signal (`fan/fan-tach` `"paired":
  "configured"`: no guess) and their pulses a turn (`"ppr"`). The host's lines to the two chips are
  USB connectors (`"type": "usb"`, the device as Sovol's start script writes it at the
  printer's first start: udev's by-id name with the emulated chip's number; the stock image's
  `/dev/ttyACM1` and `/dev/ttyACM0` are what a never-started SV08 has).
- **Snapmaker U1** (`printers/snapmaker/u1.json`): **one board definition used four times**: a
  board instance names its chip as the printer does (`"chips": {"e0": {"name": "e1"}}`; a chip is
  found by either name, two chips of one name are an error). **Drivers on an SPI controller**
  (`driver/tmc2240`, interface "spi", `set: {"spi": 2}`: `{"cs", "spi", "diag", "diag_low"}`).
  **Docks along the back** (`mechanics.changer` `"model": "docks-back"`: each dock's `at`, its
  signed `latch` travel and `retract`; `"hole"`: the bed's calibration hole; each tool's `motor`
  and `nozzle` offset), the nozzles' coils (`probe/u1-nozzle-coil`, rule "coil": `coils` and the
  docks' `hz_per_mm`), the mains watch and the heads' power-loss lines (`power/u1-mains-watch`,
  `power/u1-power-line`: `mains`), the feeders' wheels (`filament/u1-feeder`, rule "feeder", on
  a connector of type "feeder": `feeders`), the docks' and heads' analogue sensors
  (`sensor/u1-park-detector`, rule "park", `senses` dock / carriage / latch / filament: `analog`),
  Z stopped by the frame's bottom (`joints.z.frame_at`: `z_stall_at`); an accelerometer in a
  carried head says which head (`"head"`). A part's head is the dock whose tool rides on the part's
  mount body, or the tool its `"tool"` names.
- **K3** (`printers/creality/k3.json`): the K2's way for the extruder (a closed-loop drive with
  its controller `"behind"` the tool head's chip), the Creator 5's for the motors the mainboard's
  chip drives itself (their stall lines `stall` on the drivers), and: **a nozzle changer**
  (`mechanics.changer` `"model": "nozzle-rack"`: the rack's places with their switches, the head's
  switch, the clamp's switch and motor and travel, `front`, `slot`, the calibration buttons:
  `changer`), **the PCF8574** on two pins (`io/pcf8574`, rule "i2c", on a connector of type
  "i2c-soft": `i2c`), **the eddy sensor** (`probe/k3-eddy`, rule "eddy", its `mount.at`: `eddy`),
  **where the filament cutter stops the head** (`mechanics.cutter_stop`: `x_stop`), the
  LSM6DSO on a software bus. The config check takes a motor's own stall bit (`[stepper_x] endstop_pin
  PJ7`) or a switch of the section's own (the clamp's, `[extruder] endstop_pin`) as the section's
  end, and leaves Creality's `[heater_chamber]` alone (its `outer_loop_fan_pins` names fan
  sections, not pins).
- **K1C on the CFS-C line** (`printers/creality/k1c-cfsc.json`): the K1 Max CFS-C template with the
  K1C's figures and its bed heater on the mainboard's own `HEATER_BED`; one configuration (no
  printer0.cfg), so no `"calibration"` block. No golden printer: its gate is the configuration from
  the CFS-C package with the K1 Max CFS-C golden's chip firmware (the same package).

With these every model of `scribbler models` has a template (the OpenCreator from Scratch variants
of the Creator 5 and 5 Pro are their base models' machines, `variant_of`).

## Format 1 (being retired)

Everything below describes **format 1**, the first machine file (`"format": 1`: parts with `sim`
blocks, made from a printer's `printer.cfg`). No shipped printer runs from it. It is still read
by the tools that convert old printers and by `scribbler hw import`, and the library files still
carry its keys (`pins`, `soldered`, `slots` on boards; `machine_kinds`, `pins`, `interface`,
`drive` on devices). Do not use it for new work. The code stays until the retirement is done.

The three key tables below are from that time. The chip table is still right (chip files did not
change with format 3); for boards and devices, the reference lists today's keys.

### How it began

Printers from parts, phase 1 (the design: `hw-config-design.md` in the work folder). A printer's
hardware is a **machine file** (`machines/ID/hardware.json`) made of **parts** from this library:
chip families, boards, devices. The code is `host/core/src/hw/`; `scribbler parts [kind]` lists
the library, `scribbler hw ID` shows a printer's machine file as a tree, `scribbler hw ID check`
validates it.

In phase 1 nothing visible changes: the machine file is made from what describes a printer today
(cfg.rs's description of its printer.cfg, the model's hints, its settings and attachments), and
printer.json is made back from it **byte for byte** (the gate: describe-all, the golden printers).
The simulator's tables (BoardDesc, World) are not changed until phase 2.

Every file is JSON, one part per file. A file's `id` is its path under its kind's folder without
`.json` (`chips/gd32f303.json` is `gd32f303`, `boards/creality/k1-mainboard.json` is
`creality/k1-mainboard`, `devices/driver/tmc2209.json` is `driver/tmc2209`). Every file says
where its figures come from (`sources`). A file added here is added to
`src/hw/library_files.rs` too (the files are compiled in; a test fails when one is missing), and
the library test validates every file against the schemas below. The files are in one form
(`src/jsonfmt.rs`: two spaces of indentation, keys in their order, an array of plain values on one
line when it fits in 120 columns, a newline at the end), as `scribbler hw` writes machine files;
a test fails on a file that is not, and `SCRIBBLER_FMT_JSON=write cargo test -p scribbler-core
json_files` rewrites it. A machine file may have `//` comments: they are read past.

### Chip families: `chips/<family>.json`

| key | | |
|---|---|---|
| `schema` | `"chip"` | required |
| `id`, `name`, `about` | the family as printer.json names it (`gd32f303`), what it is called | |
| `core`, `clock_hz` | `"cortex-m4"`, 120000000 | |
| `ports`, `pins_per_port` | `"A-G"` or `"A-D,F"`: the GPIO ports; 16 | or `pins`: a list of pin names for a chip not named by ports |
| `virtual_note` | a port a firmware uses that the chip does not have (the K3's motor port J) | |
| `adc` | `{"PA0": 0, ...}`: each analogue input pin and its channel **as the simulator numbers it** (cfg.rs) | |
| `peripherals` | `{"usart0": {"tx": ["PA9", "PB6"], "rx": [...]}, "spi0": {...}, "i2c0": ..., "can0": ..., "usbd": ...}`: each signal and the pins it can be on | |
| `emulator` | `{"program": "qemu-system-arm", "machine": "printer-boards", "family": ..., "model": the C file}` | required |
| `simulated` | true where the simulated chip (klipper_sim) has a model of this family. Not kept by hand: `simchips::family_simulated` says it, the library takes it from there when it loads, and a test holds the files to it. Whether one chip can be simulated (its port, its firmware) is `simchips::can_simulate`'s. The GD32H737 is false: only the Creator 5's has a model | |
| `klipper_mcu` | the firmware dictionary's MCU names that mean this family | |
| `sources` | datasheets, the code that numbers its pins | required |

### Boards: `boards/<maker>/<board>.json`

| key | | |
|---|---|---|
| `schema` | `"board"` | required |
| `id`, `name`, `about` | | |
| `chips` | `[{"id": "mcu", "family": "gd32f303"}]` (a SoC's own core: `"core": true`) | required, except a host board |
| `host` | `{"board": "t113", "variant": "k2"}`: a host board (the SoC that runs Linux and Klipper) and its boards.json entry, which keeps its emulator and machine options | host boards only |
| `fits` | `[{"model": "k1c", "chip": "mcu"}]`: the models (models.json ids) whose chip of that name sits on this board | |
| `connectors` | `{"X-STOP": {"pins": {"signal": "PA5"}}, "BLTOUCH": {"pins": {"control": "PC13", "signal": "PC14"}}}`: connectors as printed on the board, their pins by signal | where known |
| `labels_known` | false where the board's printed labels are not known yet (then `connectors` is empty and parts are wired by the chip's pin names) | |
| `pins` | `{"PA5": {"uses": ["stepper_x stop (k1, k1c)"]}}`: what the models' stock configurations put on each pin | |
| `soldered` | `[{"part": "driver/tmc2209", "for": "stepper_x", "pins": {"tx": "PB12", "rx": "PB12", "diag": null}}]`: parts fixed on the board | |
| `power` | `{"in_v": 24}` | where known |
| `firmware` | how its firmware is built (the CAN tool head: `tools/build-klipper-can.sh`) | |
| `sources` | the vendor's pin diagram, the stock printer.cfg it was read from | required |

### Devices: `devices/<kind>/<device>.json`

| key | | |
|---|---|---|
| `schema` | `"device"` | required |
| `id`, `kind`, `name`, `about` | `kind` is the folder: motor, driver, heater, thermistor, fan, led, io, display, sound, accel, probe, load-cell, board, endstop, filament, sensor, power, toolchange, toolhead, mod, unit | required |
| `machine_kinds` | the machine file's part kinds this device can be (below) | required |
| `pins` | `{"step": {"dir": "out"}, "adc": {"dir": "analog"}}`: its wiring roles - the names its pins have in a part's `sim` - each `out`, `in`, `analog`, `bidir` or `bus` | |
| `params` | its figures and their defaults | |
| `interface`, `drive` | `uart`/`spi`/`i2c`; for a motor `driver`, `hbridge` or `closed-loop` (the three motor drives) | |
| `sources` | | required |

### The machine file: `machines/ID/hardware.json`

(machine.json beside it is the printer's record - name, model, settings, attachments - and stays
as it is.)

```json
{
  "format": 1,
  "model": "ender3-v3-ke",
  "title": "Creality printer, from F005/printer.cfg",
  "kinematics": {"type": "cartesian", "travel": [[0, 0], [0, 0]], "sensorless": false, "height": 246.0, "start": [110.0, 112.5, 20]},
  "bed": {"size": [220.0, 225.0], "gauge_per_mm": 150000},
  "boards": [
    {"id": "host", "part": "creality/nebula-pad", "host": true, "chips": [], "options": {"network": "wifi"}},
    {"id": "main", "part": "creality/ke-mainboard",
     "chips": [{"id": "mcu", "family": "gd32f303", "firmware": "mcu0_001_G32-mcu0_005_000.bin", "run": "emulated"}]}
  ],
  "links": [{"from": "host", "via": "uart1", "to": "mcu", "serial": "/dev/ttyS1"}],
  "parts": [
    {"id": "stepper_x", "kind": "stepper", "part": "motor/stepper", "joint": "x",
     "sim": {"step": "mcu:PC2", "dir": "mcu:PB9", "stop": "mcu:PA5", "dir_low_is_up": true, "steps_per_mm": 80.0,
             "driver": "stepper_x_driver", "stop_at": -12.0, "stop_high": false}},
    {"id": "hotend", "kind": "heater", "use": "hotend", "part": "heater/hotend", "sim": {"pin": "mcu:PA1", "adc": "mcu:PC5"}}
  ],
  "toolheads": [{"id": 0, "heater": "hotend", "offset": [0.0, 0.0, 0.0]}],
  "firmware_config": {"printer.cfg": "manual", "hardware_from": "config"},
  "notes": ["heaters: 60 W hotend, 300 W bed"]
}
```

| key | | |
|---|---|---|
| `format` | 1 | required |
| `model` | the models.json id it was made from | |
| `title` | printer.json's `name` | |
| `kinematics` | `type`: cartesian, corexy (corexz, delta, hybrid_corexy, idex are names `check` knows and refuses until phase 6); the machine's figures: `travel` (where the frame stops X and Y, sensorless homing), `frame_give`, `sensorless`, `z_stall_at`, `height`, `start` (the head's place at power-on), `gantry_points` (an n-Z gantry); `corexy` only where it differs from the type | required |
| `bed` | `size`, `gauge_per_mm` (how stiff the bed or nozzle is against its load cells), `probe_offset` | required |
| `boards` | in order; each `{"id", "part": a library board, "host": true for the SoC's board, "options": the host board's settings (network, wifi, usb_hub, screen, rotate), "chips": [...]}` | required |
| a chip | `{"id": its name in the printer (mcu, nozzle, bed, e0, extra_mcu), "family": a library chip, "firmware": its file in the printer's fw/, "run": "emulated" \| "simulated" \| "absent" (named by the configuration, no firmware: left out), "core": true for the SoC's own core, "stand_in": {"of", "as"} (runs another chip's firmware), "klipper": its name in printer.cfg where it differs}` | |
| `links` | how chips are joined: `{"from": "host", "via": "uart7" \| "usb" \| "none", "to": chip, "serial": the device Klipper opens}`; a chip's RS-485 line to boards behind it: `{"from": chip, "via": "rs485", "to": ..., "data": the boards.json data file}` | required |
| `parts` | in order (the order of printer.json's lists); each below | required |
| `toolheads` | `[{"id", "heater", "offset": [x, y, z]}]`: the hot ends by coordinates (informative in phase 1; the U1's from its docks) | |
| `units` | filament units from the settings: `{"setting", "value", "part"}` | |
| `attachments` | from machine.json: `{"kind": "adapter" \| "unit" \| "probe" \| "camera", "record": as kept, "pins": [references], "mount", "pose"}` | |
| `firmware_config` | `{"printer.cfg": "manual", "hardware_from": "config" \| "stock"}`; `removed_sections`: printer.cfg sections of stock parts taken out with `hw ID remove` (commented out when printer.cfg is updated, back when the part is) | required |
| `sim_settings`, `heat` | the simulator settings (fast_heat, heat_scale) and what `prepare` made of them | |
| `notes` | what cfg.rs guessed (printer.json's `guesses`; `notes_in_description`: true where printer.json had them) | |
| `sim_order` | printer.json's keys in its own order, only where compile would not make that order by itself | |

#### A part

| key | | |
|---|---|---|
| `id` | unique in the machine file (`stepper_x`, `stepper_x_driver`, `hotend`, `fan0`, `accel_x` ...) | required |
| `kind` | below | required |
| `use` | which one of a kind: heater `hotend` / `bed` / `extra-hotend`; thermistor `chamber` / `room`; probe `touch` / `switch` / `pad`; accelerometer `legacy` (printer.json's single `accel`) / `spi`; fixed-level `low` / `high` | |
| `part` | the library device (`driver/tmc2209`) | |
| `joint` | a stepper's joint: x, y, z, e | |
| `mount`, `pose` | what it is fixed to - `frame`, `head`, `bed` - and where: `{"offset": [x, y]}` (a probe) or `{"pos": [x, y, z], "look": [x, y, z]}` (a camera): one notion for probes, accelerometers and cameras | |
| `key` | for an entry of a map (`held_low`'s "0", `thermistor_tables`' "hotend") | |
| `stage` | `kit` (the fitted mods', hardware_mods.rs), `start` (`prepare`'s from the settings), `run` (the run's attached probes); config (cfg.rs's) when absent | |
| `empty`, `whole` | an empty list of printer.json kept as such; a value that is not an object | |
| `sim` | **what the simulator reads today**, its fields in printer.json's order, with the wiring as references (below). Phase 2 replaces it with the part's own parameters | required |
| `klipper` | a part added with `hw ID add`: its printer.cfg section (`"section": "heater_generic dryer"`, also the part's id) and the keys that are not pins (`sensor_type`, `min_temp`, `max_temp`, `control`, `tachometer_ppr` ...); its pins come from `sim` | |

**References.** A pin is `"chip:PIN"` - the chip by its id, the pin as the chip names it
(`"mcu:PA5"`, `"nozzle:PB7"`) - or `"chip:LABEL"` / `"chip:CONNECTOR.signal"` by the board's
connectors. An analogue input is its pin: `"adc": "mcu:PC5"` (printer.json's `adc_mcu`,
`adc_channel`) or `"analog_in": "e0:PB1"` (printer.json's `mcu`, `channel`); the channel comes from
the chip family's `adc`. A motor's driver is the driver part's id (`"driver": "stepper_x_driver"`;
null: none of the chip's). printer.json numbers all of these; the machine file names them.

**Kinds** (printer.json key they make): stepper (`axes`), stepper-driver (`drivers`), heater
(`hotend`, `bed`, `hotends`), thermistor (`chamber`, `thermistors`), thermistor-table
(`thermistor_tables`), probe (`touch`, `probe`, `pad`), attached-probe (`probes`), load-cell
(`gauges`), test-trace (`wire`), fan (`fans`), led-strip (`leds`), display (`lcd`), buzzer
(`buzzer`), fixed-level (`held_low`, `held_high`), accelerometer (`accel`, `accels`,
`accel_spi`), io-expander (`i2c`), z-motor (`z_motors`), and the per-printer mechanisms as part
kinds with their parameters: cutter-finder (`cutter`), cutter-switch (`cut_switch`,
`cut_switch_high`), nozzle-wiper (`wiper`), z-limit-switches (`z_limits`), filament-selector
(`selector`, the i8), tool-changer (`changer`, the K3), x-stop (`x_stop`, the K3), eddy-coil
(`eddy`, the K3), tool-docks (`docks`, the U1), nozzle-coil (`coils`, the U1), mains-watch
(`mains`, the U1), feeder-wheels (`feeders`, the U1), park-sensor (`analog`, the U1), mod-kit
(`kit`, the K1 CFS kit), box-coupling (`box`); unit (settings' filament units); unknown (a key of
printer.json this program does not know yet, kept as it is under `"key"`, `"sim": {"value"}`).

#### Validation (`scribbler hw ID check`)

Errors only for what cannot run: an unknown format, kinematics the simulator does not move, a
board, chip family or device not in the library, a chip with no line to the SoC, a pin the chip
has not, an analogue input on a pin without one, a reference to a chip not fitted, a driver that
is not there, a simulated chip of a family with no simulated engine, a machine file that does not
compile. Warnings: a pin used by two parts (often on purpose: a test trace, a stall line), a part
of the wrong kind, a chip not the board's. Info: a key kept as it is, a board without a part.

#### Changing it (`scribbler hw ID add|remove|set`, the window's Hardware page)

`hw ID templates` lists what can be added: `temperature_sensor` (a 100k thermistor that feels the
room), `heater_generic` (a heater and its thermistor, "body" or "chamber"), `fan_generic` (a fan,
with a speed signal if its pin is given) - the parts the simulator wires with its tables as they
are. Pins are given as printer.cfg writes them (`nozzle_mcu:PC0`, `!PA8`) and refused when the
chip lacks them, when they are not analogue inputs where one is needed, when a part is on them, or
when printer.cfg (the files it includes) or the chip's firmware uses them. The part's `sim` is what
cfg.rs makes of the same section, so the printer.cfg written for it reads back to the same machine.
`hw ID remove PART` takes a part out (a stock part's section is noted in `removed_sections`; the
machine's motors and its hot end's and bed's heaters are not taken out); `hw ID set PART key=value`
moves a pin or changes a figure. A change switches the printer to its machine file
(`machine_file=on`); the simulated hardware changes at its next start.

**printer.cfg** (design 2.5; `src/hw/klipper.rs`, `src/hw/config.rs`): after a change, what updating
printer.cfg would do is shown and asked. Everything understood is updated: the sections of added
parts in a block of their own (`# >>> scribbler hardware` ... `# <<< scribbler hardware`, ahead of
SAVE_CONFIG), the pins of the stock parts this program knows the sections of (steppers and their
drivers, `[extruder]`'s and `[heater_bed]`'s heater and thermistor, further heaters, thermistors
that feel the room, `[bltouch]`, `[adxl345]`) in place with their modifiers, the sections of parts
taken out commented out (`#scribbler:hw:`); the rest is listed as left. The old files are backed up
beside them (`printer.cfg.hw-YYYYMMDD_HHMMSS`, not a .cfg) and in the printer's folder
(`hw-backups/STAMP/`), then written through adb while the printer is on, into its storage while
it is off; where neither can be done, why. `hw ID backups`, `hw ID restore-config [STAMP]`.
