# The parts library and the machine file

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

## Chip families: `chips/<family>.json`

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

## Boards: `boards/<maker>/<board>.json`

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

## Devices: `devices/<kind>/<device>.json`

| key | | |
|---|---|---|
| `schema` | `"device"` | required |
| `id`, `kind`, `name`, `about` | `kind` is the folder: motor, driver, heater, thermistor, fan, led, io, display, sound, accel, probe, load-cell, board, endstop, filament, sensor, power, toolchange, toolhead, mod, unit | required |
| `machine_kinds` | the machine file's part kinds this device can be (below) | required |
| `pins` | `{"step": {"dir": "out"}, "adc": {"dir": "analog"}}`: its wiring roles - the names its pins have in a part's `sim` - each `out`, `in`, `analog`, `bidir` or `bus` | |
| `params` | its figures and their defaults | |
| `interface`, `drive` | `uart`/`spi`/`i2c`; for a motor `driver`, `hbridge` or `closed-loop` (the three motor drives) | |
| `sources` | | required |

## The machine file: `machines/ID/hardware.json`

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

### A part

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

### Validation (`scribbler hw ID check`)

Errors only for what cannot run: an unknown format, kinematics the simulator does not move, a
board, chip family or device not in the library, a chip with no line to the SoC, a pin the chip
has not, an analogue input on a pin without one, a reference to a chip not fitted, a driver that
is not there, a simulated chip of a family with no simulated engine, a machine file that does not
compile. Warnings: a pin used by two parts (often on purpose: a test trace, a stall line), a part
of the wrong kind, a chip not the board's. Info: a key kept as it is, a board without a part.

### Changing it (`scribbler hw ID add|remove|set`, the window's Hardware page)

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

## Format 3: the hardware as a netlist (`src/hw/netlist/`, phase 1 of hw-netlist-design.md)

A printer that has been **adopted** (`scribbler hw ID adopt [--dry-run]`) runs from a
`hardware.json` of `"format": 3`: its boards (library definitions, by id), the parts plugged into
their connectors or raw pins, the mechanics. printer.cfg is not read to build the machine (only
for the values the firmware imposes on hardware: a UART driver's microsteps) and never written.
Everything above this section describes format 1, which printers that are not adopted keep.

What the library gained for it (so far for the Ender-3 V3 KE only):

- every file used by a format 3 machine has `"rev"`: a whole number raised when its meaning changes;
- **boards**: `"onboard"` (parts soldered on: the stepper drivers with all their pins, written
  `chip.PIN`), `"connectors"` (name -> `type`, and either `signals` (name -> `chip.PIN`) or, for a
  motor socket, `from` an on-board driver; `label`: `printed` or `functional` - a name of ours),
  `"shared"`, `"unmodelled"`; a chip's `"firmware": {"stock": "mcu0_"}` (how its files begin in
  the printer's fw/); a host board's connector has `role: controller` and the `device` its line
  is in Linux;
- **devices**: a `"netlist"` block - `plugs` (the connector type it goes into), `signals` (their
  names, for raw pins), `rule` (which of the bridge's rules lowers it), `params` (name ->
  `default`, and `unit`, `range`, `values`, `set_by: firmware` where they apply). (A block of its
  own while format 1's free-form `pins`/`params` are still read.)
- **printers**: `printers/<maker>/<model>.json`, a template: `fits` (the models) and `machine`
  (a whole format 3 machine, which a printer made from it gets a copy of). A test holds each to
  "reads without a word, and today's runtime can run it".

Beside a format 3 `hardware.json`: `hardware.lock.json` (written by tools: every definition the
machine uses, whole, with its rev - the printer runs from these, not from the library of the day)
and `hardware.format1.json` (the file the printer had before it was adopted).

### Since phase 2: who is on a format 3 file, and how its chips run

- **A new printer of a model with a template** (`scribbler create`, the window's New printer) is
  made on a format 3 file at once - through the same gate as `adopt`: only if the template gives
  byte for byte what the firmware's configuration describes; else it stays as before and says why.
  Printers made by recipes (`golden make`) and from snapshots (`create NAME from=...`) are made as
  they were; their first start moves them (below).
- **A printer that follows its printer.cfg (Legacy) moves to its model's template by itself at a
  start** (the owner's decision of 2026-12-07; `adopt::at_start`, called by `Machine::start_with`
  right after `prepare`): only where the template gives byte for byte the printer.json that start
  has just written from printer.cfg. Its chips go on running as its settings said (a chosen
  dictionary too); the start's note says so. Not moved by itself: a printer its user took back
  (`unadopt`), one with fitted parts (machine.json `mods`, lines of printer.cfg only), a model
  without a template. Where the template differs the printer stays Legacy and the start says in
  how many places; `hw ID adopt --dry-run` lists them in words ("height: 243.0 now, 246.0 on
  the template"), `hw ID adopt --anyway` and the Hardware page's "Move to template…" move it all
  the same. Every move and every way back is kept in `hardware.moves.json` (when, how, the
  template, the differences accepted, the chip settings machine.json had) and shown by
  `hw ID history`; the Legacy printer.json of the move is kept as `printer.legacy.json`, and
  `unadopt` compares with it ("byte for byte the same ... the move is undone") and puts the chip
  settings back word for word. The Legacy path itself stays.
- **Each controller chip's run mode is the file's**: `"boards": {"main": {"chips": {"mcu":
  {"run": "simulated"}}}}` - `"emulated"` (the device's actual firmware in an emulated processor:
  the most accurate, about a core of the computer per chip; also when nothing is said) or
  `"simulated"` (our own translation of the firmware's code into scribbler's engine, `simchips`:
  fast, only as accurate as our translation). The host board has none: it is
  always emulated. machine.json keeps no `chips=` / `chip.NAME=` for such a printer
  (`netlist::run::settings` is what everything reads). A new template printer gets every chip
  simulated where that is proven (`simchips` PROVEN), unless `run=emulated|mixed` is given.
  Simulated on a model that is not proven needs `"unproven": true` beside it.
- **Changing it**: by hand, or `scribbler hw ID run CHIP|all emulated|simulated [--unproven]`,
  `scribbler set ID chips=...` / `chip.NAME=...` / `run=simulated|emulated|mixed`, the Hardware
  dial - all of which rewrite that one value in place (`jsonc::set`): comments, spacing and order
  stay, byte for byte. Each text the file had is kept in `hw-history/` (the newest 20).
- **A part can be disabled and stay in the file**: `"enabled": false` on it (true when nothing
  is said; tools leave it out when true). It keeps its entry, connections and settings and is
  not built into the machine at the next start, as if not fitted; its pins are free. `scribbler
  hw ID disable PART` / `enable PART` write that one value in place; `hw ID` shows it as
  `PART = TYPE DISABLED`. What the firmware does without the part is the firmware's.
- **`scribbler hw ID unadopt`**: back to following printer.cfg. The format 3 file and its lock
  are kept as `hardware.format3.json` and `hardware.format3.lock.json`; a later `adopt` takes
  them up again if they still give the printer's printer.json. A start no longer moves such a
  printer by itself.
- **`adopt`** compares with the description a start would write now (made anew while the
  printer is off), so settings changed since the last start do not get in the way.
- `scribbler hw ID` on such a printer: the template with its revision and what was changed from
  it, each board with its definition's revision, each chip with how it runs and its firmware,
  each part with its connector or pin and its pins, the lock's revisions. `status` has the same
  under `"hardware_file"`.

### Since phase 3: the config check (`src/hw/netlist/lint.rs`)

printer.cfg is **checked against** a format 3 machine, never followed and never written:
`scribbler hw ID lint [--strict] [--all] [--json]`, one line at each start, a count in `hw ID`
and in `status` (`hardware_file.config_check`).

- **What is read**: printer.cfg and the files it includes, nothing beside them, the SAVE_CONFIG
  block applied over the rest.
- **The generic rule**: every key ending in `pin` or `pins` is resolved through the chip to the
  part on that pin. **The typed rule**: `src/hw/netlist/lint-klipper.json` says, per kind of
  section, what each pin key expects - a part of which `rule`, on which signal - and which figures
  are compared (steps per mm, the end switch's place, travel, the thermistor's type, the driver's
  kind). A section belongs to the part whose `"cfg"` (else its id) is the section's name. The
  table is one file and not in the part types because a printer's lock pins its types whole.
  A new kind of section, or a new part type's Klipper names, is a line there.
- **Findings**: NO START, WRONG, DISABLED (a section needs a part with `"enabled": false`),
  NOTHING, UNUSED, notes - each with the section, file and line, the part in the one-line form
  with its line in hardware.json, and a key (`wrong:heater_bed.sensor_pin:mcu.PC4`).
- **`"ack"`**: a list of keys at the file's top; a finding whose key is there is counted and not
  shown. `hw ID ack KEY|N|all`, `unack KEY|all` write it in place (`jsonc::append`,
  `jsonc::remove_item`).
- **`hw ID fix KEY|N|--all-from-config`**: the hardware file takes what printer.cfg says, where
  one value cures it.
- **Never blocking**, unless asked: `start ID --strict`, the setting `lint=strict`. Then NO START
  and WRONG findings that are not acknowledged refuse the start; a disabled part never does.
- A driver's microsteps are the one value taken from printer.cfg (`set_by: firmware`) and are
  not judged.

### Since phase 4: editing by command, the history, boards and chips disabled

- **In place, always** (`src/hw/netlist/jsonc.rs`): `set` (one value), `append` / `remove_item`
  (a list), `add_member` (a new member on a line of its own where its object's members have
  theirs), `remove_member` (with its comma and its line), `rename_member`. Comments, spacing and
  order of a hand-written file stay; a comment that ends a line stays with what it was written
  beside.
- **Commands** (`src/hw/netlist/edit.rs`): `hw ID set PART key=value ...` (a parameter of the
  type goes under `"set"`; `on`, `drives`, `senses`, `cfg`, `note`, `at=JOINT:POS` are the
  part's own; `key=` takes a key out), `plug PART WHERE`, `add NAME = TYPE on WHERE
  [key=value ...]` (the one-line form), `remove PART`, `rename PART NEW` (references follow;
  `"cfg"` keeps Klipper's section). Nothing is written unless the file then reads and today's
  runtime can run the machine; the refusal names the line.
- **History** (`hw-history/`, the newest 20 saves; a hand edit is noticed at a start and by
  `history`): `hw ID history`, `undo` (one save back each time; what was undone goes to
  `hw-history/undone/`), `revert STAMP`, `revert template` (the chips' run modes stay).
- **`"enabled": false` on a board or on a chip** (`boards.main.enabled`,
  `boards.main.chips.mcu.enabled`; `hw ID disable|enable BOARD` or `BOARD.CHIP`): read with the
  rest, then taken out of the machine with every part that has a line on it - as if unplugged.
  The host board cannot be (an error with its line). With every chip disabled the printer's
  own computer runs alone (`"controllers": "absent"`) and Klipper says it cannot reach its chip.
  Enabling again takes the flag out, so the file is what it was.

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

### Calibration figures are not hardware (`"calibration"`)

A number that a calibration of the firmware measures on one printer and writes into its
configuration - a nozzle's offset, where the probe and the calibration cup are - is not the
machine's to fix (a tool holder's place was one until the amendment below). The machine file lists each under `"calibration"`, by its path
in the file, with where the configuration has it:

```json
"calibration": {
  "mechanics.tools[1].nozzle[0]": {"section": "creator5_toolchanger", "key": "t0_measure_x", "minus": "t1_measure_x"},
  "mechanics.tools[1].nozzle[2]": {"section": "creator5_toolchanger", "key": "station_z", "or": -1.078, "minus": "t1_measure_z"},
  "parts.probe.mount.at[0]": {"section": "creator5_toolchanger", "key": "t0_measure_x", "minus": "station_x"}
}
```

- The bridge takes each from the printer's configuration **at each start** (and for `adopt`'s
  comparison), as it takes microsteps: `"minus"` makes it the difference of two keys of the
  section, rounded to a thousandth; `"or"` is the first key's value where the section lacks it
  (the firmware's own default). A value is read as cfg.rs reads it.
- **The number written in the file is the fallback only**: used where the configuration has no
  such section or key, or there is no configuration - and said so (`scribbler hw ID` lists every
  figure with where it came from: `calibration: ...`).
- So a printer calibrated anew is still its template: `adopt --dry-run` compares byte for byte
  with no list of keys to ignore, because both sides read the same configuration.
- The config check does not compare them: it says how many are read from the configuration
  (`hw ID lint --all` lists each with its file and line) and which the configuration lacks.
- To fix a figure against the configuration, take its line out of `"calibration"`: the file's
  number then stands. A line whose path is no number of the file is an error with its line.
- **What counts**: a figure the firmware has a procedure to measure and rewrite, so that two
  printers of a model rightly differ in it, AND that is not where something physically is. Today
  the Creator 5 and Creator 5 Pro's 14 (ten nozzle offsets, the probe's and the cup's two each).
  Not calibration: a tool holder's place (see the amendment below), an
  end switch's place, travel, the bed's size, a wiper's or a cutter's place as the maker's
  configuration states them (hardware; compared by the check), and what is in no description at
  all (a probe's z_offset, a bed mesh, input shaper, PID). The other templates have none.
- **The Creator 5's saved calibration stands first** (the owner's decision, 2026-12-05): its
  firmware saves a calibration into `/usr/data/firmwareRes/config/extruder.json` and reads that
  file over `[creator5_toolchanger]`, whose figures are only its defaults. So does this program,
  for a printer on its printer.cfg (Legacy) and for one on its hardware file alike: a start reads
  the file out of the eMMC image **read only**, before the emulator opens it
  (`flashforge::calibration`: nothing mounted, no journal settled, nothing written), keeps its
  text beside the configuration's copy (`cfg-now/scribbler-calibration.json`), and `cfg::read`
  lays it over the section key by key as the firmware's `_load_extruder_json` does
  (`cfg::saved_calibration`: `tN_offset_x/y/z`, `x/y_check_pos[N]`, `x/y/z_station_pos`). Order of
  trust: the saved file, else the configuration, else the hardware file's own figure. The start,
  `hw ID` and `hw ID lint --all` say which each figure came from. A calibration saved while the
  printer runs is read at its next start. No file, or the factory's figures in it: the description
  is byte for byte what it was.

**Amendment (2026-12-07, the owner's decision): a tool holder's place is hardware.** A holder is a
part bolted to the frame; the firmware's tN_dock_x/y (and its saved calibration's x/y_check_posN)
are where the firmware BELIEVES it is, which its holder calibration (OpenCreator's
`EXTRUDER_POSITION_CALIBRATE`, the carriage pushed by hand onto each holder) measures and rewrites.
Read from the configuration, the simulated holders moved with the belief, so a wrong figure could
never miss a holder and the calibration had nothing to find. Since the Creator 5 templates' rev 3:

- `mechanics.changer.docks[].at` is the holder's place, the file's own figure; the eight lines are
  out of `"calibration"`. A new printer gets the factory figures (the same as the configuration's,
  so nothing differs until someone changes one or the other).
- **A printer made before keeps its holders where its last start built them.** The template's
  correction (`update.rs`) takes the eight lines out of its `"calibration"` and writes, for each,
  the number its last start read - its saved calibration, else its configuration - into
  `mechanics.changer.docks[N].at`, said at the start and by `hw ID`, kept in the history
  (`scribbler hw ID undo` takes it back). Where the file already had that number it is only said.
- The firmware's belief is not compared as a fault: the config check says, as a note, which holder
  the firmware believes elsewhere and by how much (`note:holder.tN`), and a pickup or a return
  meets the holder that far off, as on a real printer.
- A printer that follows its printer.cfg (Legacy) is not changed: its holders are still built where
  the configuration and the saved calibration say.
- The rest of the rule stands as it was: the offsets and the probe's and the cup's places are still
  read from the configuration. (The cup is bolted down too; it was not part of this decision.)

### A template's correction reaches the printers made from it (`src/hw/netlist/update.rs`)

A printer's lock keeps its template as it was when the printer took it. Where the library's
template says something else since - a figure corrected - then at the printer's next start:

- a value of the file that still **equals the locked template's** is the template's, not the
  user's: the corrected value is taken in place, with a save in the history, a line at the start
  (`template correction taken (creality/hi rev 1 -> 2): parts.bed_heater.set.watts 300 -> 800`)
  and in `scribbler hw ID`; `hw ID undo` takes it back;
- a value **the user set himself** (it differs from the locked template's) is never touched: it
  is reported (`... yours, 350, stays; the template now says 800`), and
  `scribbler hw ID update PATH|all` takes the template's when the user wants it;
- the lock then holds the newer template, so each correction is judged once: one that was undone
  is the user's value from then on and is not taken again.

What was taken and left is kept in `hardware.updates.json` beside the file (the newest ten
starts that found any). A correction with which the file would not read or run is not taken,
and said. A template whose meaning changes gets its `rev` raised; the comparison itself is by
content. First use: the Hi's, the K2's and the SPARKX i7's bed, 800 W (rev 2).

A **board's** newer revision reaches them too (a fault in a board file reaches no printer through
its template: the SPARKX i7's tool head, whose hot-end fan runs with its pin low, rev 1). Where the
library has a newer `rev` of a board the printer uses, at its next start:

- the lock keeps the new revision beside the one it took (`"boards/ID@N"`) and the board's entry
  in the file names it (`"rev": N`): one save in the history per board, a line at the start
  (`board correction taken (creality/i7-toolhead rev 0 -> 1, board head):
  connectors.FAN_HOTEND.active nothing -> "low" ...`) and in `scribbler hw ID`; `hw ID undo` takes
  it back (the entry without `"rev"` reads the first revision again), and it is not taken again;
- a board whose copy in the lock **was edited by hand** - the lock keeps a fingerprint (`"hash"`)
  of each definition it writes, and it no longer fits - is not overwritten: said at each start, in
  `hw ID` and in the config check, and `scribbler hw ID update boards.NAME|all` takes the
  library's. A lock written before the fingerprint was kept cannot tell, and is taken as written;
- a board's revision is raised whenever its meaning changes, as a template's. A device's newer
  definition is still only noted.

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

### Phase 6: kits, the K1 CFS kit's parts, network devices (`kits/`, `src/hw/netlist/kit.rs`, `net.rs`)

- **Kits**: `kits/<maker>/<kit>.json` (schema "kit"): parts fitted together, copied into a printer's file by
  `hw ID add-kit KIT` and ordinary parts afterwards, each tagged `"kit": ID` (`remove-kit` takes them out).
  `fits` (the models), `needs` (role -> board type: `toolhead=...` on the command line picks another board of
  the machine), `parts` (each as in a machine file, with the kit's roles: "toolhead.FILAMENT"), `params`
  (`boxes`: a part repeated), `variants` (per model: other figures - the K1 Max's lever), `marks` (per model:
  "guessed" values, the note). A place may offer others: `"on": {"signal": {"default": "toolhead.nozzle.PA8",
  "or": ["toolhead.nozzle.PA9"]}}` - when the default is taken the error names the others; `"takes"`: a part of
  the machine already on that socket is the kit's (the K1's own second filament switch is the kit's head sensor).
- **The K1 Series CFS Upgrade Kit** (`kits/creality/k1-cfs-kit.json`): head sensor, cutter lever
  (`filament/struck-lever`, mounted: no "on"), cutter switch, the cutter pin / purge chute / wiper
  (`frame/region`), the USB cable (`adapter/usb-rs485` on `host.USB`, its port `RS485`), the boxes
  (`unit/creality-cfs` on `cfs_cable.RS485`, `"run": "model"|"emulated"`). The bridge lowers them after the rest
  of the machine as the setting `cfs_kit=on` did: the K1C template plus the kit gives the golden
  k1c-simpleaf-cfs-afc's printer.json byte for byte. On a printer on its file the settings `cfs_kit`, `cfs` and
  `cfs_emulation` change these parts (machine.json keeps none of them); a printer adopted with `cfs_kit=on`
  gets the parts at its next start only where its printer.json stays byte for byte the same.
- A part may plug into **another part's port** ("on": "cfs_cable.RS485", the type's `netlist.ports`), have
  **no "on"** when its type has no signal and plugs into nothing, and say `"feeds_from"` (a part).
- **Network devices** (`devices/net/`, rule "net"): the Wi-Fi module on the host board's `WIFI` place and the
  Creator 5's USB Ethernet adapter on `host.USB` (templates of the K1 family and the Creator 5). They make
  nothing of printer.json; a start refuses a network setting whose part is disabled (or, where the board's
  Ethernet is a USB adapter, missing). A file without network parts: the board's networks as before.

### Phase 7: replace, board, the lines a part wants (`src/hw/netlist/edit.rs`, `export.rs`)

- `hw ID replace PART TYPE [key=value ...]`: another type in the same place; where it is, what it drives or
  senses, its section stay; values the new type has too are kept, the rest dropped (each said).
- `hw ID board ROLE TYPE`: another board in a board's place; parts and lines stay on the connectors of the
  same names; a board without one (or with one of another type) is refused, naming the part and its line.
- `hw ID export-config [PART ...|--whole] [--out FILE]`: the printer.cfg lines of the parts, from the config
  check's table (`src/hw/netlist/lint-klipper.json`): pins, which way round, a thermistor's sensor_type, a
  strip of lights' count and order. What the table does not judge (a pull-up, an enable pin's polarity) is
  kept as printer.cfg has it. Never written into printer.cfg: put in by hand, the config check then agrees.
