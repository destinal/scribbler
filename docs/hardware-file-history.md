# The hardware file: notes from its phases

These are implementation notes written while format 3 was built, phase by phase. They are kept
for the reasons behind decisions. **The reference is [hardware-file.md](hardware-file.md)**; where
the two differ, that page and the code are right. In particular, a key the format does not have
is now an error, not a warning.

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

**Superseded (2026-12-11, the owner's decision "offer an update button"):** a start no longer takes
anything by itself; it says that a hardware update is available, and `hw ID update` (the launcher's
Update button) takes it - boards first, then part types, then the template, as one save, with the
file and lock kept in `hw-updates/` for `hw ID update --undo`. The rules below for what is the
template's and what is the user's are unchanged. See [The hardware update](hardware-file.md#the-hardware-update).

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
