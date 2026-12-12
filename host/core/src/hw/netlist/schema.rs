//! Every key of a format 3 `hardware.json` and of the library's files, written once: as JSON Schema
//! (draft 2020-12). The reader checks a file against `hardware()` - a key that is not here is an
//! error with the nearest known one - and the files under `host/core/schema/` are these same values
//! written out (a test keeps them equal), so an editor completes and checks what the reader reads.
//! The page for people is docs/hardware-file.md.
//!
//! Where a map is open, it is so on purpose, and says why in its description: its keys are names
//! the file's author chooses (boards, parts, bodies, joints) or names another definition declares
//! (a part type's parameters under "set", its signals under "on"); the reader checks those against
//! the definition, which a fixed schema cannot.
//!
//! `check` is a validator for the part of JSON Schema used here (type, enum, const, properties,
//! required, additionalProperties, items, minItems, maxItems, anyOf), with messages in the
//! reader's words.

use serde_json::{json, Map, Value};

/// Where the schema files are published from (the "$id" of each; what a file's "$schema" may name).
pub const BASE: &str = "https://raw.githubusercontent.com/destinal/scribbler/main/host/core/schema/";

/// The schema files: (file name under host/core/schema/, what it describes).
pub fn files() -> Vec<(&'static str, Value)> {
    vec![
        ("hardware.schema.json", named("hardware.schema.json", "A printer's hardware.json (format 3)", hardware(true))),
        ("printer.schema.json", named("printer.schema.json", "A printer template of the library (parts/printers/)", printer())),
        ("board.schema.json", named("board.schema.json", "A board of the library (parts/boards/)", board())),
        ("device.schema.json", named("device.schema.json", "A part type of the library (parts/devices/)", device())),
        ("chip.schema.json", named("chip.schema.json", "A chip family of the library (parts/chips/)", chip())),
        ("kit.schema.json", named("kit.schema.json", "A kit of the library (parts/kits/)", kit())),
    ]
}

/// The schema a library file of this folder is held to ("boards" -> the board schema).
pub fn of_kind(folder: &str) -> Option<Value> {
    match folder {
        "printers" => Some(printer()),
        "boards" => Some(board()),
        "devices" => Some(device()),
        "chips" => Some(chip()),
        "kits" => Some(kit()),
        _ => None,
    }
}

fn named(file: &str, title: &str, body: Value) -> Value {
    let mut out = Map::new();
    out.insert("$schema".into(), json!("https://json-schema.org/draft/2020-12/schema"));
    out.insert("$id".into(), json!(format!("{BASE}{file}")));
    out.insert("title".into(), json!(title));
    for (k, v) in body.as_object().into_iter().flatten().filter(|(k, _)| *k != "title") {
        out.insert(k.clone(), v.clone());
    }
    Value::Object(out)
}

// ---- the few shapes everything is made of

fn text() -> Value {
    json!({"type": "string"})
}
fn number() -> Value {
    json!({"type": "number"})
}
fn whole() -> Value {
    json!({"type": "integer"})
}
fn flag() -> Value {
    json!({"type": "boolean"})
}
fn anything() -> Value {
    json!({})
}
fn words(of: &[&str]) -> Value {
    json!({"enum": of})
}
fn list(each: Value) -> Value {
    json!({"type": "array", "items": each})
}
/// exactly `n` numbers: a place [x, y, z], a range [from, to]
fn numbers(n: usize) -> Value {
    json!({"type": "array", "items": {"type": "number"}, "minItems": n, "maxItems": n})
}
fn either(of: Vec<Value>) -> Value {
    json!({"anyOf": of})
}
/// An object with these keys and no others: (key, its schema, what it is). `needs`: the keys that must be there.
fn obj(title: &str, keys: Vec<(&str, Value, &str)>, needs: &[&str]) -> Value {
    let mut props = Map::new();
    for (k, mut s, about) in keys {
        if !about.is_empty() {
            s["description"] = json!(about);
        }
        props.insert(k.to_string(), s);
    }
    let mut o = json!({"type": "object", "title": title, "properties": props, "additionalProperties": false});
    if !needs.is_empty() {
        o["required"] = json!(needs);
    }
    o
}
/// An open map, on purpose: any key, each value of this shape. `why`: whose names its keys are.
fn map(why: &str, each: Value) -> Value {
    json!({"type": "object", "description": why, "additionalProperties": each})
}

/// The words a mark may be; any other text is a remark of the author's, shown as written.
pub const MARKS: &[&str] = &["guessed", "inferred", "measured", "from-config"];

fn marks() -> Value {
    map(
        "Open map: where a figure comes from, by the figure's name (a parameter under \"set\", or a key such as \"mount\", \"at\", \"range\", \"mm_per_rev\"). \"guessed\": nobody measured it; \"inferred\": worked out from other figures; \"measured\": measured on a real machine; \"from-config\": taken from the firmware's configuration (its tuning, not measured hardware). Any other text is a remark.",
        text(),
    )
}

const NOTE: &str = "A remark for people; shown in the Hardware page, not used.";

fn part() -> Value {
    obj(
        "a part",
        vec![
            ("is", text(), "Its type in the library: \"motor/stepper\"."),
            ("on", either(vec![text(), map("Open map: one of the part type's signals -> a raw pin (\"main.mcu.PA8\") or one signal of a connector (\"main.TH0.signal\"). The names are the part type's (\"netlist\".\"signals\").", text())]), "Where it is plugged in: a connector (\"main.X_MOTOR\"), one signal of a connector (\"main.TH0.signal\"), a raw pin (\"main.mcu.PA8\"), a port of another part (\"cfs_cable.RS485\"), or signal by signal as an object. Left out only for a part that is mounted and not wired."),
            ("drives", text(), "For a motor: the joint (under mechanics.joints) it turns."),
            ("senses", text(), "For a thermistor: the heater part whose temperature it measures."),
            ("feeds_from", text(), "The part its filament comes from."),
            ("at", obj("a place along a joint", vec![("joint", text(), "The joint."), ("pos", number(), "Where along it, in mm.")], &["joint", "pos"]), "For an end switch: where along which joint it is."),
            ("mount", obj("a mount", vec![("body", text(), "The body (under mechanics.bodies) it is fixed to."), ("at", list(number()), "Where on the body, in mm: [x, y] or [x, y, z].")], &[]), "Where it is fixed."),
            ("set", map("Open map: values for the part type's parameters, by name. The names, units, ranges and defaults are the part type's (\"netlist\".\"params\"); the reader checks each against it.", anything()), "Values that differ from the part type's defaults."),
            ("marks", marks(), ""),
            ("cfg", text(), "The section of the firmware's configuration that is about this part, where it is not the part's name (\"heater_bed\", \"tmc2209 stepper_x\"). Used by the config check and the export."),
            ("label", text(), "A plain name for reports and windows, instead of the one made from what the part does."),
            ("note", text(), NOTE),
            ("shared", flag(), "true: this part shares its pins with something else on purpose (a stall line, a test trace). Both sides must say so."),
            ("enabled", flag(), "false: kept in the file, not built into the machine. Default true."),
            ("run", text(), "How a part that runs a program of its own runs: one of its type's run modes (a filament box: \"model\" or \"emulated\")."),
            ("model", text(), "Which of the part type's physical models to use. Kept; no part type offers a choice yet."),
            ("kit", text(), "The kit the part came with. For information."),
            (
                "line",
                obj(
                    "a raw pin's line",
                    vec![("active", words(&["high", "low"]), "The level that means on."), ("pullup_ohm", number(), "An analogue input's pull-up resistor.")],
                    &[],
                ),
                "For a part on one raw pin: what a board's connector would say of the line.",
            ),
            ("via", text(), "For a switch another chip copies onto a line: the connector of that line (\"head.SWAP\")."),
            ("driver", either(vec![text(), map("Open map: a line of the on-board driver behind the part's socket (the driver type's signals, \"diag\", \"uart_tx\") -> a raw pin, or null for a line this printer's firmware does not use; \"is\" -> the type of a driver module; \"set\" -> the driver's own parameters ({\"address\": 2}).", either(vec![text(), json!({"type": "null"}), map("A driver's parameters: name -> value.", json!({}))]))]), "Where this printer uses the lines of its on-board motor driver otherwise than the board's definition says. For a motor on raw pins (\"on\": {\"step\": ..., \"dir\": ...}): the type of its driver chip, \"driver/tmc2209\". With \"set\": the driver's address on a serial line it shares with other drivers."),
        ],
        &["is"],
    )
}

fn mechanics() -> Value {
    let name = || text();
    obj(
        "the mechanics",
        vec![
            (
                "kinematics",
                obj(
                    "the kinematics",
                    vec![
                        ("type", text(), "\"cartesian\", \"corexy\" or \"corexz\"."),
                        ("motors", map("Open map: a joint's name -> the motor part the firmware moves that axis with. Each must be a motor whose \"drives\" is that joint.", name()), "The motor of each axis (x, y, z, e): where several motors drive one joint, the one named here is the axis's first."),
                        ("z_motors", list(obj("a Z motor", vec![("motor", name(), "The motor part."), ("at", numbers(2), "Where it lifts the gantry or the bed: [x, y] in mm.")], &["motor", "at"])), "The Z motors where there are several: four, each lifting a corner of a gantry, or two, one at each side of a bed. The first is the Z axis's own."),
                        ("gantry_points", list(numbers(2)), "The points such a gantry or bed is levelled at: [x, y] each."),
                    ],
                    &[],
                ),
                "How the motors move the head.",
            ),
            (
                "bodies",
                map(
                    "Open map: the bodies by the names the file gives them (frame, gantry, head, bed).",
                    obj("a body", vec![("size", numbers(2), "For the bed: [x, y] in mm."), ("plate", number(), "For the bed: the build plate's thickness in mm."), ("marks", marks(), ""), ("note", text(), NOTE)], &[]),
                ),
                "The rigid things: what joints move and parts are mounted on.",
            ),
            (
                "joints",
                map(
                    "Open map: the joints by the names the file gives them (x, y, z, e).",
                    obj(
                        "a joint",
                        vec![
                            ("moves", name(), "The body it moves (or \"filament\")."),
                            ("on", name(), "The body it moves on."),
                            ("axis", text(), "The direction: \"x\", \"y\" or \"z\"."),
                            ("range", numbers(2), "[from, to] in mm."),
                            ("mm_per_rev", number(), "How far it moves for one turn of its motor, in mm."),
                            ("hard_stops", flag(), "true: the ends of the range are mechanical stops the firmware homes against."),
                            ("give", number(), "How far a stop gives when run into, in mm."),
                            ("frame_at", number(), "Where the frame ends beyond the range, in mm."),
                            ("marks", marks(), ""),
                            ("note", text(), NOTE),
                        ],
                        &["mm_per_rev"],
                    ),
                ),
                "What moves along what.",
            ),
            (
                "tools",
                list(obj(
                    "a tool",
                    vec![
                        ("id", whole(), "Its number (T0 is 0)."),
                        ("body", name(), "The body that carries it."),
                        ("nozzle", numbers(3), "The nozzle's place on that body: [x, y, z] in mm."),
                        ("heater", name(), "Its hot end part."),
                        ("motor", name(), "Its extruder motor part."),
                    ],
                    &["id"],
                )),
                "The tool heads.",
            ),
            ("start", list(number()), "Where the simulation begins: [x, y, z] in mm. Default: over the bed's middle, 20 mm up."),
            ("wiper", obj("a nozzle wiper", vec![("x", numbers(2), "From, to on X in mm."), ("y", number(), "Its Y in mm."), ("reach", number(), "How far up it reaches, in mm."), ("counts", number(), "What a load cell reads while the nozzle is on it.")], &[]), "A nozzle wiper on the frame."),
            ("cutter_stop", obj("a cutter stop", vec![("x", number(), "Its X in mm."), ("y", numbers(2), "From, to on Y in mm.")], &[]), "The pin a filament cutter's lever is pushed against."),
            (
                "changer",
                obj(
                    "a tool changer",
                    vec![
                        ("model", text(), "The kind: \"carriage-lock\", \"docks-back\" or \"nozzle-rack\"."),
                        ("carriage", name(), "The body that takes a tool."),
                        (
                            "docks",
                            list(obj(
                                "a dock",
                                vec![
                                    ("tool", whole(), "The tool that rests here (a tool's \"id\")."),
                                    ("at", numbers(2), "Where: [x, y] in mm."),
                                    ("docked", name(), "The switch part that tells the tool is in its dock."),
                                    ("grabbed", name(), "The switch part that tells the carriage has the tool."),
                                    ("latch", number(), "How far the latch travels, in mm."),
                                    ("retract", number(), "How far the carriage pulls back, in mm."),
                                ],
                                &["tool"],
                            )),
                            "Where each tool rests.",
                        ),
                        ("lock", obj("a carriage lock", vec![("motor", name(), "Its motor part."), ("stop", name(), "Its switch part."), ("holds", number(), "From which turn it holds a tool."), ("stroke", number(), "Its whole travel, in turns.")], &[]), "The lock on the carriage."),
                        ("head", name(), "The switch part that tells a nozzle is in the head."),
                        ("clamp", obj("a nozzle clamp", vec![("stop", name(), "Its switch part."), ("motor", name(), "Its motor part."), ("travel", number(), "Its travel in mm.")], &[]), "The clamp that holds a nozzle."),
                        ("front", number(), "Y of the rack's front, in mm."),
                        ("slot", numbers(2), "A slot's reach beside its middle: [from, to] in mm."),
                        ("buttons", list(obj("a calibration button", vec![("part", name(), "The switch part."), ("at", numbers(2), "Where: [x, y] in mm."), ("axis", text(), "The axis it is pressed along."), ("toward", number(), "The direction along it: 1 or -1.")], &["part"])), "Buttons the head presses to find itself."),
                        ("hole", obj("a calibration hole", vec![("at", numbers(2), "Where: [x, y] in mm."), ("radius", number(), "In mm."), ("depth", number(), "In mm.")], &[]), "A hole in the bed the nozzle finds."),
                    ],
                    &[],
                ),
                "A tool or nozzle changer.",
            ),
            ("note", text(), NOTE),
        ],
        &[],
    )
}

/// A printer's hardware.json. `whole`: as a file of a printer (with "format"); else as the "machine" of a template.
pub fn hardware(whole_file: bool) -> Value {
    let chip = obj(
        "a chip",
        vec![
            ("run", words(&["emulated", "simulated"]), "\"emulated\": the chip's own firmware in an emulated processor (the default). \"simulated\": scribbler's model of that firmware."),
            ("unproven", flag(), "true: run simulated although simulated chips were not yet seen through a print on this model."),
            ("dict", text(), "For a simulated chip: the dictionary file chosen for it, as `hw ID run CHIP simulated dict=FILE` writes it."),
            ("firmware", text(), "\"stock\": the firmware in the printer's own fw/ folder. The only value."),
            ("name", text(), "The chip's name in this machine (the configuration's name for it), where one board is used several times."),
            ("uid", text(), "The chip's serial number, 24 hex digits: the number in Klipper's USB device name (/dev/serial/by-id/usb-Klipper_..._<number>-if00). The simulated chip reports it."),
            ("canbus_uuid", text(), "For a chip on a CAN bus: its canbus_uuid, 12 hex digits, as printer.cfg's [mcu] section has it."),
            ("enabled", flag(), "false: kept in the file, not built, with every part on it. Default true."),
            ("note", text(), NOTE),
        ],
        &[],
    );
    let board = obj(
        "a board",
        vec![
            ("is", text(), "Its definition in the library: \"creality/ke-mainboard\"."),
            ("rev", whole(), "The revision of the definition this printer took, where it is not the first its lock has. Written by `hw ID update`."),
            ("chips", map("Open map: settings for the board's chips, by the names the board's definition gives them. The reader checks each name against the definition.", chip), "How each of the board's chips runs."),
            ("enabled", flag(), "false: kept in the file, not built, with its chips and every part on it. Default true. Not for the host board."),
            ("note", text(), NOTE),
        ],
        &["is"],
    );
    let net = obj(
        "a net",
        vec![
            (
                "join",
                json!({"type": "array", "items": {"type": "string"}, "minItems": 2, "maxItems": 2}),
                "The two connectors it joins, each as board.CONNECTOR: [\"host.UART1\", \"main.HOST\"].",
            ),
            ("shared", flag(), "true: a part shares this line's pins on purpose. The part must say so too."),
            ("device", text(), "For a line whose socket on the host is not known ([\"host\", \"main.HOST\"]): the device it ends on, as the host names it (\"/dev/ttyACM0\")."),
            (
                "can",
                obj(
                    "a CAN bus",
                    vec![
                        ("bitrate", whole(), "The bus's bit rate in bits a second. The rate the chip's firmware was built for goes first; this is used where the firmware does not say one."),
                        ("adapter", words(&["candlelight"]), "The adapter that gives the host the bus: \"candlelight\", a USB-CAN adapter in the host's USB socket. The only value, and the default."),
                    ],
                    &[],
                ),
                "For a line that is a CAN bus ([\"host\", \"head.HOST\"]): the chip board is reached over CAN, by its chip's canbus_uuid.",
            ),
            ("note", text(), NOTE),
        ],
        &["join"],
    );
    let figure = obj(
        "a calibration figure",
        vec![
            ("section", text(), "The configuration's section."),
            ("key", text(), "The key in it."),
            ("minus", text(), "Another key of the section: the figure is the first key minus this one."),
            ("or", number(), "The first key's value where the section does not have it."),
            ("note", text(), NOTE),
        ],
        &["section", "key"],
    );
    let boxes = obj(
        "the filament boxes' coupling",
        vec![
            ("feeds", text(), "The filament switch part (filament/switch) the boxes' filament arrives at."),
            ("cutter_switch", text(), "Where the switch at the filament cutter is wired: a raw pin (\"head.nozzle.PB1\"), one signal of a connector (\"head.CUT_SWITCH.signal\"), or the name of a filament/cutter-switch part."),
            ("note", text(), NOTE),
        ],
        &[],
    );
    let mut keys = vec![
        ("$schema", text(), "Where this schema is, for an editor. Not used by scribbler."),
        ("format", json!({"const": 3}), "The format of the file. Always 3."),
        ("title", text(), "The printer's name in reports and in printer.json."),
        ("from", text(), "The library template the file was made from: \"creality/ender3-v3-ke\"."),
        ("draft", anything(), "Left by an importer on a file that is not finished. Kept, not used."),
        ("boards", map("Open map: the boards by the names the file gives them (host, main, nozzle, bed). Lower-case letters, digits and _.", board), "The boards of the machine, in order. One of them is the host: the printer's own computer."),
        ("nets", list(net), "The cables between boards: each chip board's line to the host, and plain lines between two chips."),
        ("parts", map("Open map: the parts by the names the file gives them. Lower-case letters, digits and _.", part()), "Everything plugged into the boards or mounted on the machine."),
        ("mechanics", mechanics(), "What moves: bodies, joints, tools, and which motor moves which axis."),
        ("calibration", map("Open map: the path of a number in this file (\"mechanics.changer.docks[0].at[0]\", \"parts.probe.mount.at[1]\") -> where the printer's configuration has it.", figure), "Figures a calibration of the firmware found on this one printer. Read from the configuration at each start; the number in the file is used where the configuration has none."),
        ("boxes", boxes, "What the machine shares with filament boxes, when some are fitted: the filament switch they feed and the switch at the cutter."),
        ("ack", list(text()), "Findings of the config check that are known and meant, as `hw ID ack KEY` writes them."),
        ("notes", list(text()), "Remarks about the machine as a whole."),
        ("note", text(), NOTE),
    ];
    if !whole_file {
        keys.retain(|(k, _, _)| *k != "$schema" && *k != "from" && *k != "draft");
    }
    obj(
        if whole_file { "the file" } else { "a template's machine" },
        keys,
        if whole_file { &["format", "boards", "mechanics"] } else { &["boards", "mechanics"] },
    )
}

const SOURCES: &str = "Where its figures come from. At least one.";

const CHANGES: &str = "What each revision changed, in a sentence for the printer's user: the hardware update shows it.";

/// A library file's "changes": a revision -> what it changed, in plain words ("Camera: now powered ...").
fn changes() -> Value {
    map("Open map: a revision (\"4\") -> what it changed, for the hardware update.", text())
}

/// A printer template: parts/printers/MAKER/MODEL.json.
pub fn printer() -> Value {
    obj(
        "a printer template",
        vec![
            ("schema", json!({"const": "printer"}), "The kind of library file."),
            ("id", text(), "Its path under parts/printers/, without \".json\"."),
            ("rev", whole(), "Raised whenever the template's meaning changes. A printer made from it is offered the correction."),
            ("changes", changes(), CHANGES),
            ("name", text(), "What it is called."),
            ("about", text(), "A sentence or two about it."),
            (
                "fits",
                list(obj("a model it fits", vec![("model", text(), "A model's id.")], &["model"])),
                "The models a printer of which is made from this template.",
            ),
            (
                "machine",
                hardware(false),
                "The machine, as a hardware.json has it. \"format\" may be left out; \"from\" is added when a printer is made.",
            ),
            ("sources", list(text()), SOURCES),
        ],
        &["schema", "id", "name", "machine", "sources"],
    )
}

/// A board: parts/boards/MAKER/BOARD.json.
pub fn board() -> Value {
    let chip = obj(
        "a chip of a board",
        vec![
            ("id", text(), "Its name on the board (\"mcu\"): what connectors and a hardware.json write."),
            ("family", text(), "Its chip family: a file of parts/chips/."),
            (
                "firmware",
                obj(
                    "a chip's firmware",
                    vec![
                        ("stock", text(), "How its firmware files begin in a printer's fw/ folder (\"mcu0_\")."),
                        ("file", text(), "Or the one file its firmware is, by name."),
                    ],
                    &[],
                ),
                "Which firmware file is this chip's.",
            ),
            ("wiring", text(), "The wiring around the chip that its emulator knows by name."),
            ("crystal_hz", whole(), "The crystal on the board that clocks the chip, Hz (an STM32F4's HSE): its emulator runs from it."),
            (
                "loader",
                text(),
                "The boot loader in front of the chip's program, by the ID it gives (Creality's \"mcu0_120_G32\"): the chip starts in it, on any host board.",
            ),
            (
                "stand_in",
                obj(
                    "a stand-in",
                    vec![
                        ("of", text(), "The chip whose firmware runs in this one."),
                        ("cfg_name", text(), "What the configuration calls this chip."),
                    ],
                    &["of"],
                ),
                "For a chip whose firmware package has none of its own.",
            ),
            ("core", flag(), "true: a core of the host's own processor, run by an emulator of its own."),
        ],
        &["id", "family"],
    );
    let connector = obj(
        "a connector",
        vec![
            ("type", text(), "What plugs in: \"motor\", \"analog\", \"heater\", \"fan\", \"switch\", \"uart\", \"spi\", \"line\", \"usb\" ... A part type's \"plugs\" must be the same."),
            ("label", words(&["printed", "functional"]), "Where the name comes from: \"printed\" on the board or its diagram, or \"functional\", named by us."),
            ("signals", map("Open map: a signal's name -> the pin behind it, as chip.PIN (\"mcu.PC5\").", text()), "The chip pins behind the connector."),
            ("from", text(), "For a motor socket: the on-board driver whose output it is (\"drv_x.coils\")."),
            ("role", words(&["controller", "device"]), "For a bus or serial line: which end this is. A net joins a controller with a device."),
            ("device", text(), "For the host's end of a serial line: the device file it is (\"/dev/ttyS1\")."),
            (
                "device_aliases",
                list(text()),
                "For the host's end of a serial line: other names the system gives the same line (a Raspberry Pi's \"/dev/serial0\" for \"/dev/ttyAMA0\").",
            ),
            (
                "host_pins",
                map("Open map: a signal's name -> the computer's own pin, as gpioN (\"gpio8\").", text()),
                "On the host board: the computer's own pins behind the connector, which no controller chip has (a Raspberry Pi's SPI0 select, CE0, is gpio8): what a part there is wired to in the computer's emulator.",
            ),
            ("baud", whole(), "A serial line's speed."),
            ("bus", anything(), "A bus's name or number as the firmware knows it."),
            ("volts", number(), "The voltage it switches or supplies."),
            ("pullup_ohm", number(), "An analogue input's pull-up resistor."),
            ("active", words(&["high", "low"]), "The level that means on."),
            ("pull", words(&["up", "down"]), "A pull resistor on the line."),
            ("note", text(), NOTE),
        ],
        &[],
    );
    let onboard = obj(
        "an on-board part",
        vec![
            ("is", text(), "Its type in the library: \"driver/tmc2209\"."),
            ("pins", map("Open map: one of the part type's signals -> the pin, as chip.PIN.", text()), "Its lines."),
            ("set", map("Open map: values for the part type's parameters.", anything()), "Values that differ from the type's defaults."),
            ("cfg", text(), "The configuration's section about it, where the firmware has one."),
            ("note", text(), NOTE),
        ],
        &["is"],
    );
    obj(
        "a board",
        vec![
            ("schema", json!({"const": "board"}), "The kind of library file."),
            ("id", text(), "Its path under parts/boards/, without \".json\"."),
            ("rev", whole(), "Raised whenever the board's meaning changes (a pin corrected)."),
            ("changes", changes(), CHANGES),
            ("name", text(), "What it is called."),
            ("about", text(), "A sentence or two about it."),
            ("chips", list(chip), "Its controller chips, in order."),
            (
                "host",
                obj(
                    "a host board",
                    vec![
                        ("board", text(), "The emulated computer."),
                        ("variant", either(vec![text(), json!({"type": "null"})]), "Its variant."),
                    ],
                    &[],
                ),
                "Present on the printer's own computer: which emulated computer it is.",
            ),
            (
                "fits",
                list(obj(
                    "a model it fits",
                    vec![("model", text(), "A model's id."), ("chip", text(), "The chip's name in that model.")],
                    &[],
                )),
                "The models that have this board.",
            ),
            (
                "connectors",
                map("Open map: the connectors by name (X_MOTOR, TH0). Upper-case by convention.", connector),
                "What can be plugged in where.",
            ),
            (
                "onboard",
                map("Open map: the parts soldered onto the board, by the names the file gives them (drv_x).", onboard),
                "Parts soldered onto the board, such as motor drivers.",
            ),
            (
                "shared",
                map("Open map: a pin as chip.PIN -> why several on-board parts share it.", text()),
                "Pins that several on-board parts share on purpose (one enable line for all drivers).",
            ),
            (
                "unmodelled",
                map("Open map: a pin as chip.PIN -> what is on it.", text()),
                "Pins with something on them that scribbler does not model.",
            ),
            ("power", obj("a board's supply", vec![("in_v", number(), "Volts."), ("about", text(), "")], &[]), "Its supply."),
            (
                "firmware",
                obj(
                    "where its firmware comes from",
                    vec![("fetch", text(), ""), ("file", text(), ""), ("klipper", text(), ""), ("build", text(), "")],
                    &[],
                ),
                "For a board whose firmware scribbler fetches or builds.",
            ),
            ("labels_known", flag(), "Whether the connector names are the board's printed ones."),
            ("labels_about", text(), "Where the names come from."),
            ("sources", list(text()), SOURCES),
        ],
        &["schema", "id", "name", "chips", "sources"],
    )
}

/// A part type: parts/devices/KIND/NAME.json.
pub fn device() -> Value {
    let param = obj(
        "a parameter",
        vec![
            ("default", anything(), "Its value where a part does not set it. Its kind (number, text, true/false) is the parameter's."),
            ("about", text(), "What it is."),
            ("unit", text(), "Its unit, for reports: \"mm\", \"W\", \"ohm\"."),
            ("values", list(anything()), "The values it may have, where they are few."),
            ("range", numbers(2), "For a number: [least, most]."),
            ("set_by", words(&["hardware", "firmware"]), "\"firmware\": the firmware's configuration sets it at run time, and the file's value is used only where the configuration has none. Default \"hardware\"."),
            ("klipper", obj("a configuration key", vec![("section", words(&["motor", "driver"]), "Whose section."), ("key", text(), "The key.")], &[]), "For a parameter set by firmware: where Klipper's configuration has it."),
        ],
        &["default"],
    );
    let netlist = obj(
        "a part type's netlist block",
        vec![
            ("rule", text(), "How the part is built into the simulated machine: \"motor\", \"hotend\", \"fan\", \"thermistor\" ..."),
            ("plugs", text(), "The type of connector it plugs into. Left out: it is soldered on or only mounted."),
            ("signals", list(text()), "Its lines, by name. On a connector they are matched with the connector's signals."),
            ("params", map("Open map: the part type's parameters by name.", param), "What can be set on a part of this type."),
            (
                "ports",
                map(
                    "Open map: ports other parts plug into, by name.",
                    obj("a port", vec![("type", text(), "What plugs in."), ("about", text(), "")], &["type"]),
                ),
                "Ports of its own.",
            ),
            (
                "run",
                obj("run modes", vec![("values", list(text()), ""), ("default", text(), ""), ("about", text(), "")], &["values"]),
                "For a part that runs a program of its own: how it may run.",
            ),
            ("interface", text(), "For a motor driver: how the firmware talks to it (\"uart\", \"spi\", \"none\", \"in-chip\")."),
            ("stall_line", flag(), "For a motor driver: it has a stall output that can serve as an end switch."),
            ("hot_plug", flag(), "It may be plugged in while the printer runs."),
            ("network", text(), "For a network adapter: \"ethernet\" or \"wifi\"."),
            ("kit_name", text(), "The kit it belongs to, by its plain name."),
            ("points", list(list(number())), "For a thermistor: [temperature, ohm] points of its curve."),
            ("thermocouple", text(), "For a thermocouple converter in a thermistor's place: its kind (\"max6675\")."),
        ],
        &["rule"],
    );
    obj(
        "a part type",
        vec![
            ("schema", json!({"const": "device"}), "The kind of library file."),
            ("id", text(), "Its path under parts/devices/, without \".json\"."),
            ("rev", whole(), "Raised whenever its meaning changes."),
            ("changes", changes(), CHANGES),
            ("kind", text(), "Its folder: \"motor\", \"fan\", \"thermistor\" ..."),
            ("name", text(), "What it is called."),
            ("about", text(), "A sentence or two about it."),
            ("netlist", netlist, "What a machine needs of it: its ports, signals, parameters and the rule that builds it."),
            ("sources", list(text()), SOURCES),
            ("params", map("Figures of the part itself that the simulator reads.", anything()), "Figures of the part itself."),
        ],
        &["schema", "id", "kind", "name", "netlist", "sources"],
    )
}

/// A chip family: parts/chips/FAMILY.json.
pub fn chip() -> Value {
    let note = || text();
    obj(
        "a chip family",
        vec![
            ("schema", json!({"const": "chip"}), "The kind of library file."),
            ("id", text(), "Its file name without \".json\"."),
            ("name", text(), "What it is called."),
            ("about", text(), "A sentence or two about it."),
            ("core", text(), "Its processor core: \"cortex-m4\"."),
            ("clock_hz", either(vec![whole(), json!({"type": "null"})]), "Its clock, where one figure fits."),
            ("ports", text(), "Its GPIO ports: \"A-E\"."),
            ("pins_per_port", whole(), "Pins a port: 16."),
            ("port_pins", map("Open map: a port's letter -> the pin numbers it has.", list(whole())), "Ports that have only some pins."),
            ("port_pins_note", note(), ""),
            ("virtual_ports", text(), "Ports that are not pins but lines inside the chip."),
            ("virtual_note", note(), ""),
            ("pins", list(text()), "For a chip whose pins are not PORT+number: their names."),
            ("adc", map("Open map: a pin -> its analogue channel.", whole()), "The pins with an analogue input."),
            ("adc_unit_base", whole(), "The number of the first converter."),
            ("adc_note", note(), ""),
            (
                "peripherals",
                map(
                    "Open map: a peripheral (usart0, spi1) -> each of its signals -> the pins it can be on.",
                    map("Open map: a signal -> its possible pins.", list(text())),
                ),
                "Which pins each peripheral can use.",
            ),
            ("peripherals_note", note(), ""),
            (
                "emulator",
                map("How the chip is emulated: the program, its machine, the family's name there.", anything()),
                "How it is emulated.",
            ),
            ("simulated", flag(), "Whether scribbler has a simulated model for chips of this family."),
            ("klipper_mcu", list(text()), "The MCU names Klipper's builds for this family say."),
            ("sources", list(text()), SOURCES),
        ],
        &["schema", "id", "name", "sources"],
    )
}

/// A kit: parts/kits/MAKER/KIT.json.
pub fn kit() -> Value {
    let part = obj(
        "a kit's part",
        vec![
            ("is", text(), "Its type."),
            ("on", anything(), "Where it is plugged in, with the kit's own names for boards (\"toolhead.FILAMENT\"), or a choice: {\"signal\": {\"default\": ..., \"or\": ...}}."),
            ("mount", anything(), "Where it is fixed."),
            ("feeds_from", text(), "The part its filament comes from."),
            ("label", text(), "Its plain name."),
            ("takes", anything(), "The part of the machine it takes the place of."),
            ("set", map("Open map: values for the part type's parameters.", anything()), "Its values."),
            ("run", text(), "How it runs."),
        ],
        &["is"],
    );
    obj(
        "a kit",
        vec![
            ("schema", json!({"const": "kit"}), "The kind of library file."),
            ("id", text(), "Its path under parts/kits/, without \".json\"."),
            ("rev", whole(), "Raised whenever its meaning changes."),
            ("changes", changes(), CHANGES),
            ("name", text(), "What it is called."),
            ("about", text(), "A sentence or two about it."),
            ("fits", list(text()), "The models it can be added to."),
            ("excludes", list(text()), "The models that have it built in."),
            (
                "needs",
                map("Open map: the kit's name for a board -> the board definition the machine must have.", text()),
                "The boards it plugs into.",
            ),
            ("parts", map("Open map: the parts it adds, by name.", part), "The parts it adds."),
            (
                "params",
                map(
                    "Open map: what is asked when it is added, by name.",
                    obj(
                        "a kit's question",
                        vec![
                            ("about", text(), ""),
                            ("default", anything(), ""),
                            ("range", numbers(2), ""),
                            ("repeats", text(), "The part added once for each."),
                            (
                                "chain",
                                text(),
                                "The part added once for each value of a list (\"ams-2-pro,ams-ht\"), each plugged into the one before.",
                            ),
                            ("through", text(), "For a chain: the port of each part the next one plugs into."),
                            ("types", map("Open map: a value of the list -> the part type it adds.", text()), "For a chain: the types."),
                        ],
                        &[],
                    ),
                ),
                "What is asked when it is added.",
            ),
            (
                "variants",
                map("Open map: a template's id -> a part -> the values that differ on that model.", anything()),
                "What differs by model.",
            ),
            (
                "marks",
                map(
                    "Open map: a template's id -> what is only assumed there.",
                    obj(
                        "a kit's marks",
                        vec![
                            ("part", text(), ""),
                            ("note", text(), ""),
                            ("guessed", list(text()), "The values of that part marked \"guessed\"."),
                        ],
                        &[],
                    ),
                ),
                "What is only assumed on a model.",
            ),
            ("config", obj("a kit's configuration", vec![("note", text(), "")], &[]), "What the firmware's configuration needs for it."),
            ("sources", list(text()), SOURCES),
        ],
        &["schema", "id", "name", "parts", "sources"],
    )
}

// ---- the validator

/// One thing a value has that its schema does not allow.
#[derive(Debug, Clone, PartialEq)]
pub struct Finding {
    /// where: "parts.hotend.set", "nets[0].join"; for a key that is not known, the key itself ("mechanics.bodies.bed.colour")
    pub path: String,
    pub what: String,
}

fn join(path: &str, key: &str) -> String {
    if path.is_empty() {
        key.to_string()
    } else {
        format!("{path}.{key}")
    }
}

/// "a text", "a number", "true or false" ... : what a schema wants, in a few words.
fn wants(s: &Value) -> String {
    if let Some(c) = s.get("const") {
        return c.to_string();
    }
    if let Some(e) = s["enum"].as_array() {
        return format!("one of {}", e.iter().map(Value::to_string).collect::<Vec<_>>().join(", "));
    }
    if let Some(a) = s["anyOf"].as_array() {
        return a.iter().map(wants).collect::<Vec<_>>().join(" or ");
    }
    match s["type"].as_str() {
        Some("string") => "a text".into(),
        Some("number") => "a number".into(),
        Some("integer") => "a whole number".into(),
        Some("boolean") => "true or false".into(),
        Some("null") => "null".into(),
        Some("object") => "an object ({ ... })".into(),
        Some("array") => match (s["minItems"].as_u64(), s["items"]["type"].as_str()) {
            (Some(n), Some("number")) if s["maxItems"].as_u64() == Some(n) => format!("a list of {n} numbers"),
            (Some(n), Some("string")) if s["maxItems"].as_u64() == Some(n) => format!("a list of {n} texts"),
            _ => "a list ([ ... ])".into(),
        },
        _ => "anything".into(),
    }
}

fn of_type(s: &Value, v: &Value) -> bool {
    match s["type"].as_str() {
        Some("string") => v.is_string(),
        Some("number") => v.is_number(),
        Some("integer") => v.is_i64() || v.is_u64() || v.as_f64().is_some_and(|f| f.fract() == 0.0),
        Some("boolean") => v.is_boolean(),
        Some("null") => v.is_null(),
        Some("object") => v.is_object(),
        Some("array") => v.is_array(),
        _ => true,
    }
}

/// Everything `v` has that `schema` does not allow, in the file's order.
pub fn check(schema: &Value, v: &Value, path: &str, out: &mut Vec<Finding>) {
    let wrong = |out: &mut Vec<Finding>| {
        out.push(Finding { path: path.to_string(), what: format!("{} is not {}", super::jsonc::compact(v), wants(schema)) })
    };
    if let Some(c) = schema.get("const") {
        if c != v {
            wrong(out);
        }
        return;
    }
    if let Some(e) = schema["enum"].as_array() {
        if !e.contains(v) {
            let hint = v
                .as_str()
                .map(|t| super::meant(t, e.iter().filter_map(|x| x.as_str().map(str::to_string)).collect::<Vec<_>>().iter()))
                .unwrap_or_default();
            out.push(Finding { path: path.to_string(), what: format!("{} is not {}{hint}", super::jsonc::compact(v), wants(schema)) });
        }
        return;
    }
    if let Some(any) = schema["anyOf"].as_array() {
        // the alternative of the value's own kind speaks; none of that kind: the value is of the wrong kind
        let mut best: Option<Vec<Finding>> = None;
        for alt in any.iter().filter(|alt| of_type(alt, v)) {
            let mut found = Vec::new();
            check(alt, v, path, &mut found);
            if found.is_empty() {
                return;
            }
            best.get_or_insert(found);
        }
        match best {
            Some(found) => out.extend(found),
            None => wrong(out),
        }
        return;
    }
    if !of_type(schema, v) {
        wrong(out);
        return;
    }
    if let Some(o) = v.as_object() {
        let props = schema["properties"].as_object();
        for need in schema["required"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            if !o.contains_key(need) {
                let about = props.and_then(|p| p[need]["description"].as_str()).map(|d| format!(": {d}")).unwrap_or_default();
                out.push(Finding { path: path.to_string(), what: format!("no \"{need}\"{about}") });
            }
        }
        for (k, x) in o {
            // (a key with dots in it - a calibration figure's path - has no path of its own)
            let kpath = if k.contains('.') { path.to_string() } else { join(path, k) };
            if let Some(s) = props.and_then(|p| p.get(k)) {
                check(s, x, &kpath, out);
            } else {
                match &schema["additionalProperties"] {
                    Value::Bool(false) => {
                        let known: Vec<String> =
                            props.map(|p| p.keys().filter(|k| !k.starts_with('$')).cloned().collect()).unwrap_or_default();
                        let hint = super::meant(k, known.iter());
                        let hint = if hint.is_empty() { format!(" (it has: {})", known.join(", ")) } else { hint };
                        let of = schema["title"].as_str().unwrap_or("this object");
                        out.push(Finding { path: kpath, what: format!("\"{k}\" is not a key of {of}{hint}") });
                    }
                    Value::Object(_) => check(&schema["additionalProperties"], x, &kpath, out),
                    _ => {}
                }
            }
        }
    }
    if let Some(a) = v.as_array() {
        let (lo, hi) = (schema["minItems"].as_u64(), schema["maxItems"].as_u64());
        if lo.is_some_and(|n| (a.len() as u64) < n) || hi.is_some_and(|n| (a.len() as u64) > n) {
            wrong(out);
            return;
        }
        if schema.get("items").is_some() {
            for (i, x) in a.iter().enumerate() {
                check(&schema["items"], x, &format!("{path}[{i}]"), out);
            }
        }
    }
}

/// The keys an object of the hardware file may have, by the object's place: "" (the file), "part", "board", "chip".
pub fn keys_of(what: &str) -> Vec<String> {
    let h = hardware(true);
    let s = match what {
        "part" => &h["properties"]["parts"]["additionalProperties"],
        "board" => &h["properties"]["boards"]["additionalProperties"],
        "chip" => &h["properties"]["boards"]["additionalProperties"]["properties"]["chips"]["additionalProperties"],
        _ => &h,
    };
    s["properties"].as_object().map(|p| p.keys().cloned().collect()).unwrap_or_default()
}

#[cfg(test)]
mod tests;
