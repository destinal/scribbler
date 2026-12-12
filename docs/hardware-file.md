# The hardware file

Every emulated printer has a file that says what the machine is made of: `machines/ID/hardware.json`.
This page is the reference for that file ("format 3") and for the parts library it draws on.
It describes what the program reads today. Things that were designed but never built are listed
at the end, under [Not built yet](#not-built-yet).

The file is the only description of a printer's hardware. A `printer.cfg` is read once, to draft
a file from it; after that it is only compared with the file (the config check) and asked for
the few values that the firmware sets rather than the hardware (see
[What a start still reads from printer.cfg](#what-a-start-still-reads-from-printercfg)).
scribbler never writes `printer.cfg`.

The keys on this page are checked against the reader by a test, so the page cannot silently fall
behind the code. The same key lists exist as JSON Schema files in `host/core/schema/`.

- [Concepts](#concepts)
- [A small example](#a-small-example)
- [The file, key by key](#the-file-key-by-key)
- [References](#references)
- [Topics](#topics): set, enabled, shared, marks, calibration, cfg, ack, drivers that share a serial line, chips on USB and CAN, an eddy probe on USB, filament boxes, run modes
- [A file drafted from printer.cfg](#a-file-drafted-from-printercfg): import, the draft block, review, confirm, accept
- [Printers made by an earlier version](#printers-made-by-an-earlier-version)
- [What a start still reads from printer.cfg](#what-a-start-still-reads-from-printercfg)
- [The files beside it](#the-files-beside-it)
- [The library](#the-library)
- [Commands](#commands)
- [The hardware update](#the-hardware-update)
- [What is checked](#what-is-checked)
- [Using the schema in an editor](#using-the-schema-in-an-editor)
- [Not built yet](#not-built-yet)

## Concepts

**Board.** A circuit board of the printer: the mainboard, the tool head board, the board under
the bed. The file names a board definition from the library and gives the board a short name of
its own (`main`, `nozzle`). One board is the *host*: the printer's own computer, which runs
Klipper. It is always emulated.

**Chip.** A controller chip on a board. Each chip runs its own firmware, either *emulated* or
*simulated* (see [Run modes](#run-modes)). The board definition says which chips a board has.

**Connector.** A named socket of a board: `X_MOTOR`, `TH0`, `HEATER_BED`. The board definition
says which chip pins are behind it and what kind of part fits. You can also use a chip pin
directly, without a connector.

**Part.** Anything plugged into a board or fixed to the machine: a motor, a heater, a
thermistor, a fan, a switch, a probe, a filament box. A part names its *type* from the library
and says where it is plugged in.

**Net.** A cable between two boards. Each chip board needs one net to the host, which is its
serial line. A net can also be a plain wire between two chips.

**Mechanics.** What moves. *Bodies* are the rigid things (frame, gantry, head, bed). *Joints*
say which body moves along which, how far, and how far per motor turn. *Tools* are the tool
heads. The *kinematics* says which motor moves which axis.

**Template.** A whole printer in the library. `scribbler create` copies the template of the
printer's model into a new `hardware.json`. From then on the file is the printer's own.

**Lock.** `hardware.lock.json`, beside the file. It holds a copy of every library definition the
printer uses. The printer runs from these copies, so a later change to the library does not
change a printer behind your back.
When the library improves one of them, the printer is offered a [hardware update](#the-hardware-update).

The firmware's `printer.cfg` is not read to build the machine, and scribbler never writes it.
A separate *config check* compares `printer.cfg` with the hardware file and reports where they
disagree.

## A small example

```jsonc
// Comments like this one are allowed anywhere and are kept by every command.
{
  "format": 3,
  "title": "My Ender-5 Max",
  "from": "creality/ender5-max",
  "boards": {
    "host": {"is": "creality/nebula-pad"},
    "main": {"is": "creality/e5max-mainboard", "chips": {"mcu": {"firmware": "stock", "run": "simulated"}}}
  },
  "nets": [{"join": ["host.UART1", "main.HOST"]}],
  "parts": {
    "stepper_x": {"is": "motor/stepper", "on": "main.X_MOTOR", "drives": "x"},
    "x_stop": {"is": "endstop/switch", "on": "main.X_STOP", "at": {"joint": "x", "pos": 400.5},
               "cfg": "stepper_x", "marks": {"at": "from-config"}},
    "bed_heater": {"is": "heater/bed", "on": "main.HEATER_BED", "mount": {"body": "bed"},
                   "cfg": "heater_bed", "set": {"watts": 300}, "marks": {"watts": "guessed"}},
    "bed_temp": {"is": "thermistor/ntc-100k", "on": "main.TH_BED", "senses": "bed_heater", "cfg": "heater_bed"}
  },
  "mechanics": {
    "kinematics": {"type": "corexy", "motors": {"x": "stepper_x"}},
    "bodies": {"frame": {}, "gantry": {}, "head": {}, "bed": {"size": [400, 400]}},
    "joints": {
      "x": {"moves": "head", "on": "gantry", "axis": "x", "range": [-5, 406], "mm_per_rev": 63.874,
            "marks": {"mm_per_rev": "from-config", "range": "from-config"}}
    },
    "tools": [{"id": 0, "body": "head", "nozzle": [0, 0, 0], "heater": "hotend"}]
  }
}
```

(The example is cut short. A real machine has all its motors, joints and heaters.)

## The file, key by key

The file is JSON with `//` comments. Names you choose (boards, parts, bodies, joints) are
lower-case letters, digits and `_`. Lengths are in mm, temperatures in °C, power in W.
The order of boards and parts matters only to the internal numbering of chips; no behaviour
depends on it.

A key that is not in these tables is an error.

### Top level

| Key | Type | Required | Default | What it is |
|---|---|---|---|---|
| `format` | `3` | yes | | The format of the file. |
| `title` | text | no | empty | The printer's name in reports (printer.json's `name`). A new file takes its template's title, or the model's name; change it freely. A file that an earlier version titled after its configuration ("Creality printer, from cfg-now/printer.cfg") is given the model's name at its next start, once. |
| `from` | text | no | none | The template the file was made from, such as `"creality/ender3-v3-ke"`. Used to show what you changed. |
| `boards` | object | yes | | The boards, by your names for them. See [Boards](#boards). |
| `nets` | list | no | none | The cables between boards. See [Nets](#nets). |
| `parts` | object | no | none | The parts, by your names for them. See [Parts](#parts). |
| `mechanics` | object | yes | | See [Mechanics](#mechanics). |
| `calibration` | object | no | none | Figures the firmware's calibration found. See [Calibration](#calibration). |
| `boxes` | object | no | none | What the machine shares with filament boxes: the filament switch they feed and the cutter's switch. See [Filament boxes](#filament-boxes). |
| `ack` | list of text | no | none | Config check findings you have accepted. See [ack](#ack). |
| `notes` | list of text | no | none | Remarks about the machine. |
| `note` | text | no | none | One remark. Every object below may have a `note` too. |
| `draft` | object | no | none | Written by `hw import`: what the import was not sure of. It changes nothing in the machine. See [A file drafted from printer.cfg](#a-file-drafted-from-printercfg). |
| `$schema` | text | no | none | Where the JSON Schema is, for your editor. scribbler ignores it. |

### Boards

`"boards": {"main": {"is": "creality/ke-mainboard", "chips": {"mcu": {"run": "simulated"}}}}`

| Key | Type | Required | Default | What it is |
|---|---|---|---|---|
| `is` | text | yes | | The board's definition in the library. |
| `rev` | whole number | no | the first revision in the lock | Which revision of the definition this printer uses. Written by `hw ID update`. |
| `chips` | object | no | every chip emulated | Settings for the board's chips, by the names the definition gives them. |
| `enabled` | true/false | no | true | See [enabled](#enabled). Not allowed on the host board. |
| `note` | text | no | | A remark. |

A chip entry under `chips`:

| Key | Type | Required | Default | What it is |
|---|---|---|---|---|
| `run` | `"emulated"` or `"simulated"` | no | `"emulated"` | See [Run modes](#run-modes). |
| `unproven` | true/false | no | false | Allow `"simulated"` on a model where simulated chips have not yet been seen through a print. |
| `dict` | text | no | none | For a simulated chip: the Klipper dictionary chosen for it. Written by `hw ID run CHIP simulated dict=FILE`. |
| `firmware` | `"stock"` | no | `"stock"` | The firmware in the printer's own `fw/` folder. No other value yet. |
| `name` | text | no | the definition's name | The chip's name in this machine, when one board definition is used several times (four tool heads). It is the name the configuration uses. |
| `uid` | text | no | none | The chip's serial number, 24 hex digits (16 for an RP2040: its flash chip's unique id). Klipper's USB device name ends in it (`/dev/serial/by-id/usb-Klipper_stm32f446xx_<uid>-if00`), and the simulated or emulated chip reports it. See [Chips on USB and CAN](#chips-on-usb-and-can). |
| `canbus_uuid` | text | for a chip on CAN | none | The chip's `canbus_uuid`, 12 hex digits, as `printer.cfg` has it. |
| `enabled` | true/false | no | true | See [enabled](#enabled). |
| `note` | text | no | | A remark. |

### Nets

`"nets": [{"join": ["host.UART1", "main.HOST"]}, {"join": ["main.PROBE_SYNC", "bed.PROBE_SYNC"]}]`

| Key | Type | Required | Default | What it is |
|---|---|---|---|---|
| `join` | list of 2 texts | yes | | The two connectors, each as `board.CONNECTOR`. |
| `shared` | true/false | no | false | A part uses this net's pins on purpose. See [shared](#shared). |
| `device` | text | no | | For a line from the host board as a whole (`["host", "main.HOST"]`): the device it ends on, such as `"/dev/serial/by-id/usb-Klipper_..."`. |
| `can` | object | no | | Makes the line a CAN bus. `bitrate` (bits a second) and `adapter` (`"candlelight"`, the only value). See [Chips on USB and CAN](#chips-on-usb-and-can). |
| `note` | text | no | | A remark. |

There are two kinds of net. A *serial line* joins a connector with role `controller` (on the
host) to one with role `device` (on a chip board); the two must have the same type. Every chip
needs one. A *plain line* joins two connectors of type `line` and wires one chip's pin to
another's.

### Parts

`"hotend": {"is": "heater/hotend", "on": "nozzle.HEATER0", "mount": {"body": "head"}, "set": {"watts": 60}}`

| Key | Type | Required | Default | What it is |
|---|---|---|---|---|
| `is` | text | yes | | The part's type in the library, such as `"motor/stepper"`. |
| `on` | text or object | yes, unless the type has no signals | | Where it is plugged in. See [References](#references). |
| `drives` | text | for a motor | | The joint the motor turns. |
| `senses` | text | no | | For a thermistor: the heater it measures. Without it, the thermistor measures the air where it is mounted. |
| `at` | object | for an end switch | | Where the switch is: `joint` (the joint's name) and `pos` (mm along it), both required. `{"joint": "x", "pos": 400.5}` |
| `mount` | object | no | | `{"body": "head", "at": [x, y, z]}`: the body the part is fixed to and, optionally, where on it. |
| `set` | object | no | the type's defaults | Values for the type's parameters. See [set](#set). |
| `marks` | object | no | | Where figures come from. See [marks](#marks). |
| `cfg` | text | no | the part's name | The configuration section about this part. See [cfg](#cfg). |
| `label` | text | no | made from what the part does | A plain name for reports. |
| `note` | text | no | | A remark. |
| `shared` | true/false | no | false | See [shared](#shared). |
| `enabled` | true/false | no | true | See [enabled](#enabled). |
| `run` | text | no | the type's default | For a part that runs its own program (a filament box): one of the type's run modes. |
| `feeds_from` | text | no | | The part this one's filament comes from. |
| `line` | object | no | | For a part on one raw pin: what a connector would say of the line. `"active"`: `"low"` or `"high"`; `"pullup_ohm"`: an analogue input's pull-up. Not for a part on a connector. |
| `via` | text | no | | For a switch that another chip copies onto a line: that line's connector, such as `"head.SWAP"`. |
| `driver` | text or object | no | | For a motor: its driver. See below. |
| `kit` | text | no | | The kit the part came with. For information. |
| `model` | text | no | | Reserved for choosing a physical model. Kept, not used. |

`driver` has three uses, by where the motor is:

- **In a socket with a driver soldered behind it** (most printers' own boards): an object that
  changes the driver's lines for this printer, where its firmware uses them differently from the
  board's definition. Each key is a line of the driver (`diag`, `uart`, `uart_tx`, ...); the
  value is a raw pin, or `null` for a line the firmware does not use:
  `"driver": {"diag": "main.mcu.PB12", "uart_tx": null}`.
- **In a socket that takes a driver module** (a BigTreeTech Octopus's `MOTOR0`): the module's
  type, `"driver": "driver/tmc2209"`. Without it the driver is a `driver/standalone`. To change a
  line as well, write an object with the type under `is`:
  `"driver": {"is": "driver/tmc2209", "diag": "main.mcu.PG6"}`.
- **On raw pins** (`"on": {"step": "main.mcu.PB13", "dir": "main.mcu.PB12", "en": ..., "uart": ...}`):
  the driver chip's type, `"driver": "driver/tmc2209"`. The lines a motor on raw pins may name
  are `step`, `dir`, `en`, `uart`, `uart_tx`, `diag` and `cs`.

In all three, `"set"` inside `driver` gives the driver's own parameters. The one that matters is
a TMC2209's `address`; see [Drivers that share a serial line](#drivers-that-share-a-serial-line).

### Mechanics

| Key | Type | Required | What it is |
|---|---|---|---|
| `kinematics` | object | no | How the motors move the head. |
| `bodies` | object | no | The rigid bodies, by your names. |
| `joints` | object | no | What moves along what, by your names (`x`, `y`, `z`, `e`). |
| `tools` | list | no | The tool heads. |
| `start` | list of numbers | no | `[x, y, z]`: where the simulated head begins. Default: over the middle of the bed, 20 mm up. |
| `wiper` | object | no | A nozzle wiper. |
| `cutter_stop` | object | no | The pin a filament cutter's lever is pushed against. |
| `changer` | object | no | A tool or nozzle changer. |
| `note` | text | no | A remark. |

`kinematics`:

| Key | Type | What it is |
|---|---|---|
| `type` | text | `"cartesian"`, `"corexy"` or `"corexz"`. |
| `motors` | object | Joint name → motor part: the motor the firmware moves that axis with. See below. |
| `z_motors` | list | The Z motors, where the machine has several: `{"motor": "stepper_z1", "at": [x, y]}`, both keys required. Four that each lift a corner of a gantry (Klipper's `[quad_gantry_level]`), or two that lift a bed, one at each side (`[z_tilt]` with two `z_positions`). The first is the Z axis's own motor. |
| `gantry_points` | list of `[x, y]` | The points such a gantry or bed is levelled at. |

A motor says which joint it turns with `drives`. `kinematics.motors` then names, for each axis,
the motor the firmware addresses as that axis. When two motors drive one joint (two Z motors,
four extruders), `motors` names the first. The two must agree: `"motors": {"x": "stepper_x"}`
requires `stepper_x` to have `"drives": "x"`.

A body (`bodies`):

| Key | Type | What it is |
|---|---|---|
| `size` | `[x, y]` | For the bed: its size. |
| `plate` | number | For the bed: the thickness of the build plate. |
| `note` | text | A remark. |

A joint (`joints`):

| Key | Type | Required | What it is |
|---|---|---|---|
| `moves` | text | no | The body that moves (or `"filament"`). |
| `on` | text | no | The body it moves on. |
| `axis` | text | no | `"x"`, `"y"` or `"z"`. |
| `range` | `[from, to]` | no | The travel, from below to. |
| `mm_per_rev` | number | yes | Travel for one turn of the motor. |
| `hard_stops` | true/false | no | The ends are mechanical stops the firmware homes against. |
| `give` | number | no | How far a stop gives when run into. |
| `frame_at` | number | no | Where the frame ends beyond the range. |
| `marks` | object | no | See [marks](#marks). |
| `note` | text | no | A remark. |

A tool (`tools`): `id` (whole number, required), `body`, `nozzle` (`[x, y, z]` on that body),
`heater` (its hot end part), `motor` (its extruder motor part).

`wiper`: `x` (`[from, to]`), `y`, `reach`, `counts`.
`cutter_stop`: `x`, `y` (`[from, to]`).

`changer`:

| Key | Type | What it is |
|---|---|---|
| `model` | text | `"carriage-lock"`, `"docks-back"` or `"nozzle-rack"`. |
| `carriage` | text | The body that takes a tool. |
| `docks` | list | Where each tool rests: `tool` (a tool's `id`, required), `at` (`[x, y]`), `docked` and `grabbed` (switch parts), `latch`, `retract`. |
| `lock` | object | The lock on the carriage: `motor`, `stop` (parts), `holds`, `stroke`. |
| `head` | text | The switch part that tells a nozzle is in the head. |
| `clamp` | object | A nozzle clamp: `stop`, `motor` (parts), `travel`. |
| `front` | number | Y of a nozzle rack's front. |
| `slot` | `[from, to]` | A rack slot's reach around its middle. |
| `buttons` | list | Calibration buttons: `part` (required), `at` (`[x, y]`), `axis`, `toward` (1 or -1). |
| `hole` | object | A calibration hole in the bed: `at` (`[x, y]`), `radius`, `depth`. |

### Calibration

`"calibration": {"mechanics.changer.docks[0].at[0]": {"section": "creator5_toolchanger", "key": "t0_dock_x"}}`

Each key is the path of a number in this file, under `mechanics` or `parts`. The value says
where the printer's configuration has that number:

| Key | Type | Required | What it is |
|---|---|---|---|
| `section` | text | yes | The configuration section. |
| `key` | text | yes | The key in it. |
| `minus` | text | no | Another key of the section. The figure is the first key minus this one. |
| `or` | number | no | The first key's value when the section does not have it. |
| `note` | text | no | A remark. |

See [calibration](#calibration-1) below.

## References

A part's `on` says where it is plugged in. There are five forms.

| Form | Example | Meaning |
|---|---|---|
| A connector | `"main.X_MOTOR"` | All signals of the connector. The part's type must plug into this type of connector. |
| One signal of a connector | `"main.TH0.signal"` | For a part with one signal. |
| A raw pin | `"main.mcu.PA8"` | Board, chip, pin. For a part with one signal. |
| A port of another part | `"cfs_cable.RS485"` | For a part that hangs on another part, such as a filament box on its cable. |
| Signal by signal | `{"step": "main.mcu.PB6", "dir": "main.mcu.PB5"}` | An object: each of the type's signals → a raw pin or one signal of a connector. Every signal must be given. |

After the board's name, a word that is one of the board's chips means a raw pin. Anything else
is a connector.

A motor plugged into a motor socket gets the lines of the driver soldered behind that socket
(step, dir, enable, the driver's serial line, its stall line). You do not list them.

A part whose type has no signals and plugs into nothing (a lever, a region of the frame) has no
`on`. It has a `mount` instead.

Other references are plain names: `drives` names a joint; `senses`, `feeds_from` and the part
names in `mechanics` name parts; `mount.body` names a body.

## Topics

### set

A part type declares *parameters*, each with a default and often a unit, a range or a list of
allowed values. `set` gives a part its own values: `"set": {"watts": 60}`. A name the type does
not have is an error, as is a value outside the range or the list.

Some parameters are *set by firmware*, such as a driver's microsteps. For those, the value in
the printer's configuration wins at each start, and the file's value is used only when the
configuration has none. `hw ID` lists them as "from the firmware".

`hw ID` shows a part's parameters; the part type's file in the library lists them all.

### enabled

`"enabled": false` on a part, a chip or a board keeps it in the file but leaves it out of the
machine, as if it were unplugged. A disabled chip or board takes every part on it along.
A disabled part still counts as wiring for the checks, so unplugging a thermistor for a test is
not a finding. The host board cannot be disabled.

### shared

One chip pin normally has one user. When two things share a pin on purpose, both must say
`"shared": true`: two parts (a motor whose driver's stall line is also an end switch), or a
part and a net.

Board definitions handle the usual cases themselves: one enable line for all drivers, or the
clock and data lines of a software SPI bus its drivers share (the Plus 4 mainboard's), is listed
under the board's `shared` and needs nothing in your file.

### marks

`marks` says where a figure comes from. It can be on a part or on a joint. Each key is the name
of a figure: a parameter under `set`, or a key such as `mount`, `at`, `range`, `mm_per_rev`.

| Mark | Meaning |
|---|---|
| `"guessed"` | Nobody measured it. |
| `"inferred"` | Worked out from other figures. |
| `"measured"` | Measured on a real machine. |
| `"from-config"` | Taken from the firmware's configuration. It is the firmware's tuning, not a measurement of the hardware: a joint's `mm_per_rev` from `rotation_distance`, its `range` from `position_min` and `position_max`, an end switch's `at` from `position_endstop`. |

Any other text is a remark of your own and is shown as written. Marks change nothing in the
machine. `hw ID` shows them next to the figures.

The shipped templates carry these marks. A printer made from a template before the marks were
added is offered them by the [hardware update](#the-hardware-update), like any correction of its
template: only where the figure is still the template's.

### calibration

Some numbers are not hardware but what the firmware's calibration measured on one printer: where
a tool holder is, a nozzle's offset. The firmware stores them in its configuration. An entry
under `calibration` ties a number in the file to that place. At each start the number is read
from the configuration; the number written in the file is used only when the configuration has
none.

### cfg

`cfg` is the name of the configuration section that is about the part, when that is not the
part's own name: `"cfg": "heater_bed"`, `"cfg": "tmc2209 stepper_x"`. Several parts can share a
section (the extruder's motor, heater and thermistor are all `"extruder"`). The config check
uses it to find the part's pins in `printer.cfg`, and `export-config` uses it to write sections.

### ack

The config check gives each finding a key. `hw ID ack KEY` adds the key to the file's `ack`
list, which means "known, and meant". Acknowledged findings are no longer counted. `hw ID unack`
removes one.

### Drivers that share a serial line

A TMC2209 has an address, 0 to 3, set by how two of its pins are tied on the board. Some boards
use that to put all their drivers on one serial line of the chip: a BigTreeTech SKR Mini E3 V3.0
has four on one pin, and Klipper tells them apart by `uart_address`.

The address is the driver type's parameter `address`. A board definition gives it for each
soldered driver, and a motor in that board's socket needs nothing more:

```jsonc
// in the board definition (bigtreetech/skr-mini-e3-v3)
"onboard": {"drv_y": {"is": "driver/tmc2209", "set": {"address": 2},
                      "pins": {"step": "mcu.PB10", "dir": "mcu.PB2", "en": "mcu.PB11", "uart": "mcu.PC11", "uart_tx": "mcu.PC10"}}}
// in the hardware file
"stepper_y": {"is": "motor/stepper", "on": "main.YM", "drives": "y"}
```

Where the printer differs from the board, or the motor is on raw pins or in a socket for a
driver module, the part says it under `driver`:

```jsonc
"stepper_y": {"is": "motor/stepper", "on": "main.YM", "drives": "y", "driver": {"set": {"address": 1}}}
"stepper_y": {"is": "motor/stepper", "drives": "y", "driver": {"is": "driver/tmc2209", "set": {"address": 2}},
              "on": {"step": "main.mcu.PB10", "dir": "main.mcu.PB2", "en": "main.mcu.PB11", "uart": "main.mcu.PC11", "uart_tx": "main.mcu.PC10"}}
```

Drivers with an address may share their `uart` and `uart_tx` pins without `"shared": true`; two
of them with the same address on one line is an error. The simulated machine then has one driver
for each address: each keeps its own registers and answers only requests sent to its address,
and a request to an address no driver has gets no answer. The address must be the one
`printer.cfg` has as `uart_address` (0 where a section has none), or Klipper talks to another
driver than the motor's, or to none. The config check (`hw ID lint`) compares the two: no driver
at that address means Klipper will not start; another motor's driver there means it will
misbehave. `hw ID fix` gives the motor's driver the configuration's address.

A driver alone on its line can have an address too. Creality's boards tie their TMC2209s to
address 3 and their stock `printer.cfg` says `uart_address: 3`, so those board definitions say
`"address": 3`; such a driver answers only at its address. A driver without an `address` answers
whatever address a request names. Several motors on one soldered driver (a Creator 5's four
extruders, each part `"shared": true`) are one driver at one address.

A template's boards must give the addresses the model's stock configuration talks to: a new
printer gets its template only while the two describe the same machine.

### Chips on USB and CAN

On a printer you built yourself, the controller boards are usually on USB or on a CAN bus, not on
a fixed serial port of the computer. Klipper then finds each chip by a number of its own, and the
file carries that number so the simulated chip answers to it.

**USB.** The chip's line joins the host board as a whole and names the device. The chip entry has
the serial number that the device name ends in:

```jsonc
"boards": {"main": {"is": "bigtreetech/octopus-v1.1", "chips": {"mcu": {"uid": "3A0028001951303439363932"}}}},
"nets": [{"join": ["host", "main.HOST"], "device": "/dev/serial/by-id/usb-Klipper_stm32f446xx_3A0028001951303439363932-if00"}]
```

**CAN.** The chip entry has the `canbus_uuid`, and the net has `can` instead of `device`:

```jsonc
"boards": {"head": {"is": "bigtreetech/ebb36-v1.2", "chips": {"mcu": {"name": "EBBCan", "canbus_uuid": "4b194b3a6c2d"}}}},
"nets": [{"join": ["host", "head.HOST"], "can": {"bitrate": 1000000}}]
```

The bus is a USB-CAN adapter in the host's USB socket (`"adapter": "candlelight"`, the default and
the only kind). The bit rate is set by the chip's firmware: the rate the firmware was built for
wins, and `bitrate` in the file is used only when the firmware does not say one. scribbler does
not configure `can0` inside the printer's system; bring it up there as you do on the real computer.

### A camera on USB

A printer's own camera is a part plugged into a USB connector of the printer's computer: the
K1C's and K1 Max's on their board's hub (`host.CAM`), a Creality T113 printer's in its socket
(`host.USB`) or on its OTG port (`host.OTG`, the K2's and K3's chamber camera).

```jsonc
"cam": {"is": "camera/uvc", "on": "host.CAM", "label": "Camera", "set": {"identity": "creality"}}
```

- `identity`: what the maker's software looks for: `generic` (a plain UVC camera), `creality`
  (Creality's camera module, its firmware string) or `flashforge` (the Creator 5's).
- `res`, `fps`: the default picture size and the highest frame rate offered (1280x720 and 15
  unless you say otherwise; 640x480, 1280x720 and 1920x1080 are always offered).
- `h264`: `"on"` offers H.264 too, made by the camera itself.
- `port`: `"socket"` (the board's USB socket) or `"otg"` (its OTG port switched to host).
- `power`: the board's pin that switches the camera's 5 V and the level that powers it, as
  `"PG18:low"`: the camera is plugged in while the pin says so (the T113 boards). Empty: always on.
- `pos`, `look`, `fov`: where it sits and looks, as `attach ID webcam` takes them; without them,
  the model's camera place (attachments.json).

It is the same camera that `scribbler attach ID webcam` plugs in. Disabled or removed, the
printer has no camera; `attach` and `detach` leave the part alone and say so.

### An eddy probe on USB

A BigTreeTech Eddy on USB is a probe with a Klipper chip of its own (`[mcu eddy]`, an RP2040 that
reads the coil). In the file it is one part, plugged into the USB socket of the printer's
computer. The chip is the probe's own: it is not a board of the machine and has no net.

```jsonc
"probe": {"is": "probe/btt-eddy", "on": "host.USB", "cfg": "probe_eddy_current btt_eddy",
          "set": {"x_offset": -23, "y_offset": 0}}
```

- `x_offset`, `y_offset`: where the coil is beside the nozzle, as in `printer.cfg`.
- `z`: how far the coil is above the nozzle's tip, in mm (2.5 unless you say otherwise).
  `printer.cfg` does not have this figure.
- `chip`: the chip's name in `printer.cfg`, `"eddy"` unless you say otherwise.
- `seed`: the seed of the coil's reading noise.
- `run`: `"emulated"` (the Eddy's own firmware in an emulated RP2040) or `"simulated"`. Without
  it the probe's chip runs as the printer's other chips do.

The import writes this part when `printer.cfg` has a `[probe_eddy_current]` with an LDC1612 on a
chip whose serial device is an RP2040's. The probe's thermistor and its chip's temperature
sensor belong to the same part.

This is the same simulated probe that `scribbler attach ID btt-eddy` plugs in, built by the same
code from the same figures: the part is for a printer that has the probe as its own hardware, the
attachment for trying one on a printer that does not. A printer has one such probe at a time.
`attach ID btt-eddy` is refused while the file has the part, and if a printer ends up with both,
a start fits the file's probe, leaves the attached one out, and says so. As with an attached
Eddy, its firmware must be in the cache (`tools/fetch-btt-eddy.sh`); without it the probe is left
out of that start, with a note. scribbler does not write the probe's sections into `printer.cfg`.

An LDC1612 on one of the printer's own chips (`sensor/ldc1612`) is not simulated; see
[Not built yet](#not-built-yet).

### Filament boxes

A printer made for filament boxes (a CFS, a feed unit) shares two things with them: the filament
switch that the boxes' filament arrives at, and the switch at the filament cutter. Both are
wiring, so the file says them:

```jsonc
"boxes": {"feeds": "filament_sensor", "cutter_switch": "head.nozzle.PB1"}
```

| Key | Type | Required | What it is |
|---|---|---|---|
| `feeds` | text | no | The `filament/switch` part the boxes' filament arrives at. Without it, the machine's first filament switch. |
| `cutter_switch` | text | no | Where the cutter's switch is wired: a raw pin (`"head.nozzle.PB1"`), one signal of a connector (`"head.CUT_SWITCH.signal"`), or the name of a `filament/cutter-switch` part where the machine has one. Without it, the machine has no switch at the cutter. |
| `note` | text | no | A remark. |

The key changes nothing while no boxes are fitted. With boxes or a feed unit fitted (the settings
`cfs` and `feed_unit`), the simulated boxes push filament into the switch named by `feeds` and
work the cutter's switch on that pin.

The shipped templates of printers that take boxes have the key. In the firmware's configuration
the same two facts are `[box] filament_sensor` and `[box] switch_pin` (on a K3, `[cut]
switch_pin`). `hw import` writes the key from them, and the config check (`hw ID lint`) reports a
`printer.cfg` that says otherwise; `hw ID fix` then writes the configuration's value into the
file. A printer made before the key existed gets it at its next start, with one line that says
so: from its template, or, for a file that was drafted from its own `printer.cfg`, from that
`printer.cfg`, once.

The K1 Series CFS Upgrade Kit does not use this key. Its head sensor (`"feeds_from"`) and its
`filament/cutter-switch` part say the same for the kit.

### Run modes

A controller chip runs in one of two ways, chosen by its `run`:

- `"emulated"`: the chip's own firmware runs in an emulated processor. This is the most
  accurate and the default.
- `"simulated"`: scribbler's own model of that firmware. It is faster and only as accurate as
  the model. A chip can be simulated only when its firmware has a Klipper dictionary scribbler
  can use, and on a model not yet proven with simulated chips it also needs `"unproven": true`.

The host board is always emulated. A part that runs its own program, such as a filament box,
has a `run` of its own with the modes its type lists.

`hw ID run CHIP emulated|simulated` changes it in the file.

## A file drafted from printer.cfg

`scribbler hw import printer.cfg` reads a Klipper configuration and writes a format 3 hardware
file for it. The configuration is only read. A printer of your own (`create NAME generic-cb1
CARD.img cfg=printer.cfg fw.mcu=klipper.bin ...`) gets its hardware file this way when it is
made.

What the import decides, and how it says so:

- **Each chip's family** comes from its firmware (`fw.CHIP=klipper.bin`, or `fw=FOLDER` with
  `CHIP.bin` files), its USB name, a comment in the file, or `chip.CHIP=FAMILY`. A chip nobody
  can identify is left out and listed; the rest is still drafted.
- **Each chip's board** is the library board whose connectors match the configuration's pins
  best. The match and the runner-up are written down. A board is taken when at least 75% of the
  chip's lines are on its connectors; `board.CHIP=BOARD` names one yourself. With `model=`, the
  model's own board is taken even when the chip's firmware is built for another family than the
  board's chip (the QIDI Plus 4's tool head runs an STM32F103 build; its board's chip is emulated
  as a GD32F303).
- **A chip no board fits** sits on a board that is only a chip (`generic/chip-stm32f446`, one for
  each chip family). Its parts are on raw pins: `"on": "main.mcu.PA8"`, a motor with its driver's
  lines and `"driver": "driver/tmc2209"`, and `"line": {"active": "low"}` where the configuration
  inverts the pin.
- **The host** is the library's host board with the configuration's serial lines. Where none has
  them, a net names the device instead of a socket:
  `{"join": ["host", "main.HOST"], "device": "/dev/serial/by-id/usb-Klipper_..."}`.
  A chip on CAN gets `"canbus_uuid"` and a net with `"can"`; a chip Klipper finds by its USB
  serial number gets `"uid"`.
- **An ADXL345 on Klipper's Linux process** (`[mcu rpi]` with `serial: /tmp/klipper_host_mcu`,
  `[adxl345]` with `cs_pin: rpi:None`) is an `accel/adxl345-spi` in the host board's SPI connector
  of its `spi_bus` (none given: `spidev0.0`), where the board has the computer's pin behind it
  (`host_pins`): on a Raspberry Pi 3, `"on": "host.SPI0"`.
- **An ADXL345 on a controller chip's pins** is an `accel/adxl345` on a connector of type
  `"spi-soft"` (the EBB36's `ACCEL`), whether the configuration drives the pins by software SPI
  (BTT's sample configuration) or names the chip's hardware bus by its pins (Klipper's:
  `spi_bus: spi2_PB2_PB11_PB10`, that is MISO, MOSI, clock). One on a bus whose name does not
  give its pins is not read, except on the SV08: its tool head's ADXL345 is an
  `accel/adxl345-spi` on a connector of type `"spi"` with `"bus": 2`, the STM32F103's SPI2.
- **A chip's firmware** is `fw/CHIP.bin` in the printer's folder where its board names no file.
- **Figures the configuration does not state** are marked `guessed`, `inferred` or
  `from-config`, on parts, joints and bodies (`"bed": {"size": [235, 235], "marks": {"size": "inferred"}}`).
- **Several Z motors** become `mechanics.kinematics.z_motors`, each at its position: four from
  `[quad_gantry_level]` (`gantry_corners`), or two from `[z_tilt]` with `[stepper_z1]` and two
  `z_positions`. `gantry_points` are the points the firmware probes to level them. The two start
  level with each other.
- **The bed's size** comes from the area `[bed_mesh]` probes, with the same margin at both ends of
  each axis. Where the probe sits beside the nozzle and the mesh starts exactly as far in as the
  probe's offset, that margin says nothing about the bed, so that axis takes the other axis's
  margin (the Plus 4: 305 mm, not 320).

The `draft` block at the top of the file keeps what the import was not sure of:

| Key | What it is |
|---|---|
| `from` | The configuration file it was made from. |
| `about` | One sentence on what a draft is. |
| `model` | The model named with `model=`, if any. |
| `chips` | For each chip: its family and how that was found (`family_by`), its board, how well it fits (`fit`), the runner-up. |
| `undecided` | Things to check, each with where (`at`) and `what`: a board chosen by its fit, a chip left out, an axis without a motor. |
| `unread` | Sections of the configuration with pins that became no part: `section`, `why`, `pins`, `at` (file and line). |
| `not_carried` | What the reading of `printer.cfg` gives the simulator and the drafted parts do not: `key`, `what`, `why`, `differs`. Empty means the draft gives the same machine. |
| `lines` | For each part, the line of the configuration it came from. |
| `accepted` | `true` once `hw ID accept` has ended the draft. |

A draft runs as it is. `hw ID` shows `Draft: from printer.cfg, not reviewed (N items)` until it
is accepted.

- `hw ID review` lists the items, least certain first, each with its line in `hardware.json` and
  the configuration line it came from.
- `hw ID confirm N` (or a path, or `--all guessed`) settles an item: its mark is removed.
  Changing a marked value with `set` or `plug` settles it too.
- `hw ID accept` ends the draft. The block stays, with `"accepted": true`, so the source lines
  remain.

## Printers made by an earlier version

Earlier versions described a printer from its `printer.cfg` at every start ("Legacy"), or from a
format 1 `hardware.json`. Both are retired. Such a printer is given its format 3 file by itself
at its next start (or at once with `hw ID adopt`; `--dry-run` shows what would happen):

1. If its model's template gives exactly the machine its `printer.cfg` described, byte for byte
   in `printer.json`, the printer gets a copy of the template.
2. If not, a file is drafted from its own `printer.cfg` (as `hw import` does). If that gives
   exactly the same machine, the printer gets the draft. This is the usual case for a printer
   with another firmware's configuration or with parts added to its `printer.cfg`.
3. If neither is the same machine, the printer gets the nearer of the two, marked as a draft,
   with every difference listed in the file's `draft` block. The start prints them, and
   `hw ID review` shows them later.

The start says in one line which of these happened. The printer's chips keep running the way
they did. The old files are kept beside the new one (`hardware.format1.json`,
`printer.legacy.json`), and `hw ID moves` tells the story afterwards.

An earlier version had `hw ID unadopt` to put the old files back; it has been removed. A printer
put back that way keeps its format 3 file beside the old ones (`hardware.format3.json`), and its
next start takes that file up again if it still describes the same machine.

A printer that cannot be given a file - its `printer.cfg` is missing or cannot be read - does
not start. The error says so and names the command that makes a file by hand
(`scribbler hw import PRINTER.CFG model=ID --out FILE`).

## What a start still reads from printer.cfg

The hardware file says what the machine is. A few numbers are not properties of the hardware:
the firmware sets them at run time, or measured them on this one printer. Those are read from
the printer's `printer.cfg` at each start (read only), and the start lists each one it took:

| What | Where it is read | Why it is not in the file |
|---|---|---|
| A stepper driver's `microsteps` (TMC2208, TMC2209, TMC2240, and the motor control built into the Creator 5's and K3's main chip) and that built-in driver's `run_current` | The driver's or stepper's section | The firmware writes them into the driver when Klipper starts. The same driver chip can be set either way; changing the value in `printer.cfg` changes the real machine too. The library marks such a parameter `"set_by": "firmware"`. |
| The numbers named in the file's [`calibration`](#calibration) block (tool holder positions, nozzle offsets) | The section and key each entry names, and on a Creator 5 the firmware's saved calibration, which overrides them | The firmware's own calibration measured them on this printer and stores them itself. |
| The hot end's and the bed's thermistor table, where the configuration defines its own (`[thermistor NAME]` with temperature and resistance points) | Those sections | The firmware converts the reading with them; the simulated thermistor must use the same table to show the same temperature. |

If `printer.cfg` lacks a value, the file's own figure or the part type's default is used, and
the start says that too. Nothing else is taken from `printer.cfg` when a printer starts.

## The files beside it

All of these are in the printer's folder and are written by scribbler. Do not edit them, with
the exception noted for the lock.

| File | What it is |
|---|---|
| `hardware.lock.json` | The lock: each library definition the printer uses, with its revision, a fingerprint and its whole text. The printer runs from these. `"strict": true` means the file is held to the strict check (see [What is checked](#what-is-checked)). Editing a definition here by hand is noticed, and a hardware update then does not overwrite it. |
| `hw-history/` | The previous `hardware.json` at every save, and at every hand edit a start notices. The newest 20. `hw ID history`, `undo` and `revert` use it. |
| `hardware.moves.json` | A log of how the printer came to its hardware file (and of any `unadopt` by an earlier version). The newest 20. `hw ID moves` reads it. |
| `hardware.updates.json` | What each hardware update took, and which of your values it left. The newest 10. |
| `hw-updates/` | The file and the lock as each hardware update found them (the newest 5), for `hw ID update --undo`; `not-now.json`: the update the launcher's "Not now" hid. |
| `hardware.format1.json` | The format 1 file the printer had before it was given its format 3 file. Nothing reads it; it is kept for reference. |
| `hardware.format3.json`, `hardware.format3.lock.json` | The format 3 file and lock, kept by an earlier version's `unadopt`. The next start picks them up again if they still describe the same machine. |
| `printer.legacy.json` | The `printer.json` that was made from the printer's `printer.cfg` when it was given its file: what the new file was compared with. Kept for reference. |
| `printer.json` | What the emulators read. It is made from the hardware file at each start. |

## The library

The library is in `host/core/parts/` and is compiled into the program. Every file is JSON
without comments, has an `id` equal to its path, a `name`, and `sources` that say where its
figures come from. Files that printers lock have a `rev`, a whole number raised whenever the
file's meaning changes, and `changes`: for each revision, one sentence that tells the printer's
user what it changed (`"changes": {"4": "Camera: now powered the way the real K2's is, so it's
found after every restart"}`). The [hardware update](#the-hardware-update) shows these.

| Kind | Folder | `schema` | What it is |
|---|---|---|---|
| Chip | `chips/` | `"chip"` | A chip family: its pins, analogue inputs and peripherals. |
| Board | `boards/MAKER/` | `"board"` | A board: its chips, on-board parts and connectors. |
| Device | `devices/KIND/` | `"device"` | A part type: its signals, parameters and how it is simulated. |
| Kit | `kits/MAKER/` | `"kit"` | A set of parts added together, such as a filament box upgrade. |
| Printer | `printers/MAKER/` | `"printer"` | A template: a whole machine. |

### Chip files

| Key | Type | What it is |
|---|---|---|
| `schema`, `id`, `name`, `about`, `sources` | | As for every library file. |
| `core` | text | The processor core, such as `"cortex-m4"`. |
| `clock_hz` | whole number or null | The chip's clock. |
| `ports`, `pins_per_port` | text, whole number | The GPIO ports (`"A-E"`) and pins per port. Pin names are `P` + port + number. |
| `port_pins`, `port_pins_note` | object, text | Ports that have only some pins. |
| `virtual_ports`, `virtual_note` | text | Ports that are lines inside the chip, not pins. |
| `pins` | list of text | For chips whose pins have other names (`gpio0`). |
| `adc`, `adc_unit_base`, `adc_note` | object, whole number, text | Pin → analogue channel. Only these pins can read a thermistor. |
| `peripherals`, `peripherals_note` | object, text | Peripheral → signal → the pins it can be on (`tx`, `rx`, `scl`, `sda`, `sck`, `miso`, `mosi`, `dm`, `dp`). |
| `emulator` | object | How the chip is emulated. |
| `simulated` | true/false | Whether a simulated model exists for the family. |
| `klipper_mcu` | list of text | The MCU names Klipper builds for the family use. |

### Board files

| Key | Type | What it is |
|---|---|---|
| `schema`, `id`, `rev`, `changes`, `name`, `about`, `sources` | | As for every library file. |
| `chips` | list | The controller chips: `id` (its name on the board), `family` (a chip file), `firmware` (`stock`: how its files in `fw/` begin; or `file`: one file name), `wiring`, `crystal_hz` (the crystal that clocks it: an emulated STM32F4 runs from it), `loader` (the boot loader in front of its program, by the ID it gives, such as Creality's `"mcu0_120_G32"` on the K1 mainboard: the chip starts in it on any host board, a Raspberry Pi's too), `stand_in` (`of`, `cfg_name`), `core`. |
| `host` | object | Present on a host board: `board` and `variant` name the emulated computer. |
| `fits` | list | The models that have the board: `model`, `chip`. |
| `connectors` | object | The connectors by name. See below. |
| `onboard` | object | Parts soldered on, by name: `is` (the type), `pins` (signal → `chip.PIN`), `set`, `cfg`, `note`. |
| `shared` | object | `chip.PIN` → why several on-board parts share that pin. |
| `unmodelled` | object | `chip.PIN` → what is on a pin that scribbler does not model. The config check uses it. |
| `power` | object | `in_v`, `about`. |
| `firmware` | object | For boards whose firmware scribbler fetches or builds: `fetch`, `file`, `klipper`, `build`. |
| `labels_known`, `labels_about` | true/false, text | Whether the connector names are the printed ones, and where they come from. |

A connector:

| Key | Type | What it is |
|---|---|---|
| `type` | text | What plugs in. A part type's `plugs` must match. |
| `label` | `"printed"` or `"functional"` | Whether the name is printed on the board or was given by us. |
| `signals` | object | Signal name → `chip.PIN`. |
| `from` | text | For a motor socket: the on-board driver it comes from, such as `"drv_x.coils"`. A motor socket with `signals` instead (`step`, `dir`, `en`, `uart`) takes a driver module, and the part in it names the module (`"driver"`). |
| `role` | `"controller"` or `"device"` | For a serial line or bus: which end this is. |
| `device` | text | On the host: the device file, such as `"/dev/ttyS1"`. |
| `device_aliases` | list of text | On the host: other names the system gives the same line. A Raspberry Pi's header UART is `"/dev/ttyAMA0"` with the alias `"/dev/serial0"`: a printer.cfg that names either is drafted onto it. |
| `host_pins` | object | On the host: signal name → the computer's own pin, `gpioN`, where no controller chip is behind the connector. A Raspberry Pi 3's `SPI0` has `{"cs": "gpio8"}`: an ADXL345 plugged there (`accel/adxl345-spi`) is read by Klipper's Linux process (`[mcu rpi]`) and simulated in the computer's emulator. |
| `baud`, `bus` | | A serial line's speed; a bus's name. On a chip's SPI connector, `bus` is the number of the chip's SPI controller the part is on: the SV08 tool head's `ACCEL` has 2 (SPI2), the Snapmaker U1 head's 1. |
| `volts`, `pullup_ohm`, `active`, `pull` | | Electrical facts the simulation uses: the voltage switched, an analogue input's pull-up, the level that means on (`"high"`, `"low"`), a pull resistor (`"up"`, `"down"`). |
| `note` | text | A remark. |

### Device files

| Key | Type | What it is |
|---|---|---|
| `schema`, `id`, `rev`, `changes`, `name`, `about`, `sources` | | As for every library file. |
| `kind` | text | The folder: `"motor"`, `"fan"`, ... |
| `netlist` | object | Required. What a machine needs of the type: its ports, signals, parameters and the rule that builds it. |
| `params` | object | Figures of the part itself that the simulator reads. |

`netlist`:

| Key | Type | What it is |
|---|---|---|
| `rule` | text | How the part is built into the simulated machine: `"motor"`, `"hotend"`, `"bed"`, `"heater"`, `"thermistor"`, `"fan"`, `"endstop"`, ... Required. |
| `plugs` | text | The connector type it plugs into. |
| `signals` | list of text | Its lines, by name. |
| `params` | object | Its parameters. Each has `default` (required) and may have `about`, `unit`, `values` (the allowed values), `range` (`[least, most]`), `set_by` (`"hardware"` or `"firmware"`) and `klipper` (`section`: `"motor"` or `"driver"`, and `key`) for a parameter the firmware sets. |
| `ports` | object | Ports other parts plug into: `type`, `about`. |
| `run` | object | For a part with its own program: `values`, `default`, `about`. |
| `interface` | text | For a motor driver: `"uart"`, `"spi"`, `"none"` or `"in-chip"`. |
| `stall_line` | true/false | For a motor driver: it has a stall output. |
| `hot_plug` | true/false | It can be plugged in while the printer runs. |
| `network` | text | For a network adapter. |
| `kit_name` | text | The plain name of the kit it belongs to. |
| `points` | list | For a thermistor: `[temperature, ohm]` points of its curve. |
| `thermocouple` | text | For a thermocouple converter in a thermistor's place: its kind (`"max6675"`). |

### Kit files

| Key | Type | What it is |
|---|---|---|
| `schema`, `id`, `rev`, `changes`, `name`, `about`, `sources` | | As for every library file. |
| `fits`, `excludes` | lists of text | Models it can be added to; models that have it built in. |
| `needs` | object | The kit's name for a board → the board definition the machine must have. |
| `parts` | object | The parts it adds. Like parts of a hardware file, with the kit's board names in `on`. A part may also have `takes`: the machine's part it replaces. |
| `params` | object | What is asked when the kit is added: `about`, `default`, `range`, `repeats` (a whole number: that part added so many times), or `chain` (a list of words, `ams=ams-2-pro,ams-ht`: that part added once for each, its type by the word in `types`, each plugged into the one before through its port `through`). |
| `variants` | object | Template → part → the values that differ on that model. |
| `marks` | object | Template → `part`, `note`, and `guessed`: the values marked `"guessed"` there. |
| `config` | object | `note`: what the firmware's configuration needs. |

### Printer templates

| Key | Type | What it is |
|---|---|---|
| `schema`, `id`, `rev`, `changes`, `name`, `about`, `sources` | | As for every library file. |
| `fits` | list | `{"model": ...}`: the models made from this template. |
| `machine` | object | The machine, exactly as in a hardware file. `format` may be left out. `from` is added when a printer is made. |

## Commands

All of these are `scribbler hw ID ...`. Commands that
change the file keep your comments and layout, refuse a change that does not check, and save
the previous file to the history.

| Command | What it does |
|---|---|
| `hw ID` | Shows the machine: template and changes, boards, chips, parts with their pins, marks, and anything there is to say. |
| `hw ID check` | The same, and fails (exit code 1) when the file has an error. |
| `hw ID --json` | Everything the Hardware page shows, as JSON. |
| `hw ID json` | The `printer.json` description the file gives. |
| `hw ID set PART key=value...` | Sets parameters or keys of a part. |
| `hw ID plug PART WHERE` | Plugs a part somewhere else. |
| `hw ID add NAME = TYPE on WHERE [key=value...]` | Adds a part. |
| `hw ID remove PART` | Removes a part. |
| `hw ID rename PART NEW` | Renames a part. |
| `hw ID replace PART TYPE [key=value...]` | Swaps a part for one of another type. |
| `hw ID board ROLE TYPE` | Swaps a board for another definition. |
| `hw ID disable PART`, `enable PART` | Sets `enabled`. |
| `hw ID run CHIP\|all emulated\|simulated [dict=FILE] [--unproven]` | Sets how a chip runs. |
| `hw ID kits`, `add-kit KIT [key=value...] [--dry-run]`, `remove-kit KIT` | Lists, adds and removes kits. |
| `hw ID lint [--strict] [--all] [--json]` | The config check: `printer.cfg` against the hardware file. |
| `hw ID ack KEY`, `unack KEY`, `fix KEY` | Accepts a config check finding, takes that back, or changes the hardware file to match the configuration. |
| `hw ID export-config [PART...\|--all] [--out FILE]` | Writes configuration lines for parts, for you to apply. scribbler never writes `printer.cfg`. |
| `hw ID update [--dry-run\|--check\|--undo] [--json]` | The [hardware update](#the-hardware-update): applies it, shows it, says whether there is one (exit code 100 when there is), or puts back the file as the last update found it. |
| `hw ID update PATH\|boards.NAME\|all` | Takes the new value where the update kept yours, or a board whose copy in the lock you edited. |
| `hw ID history`, `undo`, `revert STAMP` | Lists earlier saves, takes the last change back, or goes back to one. |
| `hw ID adopt [--dry-run]` | Gives a printer made by an earlier version its hardware file now, instead of at its next start. `--dry-run` only shows what it would get and what would differ. See [Printers made by an earlier version](#printers-made-by-an-earlier-version). |
| `hw ID moves` | How the printer came to its hardware file. |
| `hw ID backups` | Configuration files that an early version of scribbler changed, as they were before. They are kept on this computer. |
| `hw import printer.cfg [model=ID] [fw=FOLDER] [fw.CHIP=klipper.bin] [chip.CHIP=FAMILY] [board.CHIP=BOARD] [title=TEXT] [--out FILE]` | Drafts a hardware file from a `printer.cfg`. See [A file drafted from printer.cfg](#a-file-drafted-from-printercfg). |
| `hw ID review`, `confirm N\|PATH\|--all [MARK]`, `accept` | Goes through a drafted file: lists what is uncertain, settles items, ends the draft. |

## The hardware update

A printer keeps the library definitions it was made with (the lock), so nothing about it changes
on its own. When scribbler's library improves one of them - a board's revision raised, the
template corrected - the printer is offered a **hardware update**: the launcher shows "Hardware
update available" on it with what changes, in plain words from the library's `changes` notes,
and a start prints one line. Nothing changes until you apply it.

```
$ scribbler hw my-k2 update --dry-run
Hardware update for my-k2 (K2): 1 change

  Camera: now powered the way the real K2's is, so it's found after every restart
    template creality/k2 rev 3 -> 4
      parts.cam.set.power: nothing -> "PG18:driven-low:PG7"

Nothing was changed. `scribbler hw my-k2 update` applies it.
```

- `hw ID update` applies it. The printer must be stopped; the update takes effect at its next
  start. Boards come first, then part types, then the template, all checked together and saved
  as one change.
- **Your own edits stay.** A value of the file that still equals what the template said when
  the printer was made is the template's and takes the new value. A value you changed, or a
  part you took out, is left as it is and listed; `hw ID update PATH` takes the new value for
  that one place. A board or part type whose copy in the lock you edited is not replaced;
  `hw ID update boards.NAME` replaces it all the same.
- **Undo**: the file and the lock as the update found them are kept in `hw-updates/`;
  `hw ID update --undo` (or `hw ID undo` right after the update) puts both back, and the update
  is offered again. If the file was changed after the update, use `hw ID history` and `revert`.
- `hw ID update --check` says whether an update is available: exit code 0 when the printer is
  up to date, 100 when one is available (as `dnf check-update`), 1 on an error. `--json` gives
  `{"id", "available", "changes", "conflicts"}`.
- "Not now" on the launcher's notice hides it for that printer until scribbler brings a newer
  change for it. The Hardware tab still shows it.

## What is checked

The file is checked whenever it is read: at every start, by `hw ID` and `hw ID check`, by every
command that changes it, and for the Hardware page. Each message has the file and line, the
path inside the file, and a plain sentence, often with a suggestion:

```
hardware.json:25  parts.hotend.set.wattz: a heater/hotend has no parameter "wattz" (did you mean watts?)
hardware.json:23  parts.x_stop.on: main.mcu.PA8 is already used by the net main.PROBE_SYNC - bed.PROBE_SYNC (add "shared": true to both if that is meant)
```

There are three levels. An **error** means the machine cannot be built from the file; nothing
is started or written. A **warning** means it runs but differs from what was written. A
**note** is for information.

| Class | Examples | Level |
|---|---|---|
| Syntax | Not JSON; a key written twice. | error |
| Unknown key | `"drive"` on a part; `"colour"` on a body; a parameter under `set` that the type does not have. | error (strict) |
| Wrong kind of value | A text where a number belongs; a list of the wrong length; a required key missing. | error (strict, unless a more specific check below reports it) |
| Unknown name | A board, connector, signal, pin, part type, part, joint or tool that does not exist. | error |
| Value | A parameter outside its range or allowed values; a run mode the chip or part does not have. | error |
| Pin use | A thermistor on a pin without an analogue input; a part in the wrong type of connector; two parts on one pin. | error |
| Pin use across the file | A part on a pin that a net uses, or that a soldered-on part of the board uses. | error (strict) |
| Relations | A heater without exactly one thermistor sensing it; `senses` naming something that is not a heater; a joint no motor drives; a motor without `drives`; `drives` disagreeing with `kinematics.motors`. | error (strict) |
| Runtime limits | More chips, fans or heaters than the simulator carries; a changer model it does not know. | error, reported as "today's runtime cannot run this machine" |
| Chips | A chip set to `simulated` that cannot be; `simulated` on an unproven model without `unproven`. | error |
| Left out | Parts the simulated machine does not carry, such as a fan without a speed signal. | note |

The **config check** (`hw ID lint`) is separate. It never changes how the machine is built and
by default never stops a start. Its classes are: would keep Klipper from starting; will
misbehave; a part no section mentions; a pin the configuration uses with nothing on it; a part
the configuration needs that is disabled; notes. With the setting `lint=strict`, a start refuses
on the first two.

### Files from before the strict check

The classes marked "strict" were added later. A printer whose file was written before that keeps
starting as it did:

- At a start, strict findings are warnings, followed by one line that says `hw ID check` counts
  them as errors.
- `hw ID check` reports them as errors and fails.
- Commands that change the file still work, but refuse a change that would add a strict finding.
- With the setting `lint=strict`, a start refuses them.

Once such a file has no strict finding (at a start, or after a command), scribbler writes
`"strict": true` into its lock. From then on, and for every printer created since, a strict
finding is an error everywhere, including at a start.

If a start is refused for a strict finding, correct the lines it names, or take your last change
back with `scribbler hw ID undo`. To start once anyway, set the environment variable
`SCRIBBLER_HW_CHECK=lenient`.

## Using the schema in an editor

`host/core/schema/` has a JSON Schema (draft 2020-12) for each kind of file:
`hardware.schema.json`, `printer.schema.json`, `board.schema.json`, `device.schema.json`,
`chip.schema.json` and `kit.schema.json`. They are generated from the reader's own key lists
(`host/core/src/hw/netlist/schema.rs`), and a test fails if they differ.

To get completion and inline errors, name the schema at the top of your file:

```jsonc
{
  "$schema": "https://raw.githubusercontent.com/destinal/scribbler/main/host/core/schema/hardware.schema.json",
  "format": 3,
```

A path to a local copy of the file works as well. Because the file has `//` comments, set your
editor's language mode for it to "JSON with Comments" (in VS Code, add
`"files.associations": {"hardware.json": "jsonc"}` to your settings).

The schema knows the fixed keys. It cannot know the names that depend on the library: a part
type's parameters under `set`, its signals under `on`, a board's chips and connectors. Those are
checked by scribbler itself.

## Not built yet

These are in the design but not in the program. Do not use them in a file.

- **`define`**: a board definition copied into the hardware file and changed for one printer
  (`hw ID fork`), and `scribbler parts export` to turn it into a library file.
- **Port types and electrical rules**: typed ports (`gpio`, `pwm`, `power`, `coils`, ...) with
  compatibility rules, one driver per net, and voltage warnings. Today a part's `plugs` must
  simply equal the connector's `type`, and analogue inputs are the one pin capability checked.
- **A part's `model`**: a choice between physical models. The key is accepted and not used.
- **Chip `firmware` other than `"stock"`**.
- **Nets of more than two connectors**, and buses with addresses (other than stepper drivers on
  one serial line, which have their `address`).
- **A complete `printer.cfg` from the hardware file.** `export-config --all` writes the pin keys
  of every part, not a whole configuration. (The option was called `--whole`; that spelling still
  works.)
- **Importing the parts on a host's own core chip** (the SPARKX i8 with its own board), and the
  parts of a tool changer (several hot ends, docks). The import lists them as not read or not
  carried.
- **A thermistor on SPI** (a MAX31865 for a PT100), and an eddy probe's coil sensor on one of the
  printer's own chips (`sensor/ldc1612` on a tool head board's I2C): such a part is kept in the
  file and not simulated. An eddy probe that is a chip of its own on USB is simulated; see
  [An eddy probe on USB](#an-eddy-probe-on-usb).
- **A user's own library folder.** The library is what is compiled into the program.
- **`kinematics.motors` derived from `drives`.** Both are written today and must agree.
