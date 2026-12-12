//! The bridge: a format 3 machine -> the description cfg.rs makes of a printer.cfg today (the
//! "config" stage of printer.json; `prepare` adds the kit, "box", "guesses" and "heat" after it
//! as before, the run the attached probes). One lowering rule per kind of part.
//!
//! The simulator's tables are positional and its JSON is compared byte for byte, so three
//! things of cfg.rs are reproduced here and nowhere else:
//! - **the order of the keys**: `ORDER` (the table the format 1 compiler kept
//!   already) - the rules below insert in any order and `ordered` sorts by it;
//! - **the order inside the arrays**: axes X, Y, Z, E by the kinematics' motors; drivers in the
//!   axes' order; everything else in the file's order of parts; chips in the file's order of
//!   boards; the "guesses" in the order cfg.rs says them (where the frame stops X and Y, motors the chip
//!   drives itself, the machine's notes, the Creator 5's inputs, further heaters, the tool changer, the gauges
//!   under the bed, a gauge on an analogue input, the probe, each fan's speed signal, the accelerometers);
//! - **the arithmetic and the number forms**: steps per mm as (steps a turn x microsteps) / mm a
//!   turn in that order of operations; lengths as floating point ("stop_at": -12.0) except the
//!   places where cfg.rs writes a whole number (an axis without a switch: "stop_at": 0; "travel"
//!   of an axis with a switch: [0, 0]; the start height 20).
//!
//! What today's runtime cannot run is refused here, by name and count (`LIMITS`, the
//! kinematics); what it does not carry (a fan without a speed signal) is left out and reported.

use super::{Defs, Machine, Part};
use crate::cfg::Config;
use serde_json::{json, Map, Value};
use std::path::Path;

/// The fixed tables of today's runtime (qemu/hw/arm/printer_boards.c, BoardDesc): the
/// description's key, how many it holds, what they are. The one place these are stated on the
/// host; each lift of the runtime removes a row.
pub const LIMITS: &[(&str, usize, &str)] = &[
    ("mcus", 5, "controller chips"),
    ("drivers", 8, "stepper drivers on a bus"),
    ("fans", 10, "fans with a speed signal"),
    ("gauges", 4, "load cells"),
    ("leds", 2, "light strips"),
    ("held_low", 4, "filament switches"),
    ("thermistors", 8, "further thermistors"),
    ("hotends", 3, "further hot ends"),
    ("accels", 2, "accelerometers on a bus"),
];

/// Why a part is left out, as a start names it: a fan without a speed signal.
pub const NO_TACH: &str = "fans without a speed signal";
/// Why a part is left out, as a start names it: a sensor on a chip's own bus that the runtime has no model of there.
pub const ATTACHED_ONLY: &str = "sensors on a chip's own bus that are not simulated there";
/// Why a part or a line is left out, as a start names it: on a pin of the SoC's own core.
pub const ON_CORE: &str = "on pins of the SoC's own core, not simulated yet";

/// What `scribbler hw ID` says of a fan left out: what is and is not simulated of it.
fn fan_left_out(p: &super::Part) -> String {
    format!(
        "{} ({}, [{}]): a fan without a speed signal - scribbler simulates only fans whose speed the firmware checks; the firmware still drives its pin, \
         but nothing in the simulated machine (temperatures, the 3D view) reacts to it",
        p.id, p.is, p.cfg
    )
}

/// What the bridge made of a machine.
#[derive(Debug, Clone, Default)]
pub struct Output {
    /// the description, as cfg.rs would have made it
    pub description: Value,
    /// what `prepare` writes as "guesses" (the machine's notes)
    pub guesses: Vec<String>,
    /// parts that are in the machine and not in the description: today's runtime does not carry them
    pub report: Vec<String>,
    /// the same parts (or lines), each with why in a few plain words ("a fan without a speed signal"): what a
    /// start says of them
    pub left_out: Vec<(String, &'static str)>,
    /// values taken from the firmware's configuration, because the firmware writes them into hardware at run time
    pub from_firmware: Vec<String>,
    /// the figures a calibration finds ("calibration" in the file), each with where it was taken from
    pub calibration: Vec<String>,
}

fn f(v: &Value) -> f64 {
    v.as_f64().unwrap_or(0.0)
}

/// A parameter of a part or driver (Null where its type has none of that name).
fn par<'a>(params: &'a Map<String, Value>, name: &str) -> &'a Value {
    static NONE: Value = Value::Null;
    params.get(name).unwrap_or(&NONE)
}

/// A driver's entry among "drivers" with its address on a serial line it shares with other drivers ("addr": the
/// driver type's parameter "address", where the board or the part gives one; without, the entry is as it always was
/// and the driver takes every datagram on its line).
fn addressed(mut entry: Value, dr: &super::Driver) -> Value {
    if let Some(a) = par(&dr.params, "address").as_i64() {
        entry["addr"] = json!(a);
    }
    entry
}

/// Which of "drivers" is this motor's: by its serial line, and its address where several drivers share the line
/// (-1: none).
fn driver_of(motor: &Part, drivers: Option<&Value>) -> i64 {
    let Some(rx) = motor.signals.get("uart").map(|x| json!(x.text())) else { return -1 };
    let addr = motor.driver.as_ref().and_then(|dr| par(&dr.params, "address").as_i64());
    drivers
        .and_then(Value::as_array)
        .and_then(|l| l.iter().position(|dr| dr["rx"] == rx && dr["addr"].as_i64() == addr))
        .map_or(-1, |n| n as i64)
}

/// printer.json's keys in the order they are written (first what the configuration's reading wrote, in its order,
/// then the kit's, then what a start and a run add). A key the table does not know goes to the end.
const ORDER: &[&str] = &[
    "name",
    "kinematics",
    "corexy",
    "mcus",
    "absent",
    "core",
    "axes",
    "drivers",
    "travel",
    "frame_give",
    "sensorless",
    "z_stall_at",
    "bed_size",
    "height",
    "start",
    "hotend",
    "bed",
    "hotends",
    "chamber",
    "thermistors",
    "heaters",
    "chamber_fans",
    "docks",
    "coils",
    "mains",
    "feeders",
    "analog",
    "touch",
    "gauge_per_mm",
    "wire",
    "cutter",
    "cut_switch",
    "cut_switch_high",
    "wiper",
    "z_limits",
    "gauges",
    "probe",
    "leds",
    "lcd",
    "buzzer",
    "held_low",
    "selector",
    "fans",
    "accel",
    "accels",
    "i2c",
    "changer",
    "x_stop",
    "eddy",
    "z_motors",
    "gantry_points",
    "probe_offset",
    "pad",
    "thermistor_tables",
    "held_high",
    "accel_spi",
    "unwired_sensors",
    "kit",
    "box",
    "guesses",
    "heat",
    "probes",
];

/// The description's keys in cfg.rs's order (a key the table does not know goes to the end). `after`: keys that
/// cfg.rs writes right behind another one for this machine (key, the key it follows), in that order - the table has
/// one place a key, and cfg.rs writes the Creator 5's own keys where it reads their sections.
fn ordered(d: Map<String, Value>, after: &[(&str, &str)]) -> Value {
    let table = |k: &str| ORDER.iter().position(|key| *key == k).unwrap_or(usize::MAX);
    let place = |k: &str| match after.iter().position(|(key, _)| *key == k) {
        Some(n) => (table(after[n].1), n + 1),
        None => (table(k), 0),
    };
    let mut items: Vec<(String, Value)> = d.into_iter().collect();
    items.sort_by_key(|(k, _)| place(k));
    Value::Object(items.into_iter().collect())
}

/// A value the firmware imposes on a driver (its microsteps): from the configuration's section
/// of the motor where there is one, else the type's default. (value, where it came from)
fn imposed(part: &Part, name: &str, key: &str, own: bool, cfg: Option<&Config>) -> (f64, String) {
    let default = part.driver.as_ref().map(|d| f(par(&d.params, name))).unwrap_or(0.0);
    // the motor's section, or the driver's own where its board names one ([mclib stepper_y])
    let section = part.driver.as_ref().filter(|_| own).and_then(|d| d.cfg.clone()).unwrap_or_else(|| part.cfg.clone());
    // (a value may have a comment behind it on its line: "run_current: 1.8   # 2max")
    match cfg
        .and_then(|c| c.get(&section))
        .and_then(|s| s.get(key))
        .and_then(|v| v.split('#').next().unwrap_or("").trim().parse::<f64>().ok())
    {
        Some(v) => (v, format!("{}: {name} {v}, from printer.cfg's [{section}] {key} (set in the driver at run time)", part.id)),
        None if cfg.is_some() => {
            (default, format!("{}: {name} {default}, the driver's default: printer.cfg's [{section}] has no {key}", part.id))
        }
        None => (default, format!("{}: {name} {default}, the driver's default: there is no printer.cfg to take it from", part.id)),
    }
}

/// The number at a path of a value ("changer.docks[0].at[0]"), to write to.
fn slot<'a>(value: &'a mut Value, path: &str) -> Option<&'a mut Value> {
    let mut v = value;
    for word in path.split('.').filter(|k| !k.is_empty()) {
        let mut parts = word.split('[');
        let name = parts.next().unwrap_or("");
        if !name.is_empty() {
            v = v.get_mut(name)?;
        }
        for index in parts {
            v = v.get_mut(index.trim_end_matches(']').parse::<usize>().ok()?)?;
        }
    }
    Some(v)
}

/// The machine with its calibration figures as the printer's configuration has them now (the file's
/// "calibration": hw-netlist-design.md, "Calibration figures are not hardware"), and what was taken
/// from where. A figure the configuration does not have - no such section or key, a value that is no
/// number, no configuration at all - stays the one written in the file, and that is said. A value is
/// read as cfg.rs reads it (the whole of it a number: none with a comment behind it).
fn calibrated(m: &Machine, cfg: Option<&Config>) -> (Machine, Vec<String>) {
    let mut out = m.clone();
    let mut said = Vec::new();
    for c in &m.calibration {
        // where the number is: in the mechanics, or in a part as the file writes it (a part that is disabled is not built)
        let place = match c.sets.split_once('.') {
            Some(("mechanics", rest)) => slot(&mut out.mechanics, rest),
            Some(("parts", rest)) => {
                rest.split_once('.').and_then(|(id, rest)| slot(&mut out.parts.iter_mut().find(|p| p.id == id)?.raw, rest))
            }
            _ => None,
        };
        let Some(place) = place else { continue };
        let section = cfg.and_then(|cfg| cfg.get(&c.section));
        let num = |key: &str| section.and_then(|s| s.get(key)).and_then(|v| v.trim().parse::<f64>().ok());
        let first = num(&c.key).or(c.or.filter(|_| section.is_some()));
        let found = match (&c.minus, first) {
            (None, v) => v,
            (Some(minus), Some(a)) => num(minus).map(|b| ((a - b) * 1000.0).round() / 1000.0),
            (Some(_), None) => None,
        };
        let from = match &c.minus {
            Some(minus) => format!("[{}] {} - {minus}", c.section, c.key),
            None => format!("[{}] {}", c.section, c.key),
        };
        // a figure the printer's saved calibration stands over (`cfg::saved_calibration`): said by the file's key
        let saved = cfg.and_then(|cfg| cfg.get(crate::cfg::CALIBRATION_FROM));
        let theirs = |key: &str| saved.and_then(|s| s.get(key)).cloned();
        let source = match (theirs(&c.key), c.minus.as_deref().map(|k| (k, theirs(k)))) {
            (None, None | Some((_, None))) => format!("from printer.cfg's {from}"),
            (Some(a), None) => format!("{SAVED} {a} (over printer.cfg's {from})"),
            (Some(a), Some((_, Some(b)))) => format!("{SAVED} {a} - {b} (over printer.cfg's {from})"),
            (Some(a), Some((k, None))) => format!("{SAVED} {a}, less printer.cfg's [{}] {k}", c.section),
            (None, Some((_, Some(b)))) => format!("from printer.cfg's [{}] {}, less the saved calibration's {b}", c.section, c.key),
        };
        match found {
            Some(v) => {
                *place = json!(v);
                said.push(format!("{}: {v}, {source}", c.sets));
            }
            None if cfg.is_some() => said.push(format!("{}: {place}, the hardware file's own figure: printer.cfg has no {from}", c.sets)),
            None => said.push(format!("{}: {place}, the hardware file's own figure: there is no printer.cfg to take it from", c.sets)),
        }
    }
    (out, said)
}

/// Each calibration figure of the machine as a start would take it now: (its path, the number, how it is said -
/// "PATH: N, from ..."). For a figure that leaves the file's "calibration" block (`update.rs`): it keeps that number.
pub(crate) fn calibration_now(m: &Machine, cfg: Option<&Config>) -> Vec<(String, Value, String)> {
    let (mut out, said) = calibrated(m, cfg);
    m.calibration
        .iter()
        .filter_map(|c| {
            let place = match c.sets.split_once('.') {
                Some(("mechanics", rest)) => slot(&mut out.mechanics, rest)?.clone(),
                Some(("parts", rest)) => {
                    let (id, rest) = rest.split_once('.')?;
                    slot(&mut out.parts.iter_mut().find(|p| p.id == id)?.raw, rest)?.clone()
                }
                _ => return None,
            };
            let line = said.iter().find(|s| s.starts_with(&format!("{}: ", c.sets)))?.clone();
            Some((c.sets.clone(), place, line))
        })
        .collect()
}

/// How a figure of the printer's saved calibration is said.
const SAVED: &str = "from the printer's saved calibration";

/// The calibration figures in one line (for `adopt` and a start; `scribbler hw ID` lists each).
pub fn calibration_line(said: &[String]) -> Option<String> {
    if said.is_empty() {
        return None;
    }
    let own = said.iter().filter(|s| s.contains("the hardware file's own figure")).count();
    let saved = said.iter().filter(|s| s.contains("saved calibration")).count();
    let whence = match saved {
        0 => "read from the configuration".to_string(),
        n if n == said.len() - own => format!("read from the printer's saved calibration ({})", crate::cfg::CALIBRATION_ON_PRINTER),
        n => {
            format!("read from the printer's saved calibration ({}; {n} of them) and its configuration", crate::cfg::CALIBRATION_ON_PRINTER)
        }
    };
    // (a joint's mm a turn, where a firmware keeps several configurations and changes the active one itself: the K1 Max on the CFS-C line)
    let what = if said.iter().all(|s| s.starts_with("mechanics.joints.")) {
        "(mm a turn of a motor: the firmware's configuration decides them)"
    } else {
        "(nozzle offsets, the probe's and the cup's places: what a calibration finds)"
    };
    Some(format!(
        "{} calibration figure{} {what} {whence}, as at each start{}",
        said.len() - own,
        if said.len() - own == 1 { "" } else { "s" },
        if own > 0 { format!("; {own} the configuration does not have: the hardware file's own figure") } else { String::new() }
    ))
}

/// An accelerometer's "axes_map" (Klipper's: which of the chip's axes is the printer's x, y, z) the way the
/// simulator wants it: for each of the chip's axes, which of the printer's it is (1, 2, 3; negative: the other way).
fn axes_map(text: &str) -> Option<[i64; 3]> {
    let mut map = [0i64; 3];
    let words: Vec<&str> = text.split(',').map(str::trim).collect();
    if words.len() != 3 {
        return None;
    }
    for (printer_axis, w) in words.iter().enumerate() {
        let chip_axis = match w.trim_start_matches('-') {
            "x" => 0,
            "y" => 1,
            "z" => 2,
            _ => return None,
        };
        if map[chip_axis] != 0 {
            return None;
        }
        map[chip_axis] = if w.starts_with('-') { -(printer_axis as i64 + 1) } else { printer_axis as i64 + 1 };
    }
    Some(map)
}

/// An accelerometer part's own resonance profile (`set.resonance`: `crate::resonance`), checked; Err says what is wrong.
fn resonance_of(p: &Part) -> Result<Option<Value>, String> {
    match p.params.get("resonance") {
        None | Some(Value::Null) => Ok(None),
        Some(v) => crate::resonance::check_profile(v).map(Some).map_err(|e| format!("parts.{}.set.{e}", p.id)),
    }
}

/// The power today's runtime gives a heater whose description names none (qemu/hw/arm/printer_boards.c:
/// hotend_default, bed_default).
fn heater_default_watts(rule: &str) -> f64 {
    if rule == "bed" {
        300.0
    } else {
        60.0
    }
}

/// The parameters each rule below reads (a part's own, or its driver's).
const READ: &[(&str, &[&str])] = &[
    ("motor", &["steps_per_rev", "sense", "ohm", "henry", "volt_per_rad_s", "behind"]),
    ("driver", &["microsteps"]),
    ("endstop", &["pressed", "via_read"]),
    ("filament-switch", &["present"]),
    ("filament-width", &["diameter", "empty", "cal_dia1", "raw_dia1", "cal_dia2", "raw_dia2"]),
    ("cut-switch", &["rest"]),
    ("selector", &["codes", "lit"]),
    ("hotend", &["watts"]),
    ("bed", &["watts"]),
    ("gauge", &["counts_per_mm", "read_as"]),
    ("cutter", &["at", "below", "end", "said_by"]),
    ("z-limit", &["blocked"]),
    ("accel", &["axes_map", "feels", "resonance_hz", "resonance", "spi_bus"]),
    ("heater", &["role", "watts", "k_per_watt", "joule_per_k"]),
    ("monitor", &["reads"]),
    ("switch", &["closed"]),
    ("probe", &["triggered", "hz", "hz_per_mm"]),
    ("fixture", &["hz", "hz_per_mm", "radius", "depth"]),
    ("pad", &["pressed", "top", "reach"]),
    ("coil", &["min_hz", "max_hz", "trigger_hz", "trigger_mm"]),
    ("park", &["senses", "tool"]),
    ("feeder", &["tool", "ppr"]),
    ("i2c", &["address", "pins"]),
    ("eddy", &["hz", "rise", "width", "reach"]),
    ("led", &["count", "order"]),
    ("lamp", &["color", "group"]),
    ("display", &["click"]),
    ("buzzer", &["pwm"]),
    ("fan", &["ppr", "paired"]),
    // the K1 CFS kit's, lowered after the rest (`super::kit`)
    ("struck-lever", &["struck_along", "x", "y", "touch", "home", "end"]),
    ("region", &["name", "x", "y_from", "min_z", "enter"]),
    ("usb-adapter", &["chip", "baud"]),
    // OpenAMS's: the run reads them (`crate::openams::fitted`)
    ("ams", &["serial", "tube"]),
    ("ams-buffer", &["tube"]),
    ("ams-splitter", &["tube"]),
    // a camera: the run reads them (`crate::webcam::fitted`)
    ("camera", &["identity", "res", "fps", "h264", "port", "power", "pos", "look", "fov", "on", "render"]),
    ("unit", &["version", "tube", "self_start_s"]),
];

/// The parameters of a part that today's simulated machine does not use, each with why: (name, why). A value can
/// be written for them and is kept; nothing of the machine changes with it.
pub fn not_used(m: &Machine, p: &Part) -> Vec<(String, String)> {
    let mut out = Vec::new();
    let read = READ.iter().find(|(rule, _)| *rule == p.rule).map(|(_, names)| *names).unwrap_or(&[]);
    for name in p.params.keys() {
        if !read.contains(&name.as_str()) {
            out.push((name.clone(), "this version's bridge has no use for it".to_string()));
        } else if p.rule == "gauge"
            && name == "counts_per_mm"
            && m.parts.iter().find(|g| g.rule == "gauge").is_some_and(|first| first.id != p.id)
        {
            out.push((
                name.clone(),
                format!(
                    "today's runtime has one figure for all the gauges, the first one's ({})",
                    m.parts.iter().find(|g| g.rule == "gauge").map(|g| g.id.as_str()).unwrap_or("?")
                ),
            ));
        }
    }
    out
}

/// Lowers a machine. `fw`: the folder with the chips' firmware files (None: no "firmware" in
/// the chips' entries, as cfg.rs without one). `cfg`: the firmware's configuration as it is now,
/// read ONLY for the values the firmware imposes on hardware (hw-netlist-design.md 5.5) and for the
/// figures a calibration finds (the file's "calibration").
/// Err: why today's runtime cannot run this machine, one line each.
pub fn lower(m: &Machine, defs: &Defs, fw: Option<&Path>, cfg: Option<&Config>) -> Result<Output, Vec<String>> {
    // the computer's board starts every chip in Creality's loader (boards.json chips.bootloader: the K1 family's, ...)
    let host_has_loaders =
        m.host.as_ref().and_then(|(b, v)| crate::board::Board::of(b, v.as_deref())).is_some_and(|b| b.chips_bootloader());
    let mut refused: Vec<String> = Vec::new();
    let mut out = Output::default();
    let mut d = Map::new();
    // the figures a calibration finds: the configuration's, as it is now
    let (with_calibration, said) = calibrated(m, cfg);
    let m = &with_calibration;
    out.calibration = said;
    let mech = &m.mechanics;

    let kin = mech["kinematics"]["type"].as_str().unwrap_or("cartesian");
    if kin != "cartesian" && kin != "corexy" {
        refused.push(format!("mechanics.kinematics.type: \"{kin}\" - today's runtime moves cartesian and corexy machines only (it needs the kinematics module)"));
    }
    d.insert("name".into(), json!(m.title));
    d.insert("kinematics".into(), json!(kin));
    d.insert("corexy".into(), json!(kin == "corexy"));

    // what is guessed, each with its place in cfg.rs's order of saying them
    let mut guesses: Vec<(u32, String)> = Vec::new();
    // ---- the chips
    let mut chips = Vec::new();
    // the SoC's own core (the SPARKX i8's own board): an emulator of its own, not one of the chips the pins are numbered by
    let mut core: Option<Value> = None;
    let mut absent: Vec<String> = Vec::new();
    for c in m.chips.iter().filter(|c| c.core) {
        let mut e = Map::new();
        e.insert("name".into(), json!(c.id));
        e.insert("family".into(), json!(c.family));
        e.insert("serial".into(), json!(c.serial));
        if let Some(fw) = fw {
            let found = match &c.firmware_file {
                Some(file) => fw.join(file).is_file().then(|| fw.join(file)),
                None => c.firmware.as_deref().and_then(|prefix| crate::cfg::newest_firmware(fw, prefix)),
            };
            match found {
                Some(file) => {
                    let name = file.file_name().unwrap_or_default().to_string_lossy().to_string();
                    guesses
                        .push((5, format!("chip \"{}\" is the SoC's own RISC-V core ({name}): it runs, nothing is on its pins yet", c.id)));
                    e.insert("firmware".into(), json!(name));
                }
                None => refused.push(format!(
                    "boards.{}: chip {} (the SoC's own core) has no firmware ({}) in {}",
                    c.board,
                    c.id,
                    c.firmware_file.clone().unwrap_or_else(|| format!("{}*.bin", c.firmware.as_deref().unwrap_or("?"))),
                    fw.display()
                )),
            }
        }
        if core.replace(Value::Object(e)).is_some() {
            refused.push(format!("boards.{}: a second core of the SoC - today's runtime has one", c.board));
        }
        absent.push(c.id.clone());
    }
    // a pin of the core: nothing on it is simulated yet
    let on_core = |pin: &super::Pin| m.chips[pin.chip].core;
    for c in m.chips.iter().filter(|c| !c.core) {
        let mut e = Map::new();
        e.insert("name".into(), json!(c.id));
        e.insert("family".into(), json!(c.family));
        e.insert("serial".into(), json!(c.serial));
        if let Some(fw) = fw {
            // its firmware: the one file its board names (a chip whose builds do not say what they are for), or
            // the newest of those that begin as the board says
            let mut found = match &c.firmware_file {
                Some(file) => fw.join(file).is_file().then(|| fw.join(file)),
                None => c.firmware.as_deref().and_then(|prefix| crate::cfg::newest_firmware(fw, prefix)),
            };
            // (a chip whose board names no firmware - a board that is only a chip - or whose maker's file is not there - a
            // K1 mainboard on a Raspberry Pi, with your own Klipper build: the file given under its name when the printer was made)
            if found.is_none() {
                found = super::unknown::own_firmware(fw, &c.id);
            }
            // nothing for this chip in the package: another chip's firmware in its place, where its board says whose
            if let (None, Some((of, cfg_name)), Some(prefix)) = (&found, &c.stand_in, &c.firmware) {
                let donor = m.chips.iter().find(|x| &x.id == of).and_then(|x| Some((x, x.firmware.as_deref()?)));
                if let Some((donor, donor_prefix, file)) = donor.and_then(|(x, dp)| Some((x, dp, crate::cfg::newest_firmware(fw, dp)?))) {
                    let name = file.file_name().unwrap_or_default().to_string_lossy().to_string();
                    e.insert("stand_in".into(), json!({"of": donor.id, "as": crate::cfg::stand_in_name(&name, donor_prefix, prefix)}));
                    e.insert("cfg_name".into(), json!(cfg_name));
                    let donor_name = if donor.id == "mcu" { "mcu".to_string() } else { format!("{}_mcu", donor.id) };
                    guesses.push((
                        5,
                        format!("chip \"{cfg_name}\" has no firmware in the package: the firmware of \"{donor_name}\" runs in its place"),
                    ));
                    found = Some(file);
                }
            }
            let firmware_file = found.clone();
            match found {
                Some(file) => {
                    e.insert("firmware".into(), json!(file.file_name().unwrap_or_default().to_string_lossy()));
                }
                None => refused.push(format!(
                    "boards.{}: chip {} has no firmware ({}) in {}",
                    c.board,
                    c.id,
                    c.firmware_file.clone().unwrap_or_else(|| format!("{}*.bin", c.firmware.as_deref().unwrap_or("?"))),
                    fw.display()
                )),
            }
            // (cfg.rs says the board's wiring only with the firmware it names)
            if let Some(wiring) = &c.wiring {
                e.insert("board".into(), json!(wiring));
            }
            // (the crystal that clocks it, where the board says: an emulated STM32F4 runs from it)
            if let Some(hz) = c.crystal_hz {
                e.insert("crystal_hz".into(), json!(hz));
            }
            // (Creality's loader in front of its program, where the board says: the chip starts in it on a computer whose
            // board does not already put that loader in front of all its chips - a K1 mainboard on a Raspberry Pi)
            if let Some(id) = c.loader.as_ref().filter(|_| !host_has_loaders) {
                e.insert("loader".into(), json!(id));
            }
            // how Klipper tells the chip on USB or CAN (after its firmware, as cfg.rs writes it)
            super::identity::lower(c, firmware_file.as_deref(), &mut e, &mut out.from_firmware);
        } else {
            super::identity::lower(c, None, &mut e, &mut out.from_firmware);
        }
        chips.push(Value::Object(e));
    }
    // a motor whose own controller hangs on a line behind the chip that steps it (motor/closed-loop with "behind":
    // the file of that controller's parameters - the K2's extruder behind its tool head's chip): the chip's "behind"
    for p in m.parts.iter().filter(|p| p.rule == "motor") {
        let Some(file) = par(&p.params, "behind").as_str() else { continue };
        match (crate::board::data_file(file), p.signals.get("step")) {
            (Some(text), Some(step)) => {
                chips[step.chip]["behind"] = json!(text);
            }
            _ => refused.push(format!(
                "parts.{}.set.behind: \"{file}\" is not a file of controller parameters this version has (rs485-k2-extruder.txt)",
                p.id
            )),
        }
    }
    d.insert("mcus".into(), Value::Array(chips));
    d.insert("absent".into(), json!(absent));
    if let Some(core) = core {
        d.insert("core".into(), core);
    }

    // ---- the axes X, Y, Z, E and their drivers
    let mut axes = Vec::new();
    let mut drivers: Vec<Value> = Vec::new();
    // where the frame stops X and Y: for a joint that says "hard_stops" and has no end switch (its axis homes by
    // running against the frame: "sensorless") - cfg.rs's "travel", and its guess
    let mut travel = vec![json!([0, 0]), json!([0, 0])];
    let mut sensorless = false;
    // what is guessed, each with its place in cfg.rs's order of saying them
    // motors the chip drives with its own H-bridges (no driver chip: "in-chip")
    let mut in_chip_motors = 0;
    for (i, axis) in ["x", "y", "z", "e"].iter().enumerate() {
        let motor = mech["kinematics"]["motors"][*axis].as_str().and_then(|id| m.part(id));
        let joint = &mech["joints"][*axis];
        let Some(p) = motor else {
            axes.push(json!({"step": null, "dir": null, "stop": null, "dir_low_is_up": false, "steps_per_mm": 200.0 * 16.0 / 40.0, "driver": -1, "stop_at": 0, "stop_high": false}));
            continue;
        };
        let pin = |s: &str| p.signals.get(s).filter(|x| !on_core(x)).map(|x| json!(x.text())).unwrap_or(Value::Null);
        // steps per mm: cfg.rs's full_steps_per_rotation * microsteps * gear / rotation_distance
        let mut microsteps = p.driver.as_ref().map(|dr| f(par(&dr.params, "microsteps"))).unwrap_or(16.0);
        let mut amps = p.driver.as_ref().map(|dr| f(par(&dr.params, "run_current"))).unwrap_or(0.0);
        if let Some(dr) = &p.driver {
            for (name, key, own) in &dr.by_firmware {
                let (v, said) = imposed(p, name, key, *own, cfg);
                out.from_firmware.push(said);
                match name.as_str() {
                    "microsteps" => microsteps = v,
                    "run_current" => amps = v,
                    _ => {}
                }
            }
        }
        let steps = f(par(&p.params, "steps_per_rev")) * microsteps * 1.0 / f(&joint["mm_per_rev"]);
        // the joint's end switch (X, Y, Z; not the filament's)
        let mut switch = m.parts.iter().find(|s| s.rule == "endstop" && s.raw["at"]["joint"] == *axis).filter(|_| i < 3);
        let (stop, stop_at, stop_high) = match switch.and_then(|s| Some((s, s.signals.get("signal")?))) {
            Some((s, pin)) => {
                // a switch its chip copies onto a line to another chip ("via": that end of the line - the Hi's X switch
                // on the tool head, [io_remap]): the firmware reads it at the line's other end, and so does the runtime
                let via = s.raw["via"].as_str();
                let far = m.wires.iter().find_map(|w| {
                    if via == Some(&w.ends[0]) {
                        Some(&w.b)
                    } else if via == Some(&w.ends[1]) {
                        Some(&w.a)
                    } else {
                        None
                    }
                });
                if via.is_some() && far.is_none() {
                    refused.push(format!(
                        "parts.{}.via: {} is not an end of a line between two chips (\"nets\": a join of two \"line\" connectors)",
                        s.id, s.raw["via"]
                    ));
                }
                // ... or it is put where it is and the chip's own firmware carries it across (via_read "switch": the i7)
                let at_switch = far.is_some() && par(&s.params, "via_read") == "switch";
                if at_switch {
                    guesses.push((41, format!("the X end switch is on the tool head ({}), copied to the mainboard by the tool head's chip; it reads {} when pressed",
                                              pin.text(), if par(&s.params, "pressed") == "high" { "high" } else { "low" })));
                }
                let read = if at_switch { pin } else { far.unwrap_or(pin) };
                if on_core(read) {
                    // read by the SoC's own core: not simulated yet - the axis is described as one without a switch
                    switch = None;
                    (Value::Null, json!(0), false)
                } else {
                    (json!(read.text()), json!(f(&s.raw["at"]["pos"])), par(&s.params, "pressed") == "high")
                }
            }
            None => (Value::Null, json!(0), false),
        };
        // (with an end switch as well - the Creator 5's X and Y - the frame is there all the same, and the axis is
        // not homed against it)
        if let (true, true, Some(lo), Some(hi)) =
            (i < 2, joint["hard_stops"] == true, joint["range"][0].as_f64(), joint["range"][1].as_f64())
        {
            sensorless |= switch.is_none();
            travel[i] = json!([lo, hi]);
            guesses.push((10, format!("where the frame stops {}: [{lo}, {hi}]", p.cfg)));
        }
        let mut driver = -1i64;
        if let (Some(dr), Some(uart)) =
            (p.driver.as_ref().filter(|dr| dr.interface == "uart"), p.signals.get("uart").filter(|x| !on_core(x)))
        {
            driver = drivers.len() as i64;
            let tx = p.signals.get("uart_tx").unwrap_or(uart);
            drivers.push(addressed(
                json!({"tx": tx.text(), "rx": uart.text(), "diag": pin("diag"), "version": par(&dr.params, "version")}),
                dr,
            ));
        }
        // a driver on an SPI controller of its chip (the Snapmaker U1's X and Y TMC2240s)
        if let (Some(dr), Some(cs)) = (p.driver.as_ref().filter(|dr| dr.interface == "spi"), p.signals.get("cs").filter(|x| !on_core(x))) {
            driver = drivers.len() as i64;
            let mut d = json!({"cs": cs.text(), "spi": par(&dr.params, "spi"), "diag": pin("diag"), "diag_low": par(&dr.params, "diag_active") != "high",
                               "version": par(&dr.params, "version")});
            // ... or on a software bus of its chip (the Plus 4's): its clock and data lines, which an emulated chip drives itself
            if let (Some(clk), Some(mosi), Some(miso)) = (p.signals.get("clk"), p.signals.get("mosi"), p.signals.get("miso")) {
                d["clk"] = json!(clk.text());
                d["mosi"] = json!(mosi.text());
                d["miso"] = json!(miso.text());
            }
            drivers.push(d);
        }
        let mut a = json!({"step": pin("step"), "dir": pin("dir"), "stop": stop, "dir_low_is_up": f(par(&p.params, "sense")) < 0.0,
                           "steps_per_mm": steps, "driver": driver, "stop_at": stop_at, "stop_high": stop_high});
        // a switch at the high end of X or Y: pressed at and above its place - not a motor's "stalled" line that the
        // axis is homed by (endstop/motor-stall, the K2's X: that line is the cutter's as well, below)
        let stall_line = switch.is_some_and(|s| defs.get("devices", &s.is).is_some_and(|ty| ty["netlist"]["stall_line"] == true));
        if let (true, Some(s), Some(lo), Some(hi)) = (i < 2 && !stall_line, switch, joint["range"][0].as_f64(), joint["range"][1].as_f64())
        {
            let home = f(&s.raw["at"]["pos"]);
            if (home - hi).abs() < (home - lo).abs() {
                a["stop_above"] = json!(true);
            }
        }
        // a motor the chip drives itself: its step, direction and enable "pins" are bits the firmware sets, its
        // coils are simulated from the motor's own figures and the current the firmware runs it at
        if let Some(dr) = p.driver.as_ref().filter(|dr| dr.interface == "in-chip") {
            a["in_chip"] = json!(true);
            a["enable"] = pin("en");
            a["enable_low"] = json!(par(&dr.params, "enable") != "high");
            a["stall"] = if switch.is_some() { Value::Null } else { pin("stall") };
            if dr.cfg.is_some() {
                a["motor"] = json!({"ohm": f(par(&p.params, "ohm")), "henry": f(par(&p.params, "henry")), "volt_per_rad_s": f(par(&p.params, "volt_per_rad_s")),
                                    "full_steps": f(par(&p.params, "steps_per_rev")), "microsteps": microsteps, "amps": amps,
                                    "sense_volt_per_amp": f(par(&dr.params, "sense_volt_per_amp"))});
            }
            in_chip_motors += 1;
        }
        axes.push(a);
    }
    if in_chip_motors > 0 {
        guesses.push((11, format!("{in_chip_motors} motors are driven by the mainboard's chip itself: their coils are simulated from the [mclib] \
                                   figures, without load or inertia; an axis is where the steps the firmware counts put it, the frame apart")));
        // how far a motor still turns after the carriage has met the frame (the belts give): the joints' "give"
        let give = [mech["joints"]["x"]["give"].as_f64().unwrap_or(0.5), mech["joints"]["y"]["give"].as_f64().unwrap_or(0.7)];
        d.insert("frame_give".into(), json!(give));
        guesses.push((
            12,
            format!("how far the belts give when the carriage stands against the frame: {} mm in X, {} mm in Y", give[0], give[1]),
        ));
    }
    // a further motor of an axis, or a further tool's extruder: it moves nothing of its own in today's runtime,
    // but its driver chip is there and answers (the firmware asks every one)
    let changer = &mech["changer"];
    let moving: Vec<&str> = mech["kinematics"]["motors"].as_object().into_iter().flatten().filter_map(|(_, v)| v.as_str()).collect();
    for p in m.parts.iter().filter(|p| p.rule == "motor" && !moving.contains(&p.id.as_str())) {
        if let (Some(dr), Some(uart)) =
            (p.driver.as_ref().filter(|dr| dr.interface == "uart"), p.signals.get("uart").filter(|x| !on_core(x)))
        {
            let tx = p.signals.get("uart_tx").unwrap_or(uart);
            drivers.push(addressed(
                json!({"tx": tx.text(), "rx": uart.text(), "diag": p.signals.get("diag").map(|x| json!(x.text())).unwrap_or(Value::Null), "version": par(&dr.params, "version")}),
                dr,
            ));
        }
    }
    d.insert("axes".into(), Value::Array(axes));
    d.insert("drivers".into(), Value::Array(drivers));
    d.insert("travel".into(), Value::Array(travel));
    d.insert("sensorless".into(), json!(sensorless));
    // Z without a switch as well: the bed goes down until its motor stalls on the frame's bottom (mechanics.joints.z.frame_at,
    // the Snapmaker U1's)
    if let Some(at) = mech["joints"]["z"]["frame_at"].as_f64() {
        d.insert("z_stall_at".into(), json!(at));
        guesses.push((10, format!("where the frame's bottom stops the bed: the nozzle {at} mm over it")));
    }

    // ---- the figures of the mechanics
    let size = &mech["bodies"]["bed"]["size"];
    let bed = [f(&size[0]), f(&size[1])];
    d.insert("bed_size".into(), json!(bed));
    d.insert("height".into(), json!(f(&mech["joints"]["z"]["range"][1])));
    // where the simulation begins: over the bed's middle, 20 mm up - or the machine's own "start"
    let start = &mech["start"];
    d.insert(
        "start".into(),
        if start.is_array() { json!([f(&start[0]), f(&start[1]), start[2]]) } else { json!([bed[0] / 2.0, bed[1] / 2.0, 20]) },
    );

    // ---- the parts, each by its rule, in the file's order
    let mut gauges = Vec::new();
    let mut thermistors = Vec::new();
    let mut fans = Vec::new();
    let mut low = Map::new();
    let mut low_parts = 0;
    // filament switches that are high with filament in them (the Ender-3 V4's, the SV08's)
    let mut high = Map::new();
    let mut z_limits = Map::new();
    let mut chamber_fans: Vec<(Value, (String, String))> = Vec::new();
    let mut analogue_guess = None;
    // Hall filament width sensors (filament/hall-width)
    let mut widths: Vec<&Part> = Vec::new();
    // CS1237s ([prtouch_v3]): Some(read as CS1237s, not as HX711s)
    let mut cs1237: Option<bool> = None;
    let mut hotends = Vec::new();
    let mut heaters = Vec::new();
    let mut accels = Vec::new();
    let mut leds = Vec::new();
    // heaters read through a curve of the machine's own (thermistor/table: the SV08's) - "thermistor_tables"
    let mut tables = Map::new();
    // a further motor of Z (the SV08's four: mechanics.kinematics.z_motors)
    let z_listed: Vec<&str> = mech["kinematics"]["z_motors"].as_array().into_iter().flatten().filter_map(|z| z["motor"].as_str()).collect();
    let mut doors = Map::new();
    // the Snapmaker U1's: the heads' coils, the mains watch and the heads' power-loss lines, the feeders' wheels, the
    // docks' and heads' analogue sensors - each head numbered as the changer's docks are
    let (mut coils, mut lost, mut feeders, mut analog) = (Vec::new(), Vec::new(), Vec::new(), Vec::new());
    let mut mains: Option<String> = None;
    let docks_back = changer["model"] == "docks-back";
    let head_of_tool =
        |tool: &Value| changer["docks"].as_array().and_then(|ks| ks.iter().position(|k| &k["tool"] == tool)).map_or(-1, |n| n as i64);
    let head_of_body = |body: &Value| {
        mech["tools"].as_array().and_then(|ts| ts.iter().find(|t| &t["body"] == body)).map_or(-1, |t| head_of_tool(&t["id"]))
    };
    // the Creator 5's odd analogue inputs, by what each reads
    let mut monitors: Map<String, Value> = Map::new();
    // what the tool changer names: its lock's motor and switch, each holder's two switches
    let named = |key: &str| changer["lock"][key].as_str().map(str::to_string);
    let mut dock_switches: Vec<&str> =
        changer["docks"].as_array().into_iter().flatten().flat_map(|k| [k["docked"].as_str(), k["grabbed"].as_str()]).flatten().collect();
    // (the K3's nozzle changer: the head's switch, the clamp's, the calibration buttons)
    dock_switches.extend([changer["head"].as_str(), changer["clamp"]["stop"].as_str()].into_iter().flatten());
    dock_switches.extend(changer["buttons"].as_array().into_iter().flatten().filter_map(|b| b["part"].as_str()));
    for p in &m.parts {
        // a part on a pin of the SoC's own core (the axes' motors and switches are the axes' above)
        if !["motor", "endstop"].contains(&p.rule.as_str()) && p.signals.iter().any(|(s, pin)| s != "en" && on_core(pin)) {
            out.report.push(format!(
                "{} ({}): on a pin of the SoC's own core, which today's runtime does not simulate yet - left out",
                p.id, p.is
            ));
            out.left_out.push((p.id.clone(), ON_CORE));
            continue;
        }
        match p.rule.as_str() {
            "motor" | "endstop" => {
                let used = if p.rule == "motor" {
                    mech["kinematics"]["motors"].as_object().is_some_and(|ms| ms.values().any(|v| v == &json!(p.id)))
                        || z_listed.contains(&p.id.as_str())
                } else {
                    ["x", "y", "z"].contains(&p.raw["at"]["joint"].as_str().unwrap_or(""))
                };
                let of_changer = Some(&p.id) == named(if p.rule == "motor" { "motor" } else { "stop" }).as_ref()
                    || (p.rule == "motor" && changer.is_object() && p.raw["drives"] == "e");
                if !used && !of_changer {
                    out.report.push(format!(
                        "{} ({}): today's runtime has the motors and end switches of X, Y, Z and E only - left out",
                        p.id, p.is
                    ));
                    out.left_out.push((p.id.clone(), "motors and switches beyond X, Y, Z and E"));
                }
            }
            "hotend" | "bed" => {
                // a heater with the thermistor that senses it: one entry, the analogue channel from the chip family
                let key = p.rule.as_str();
                // a further hot end (a machine with several tools): one of "hotends", in the file's order
                let further = key == "hotend" && d.contains_key(key);
                if key == "bed" && d.contains_key(key) {
                    refused.push(format!("parts.{}: a second heated bed - today's runtime has one", p.id));
                    continue;
                }
                let sensor = m.parts.iter().find(|t| t.rule == "thermistor" && t.raw["senses"] == json!(p.id));
                let adc = sensor
                    .and_then(|t| t.signals.get("signal"))
                    .and_then(|pin| Some((json!(pin.chip), crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)));
                // a thermocouple converter in the thermistor's place (a MAX6675 on three pins of a chip): no analogue
                // input; the emulator answers the chip's reads on those pins with the heater's temperature
                let converter = sensor
                    .filter(|_| key == "hotend" && !further && !d.contains_key("thermocouple"))
                    .and_then(|t| Some((t, defs.get("devices", &t.is)?["netlist"]["thermocouple"].as_str()?.to_string())))
                    .and_then(|(t, kind)| Some((kind, t.signals.get("cs")?, t.signals.get("clk")?, t.signals.get("miso")?)));
                let adc = match (&converter, adc) {
                    (Some(_), _) => Some((json!(-1), 0)),
                    (None, adc) => adc,
                };
                if let Some((kind, cs, clk, miso)) = &converter {
                    d.insert("thermocouple".into(), json!({"type": kind, "cs": cs.text(), "clk": clk.text(), "miso": miso.text()}));
                }
                match (p.signals.get("gate"), adc) {
                    (Some(gate), Some((chip, channel))) => {
                        let mut h = json!({"pin": gate.text(), "adc_mcu": chip, "adc_channel": channel});
                        if p.connector["active"] == "low" {
                            h["heat_low"] = json!(true);
                        }
                        // its power: said only where it is not the runtime's own figure for that heater (so that a
                        // stock machine's description stays byte for byte what cfg.rs makes)
                        let watts = f(par(&p.params, "watts"));
                        if watts > 0.0 && watts != heater_default_watts(key) {
                            h["watts"] = json!(watts);
                        }
                        // its thermistor's own curve (three points and its connector's pull-up), where its type has one
                        if let (false, Some(t), Some(points)) =
                            (further, sensor, sensor.and_then(|t| t.params.get("points")).and_then(Value::as_array))
                        {
                            tables.insert(
                                key.to_string(),
                                json!({"points": points.iter().map(|pt| json!([f(&pt[0]), f(&pt[1])])).collect::<Vec<_>>(),
                                                                  "pullup": t.connector["pullup_ohm"].as_f64().unwrap_or(4700.0)}),
                            );
                        }
                        if further {
                            hotends.push(h);
                        } else {
                            d.insert(key.into(), h);
                        }
                    }
                    _ => {
                        out.report.push(format!(
                            "{} ({}): no thermistor senses it (\"senses\": \"{}\" on a thermistor): today's runtime needs both - left out",
                            p.id, p.is, p.id
                        ));
                        out.left_out.push((p.id.clone(), "heaters without a thermistor"));
                    }
                }
            }
            "thermistor" if p.raw["senses"].is_null() => {
                // a thermistor on no heater: the first one in the chamber (its "mount" says so) feels the enclosure's
                // air, any other the room - by the name of its section, as cfg.rs has them
                let adc = p
                    .signals
                    .get("signal")
                    .and_then(|pin| Some((pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)));
                match adc {
                    Some((chip, channel)) if p.raw["mount"]["body"] == "chamber" && !d.contains_key("chamber") => {
                        d.insert("chamber".into(), json!({"mcu": chip, "channel": channel}));
                    }
                    Some((chip, channel)) => thermistors
                        .push(json!({"mcu": chip, "channel": channel, "name": p.cfg.split_whitespace().last().unwrap_or(&p.cfg)})),
                    None => refused.push(format!("parts.{}: its pin has no analogue input", p.id)),
                }
            }
            "thermistor" => {
                let heater = p.raw["senses"].as_str().and_then(|h| m.part(h));
                if !heater.is_some_and(|h| h.rule == "hotend" || h.rule == "bed" || h.rule == "heater") {
                    refused.push(format!("parts.{}: a thermistor that senses \"{}\", which is not a heater fitted in this machine - this version's bridge has no rule for it (take \"senses\" out: it then feels the room, or the chamber with \"mount\": {{\"body\": \"chamber\"}})",
                                         p.id, p.raw["senses"].as_str().unwrap_or("?")));
                }
            }
            "heater" => {
                // a heater besides the hot ends and the bed (Klipper's [heater_generic NAME]): with its thermistor's
                // own curve and pull-up, and what it heats - the chamber's air or a lump of its own
                let sensor = m.parts.iter().find(|t| t.rule == "thermistor" && t.raw["senses"] == json!(p.id));
                let adc = sensor
                    .and_then(|t| t.signals.get("signal"))
                    .and_then(|pin| Some((pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)));
                let points: Option<Vec<Value>> = sensor
                    .and_then(|t| defs.get("devices", &t.is))
                    .and_then(|ty| ty["netlist"]["points"].as_array())
                    .map(|pts| pts.iter().map(|pt| json!([f(&pt[0]), f(&pt[1])])).collect());
                match (p.signals.get("gate"), adc, points) {
                    (Some(gate), Some((chip, channel)), Some(points)) => {
                        let chamber = par(&p.params, "role") == "chamber";
                        let (watts, k_per_watt, joule_per_k) = if chamber { (200.0, 0.5, 100.0) } else { (40.0, 2.0, 150.0) };
                        let or = |name: &str, default: f64| par(&p.params, name).as_f64().unwrap_or(default);
                        let mut h = json!({"name": p.cfg.split_whitespace().nth(1).unwrap_or(&p.id), "section": p.cfg, "pin": gate.text(), "adc_mcu": chip, "adc_channel": channel,
                                           "sensor": {"points": points, "pullup": sensor.and_then(|t| t.connector["pullup_ohm"].as_f64()).unwrap_or(4700.0)},
                                           "role": if chamber { "chamber" } else { "body" }, "watts": or("watts", watts), "k_per_watt": or("k_per_watt", k_per_watt),
                                           "joule_per_k": or("joule_per_k", joule_per_k)});
                        if p.connector["active"] == "low" {
                            h["heat_low"] = json!(true);
                        }
                        heaters.push(h);
                    }
                    (_, _, None) if sensor.is_some() => refused.push(format!("parts.{}: the type of its thermistor ({}) says no curve (\"points\"): this version's bridge cannot read it for a further heater",
                                                                           p.id, sensor.map(|t| t.is.as_str()).unwrap_or("?"))),
                    _ => {
                        out.report.push(format!("{} ({}): no thermistor senses it (\"senses\": \"{}\" on a thermistor): today's runtime needs both - left out", p.id, p.is, p.id));
                        out.left_out.push((p.id.clone(), "heaters without a thermistor"));
                    }
                }
            }
            "monitor" => {
                // an analogue input the Creator 5's firmware reads something else than a temperature from
                match p
                    .signals
                    .get("signal")
                    .and_then(|pin| Some((pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)))
                {
                    Some((chip, channel)) => {
                        monitors
                            .insert(par(&p.params, "reads").as_str().unwrap_or("").to_string(), json!({"mcu": chip, "channel": channel}));
                    }
                    None => refused.push(format!("parts.{}: its pin has no analogue input", p.id)),
                }
            }
            "switch" => {
                // a plain switch: a door's or the lid's by what it is fixed to; a tool holder's by the changer naming it
                let body = p.raw["mount"]["body"].as_str().unwrap_or("");
                match (p.signals.get("signal"), body) {
                    (Some(pin), "door" | "lid") => {
                        if !doors.contains_key(body) {
                            doors.insert(body.to_string(), json!({"pin": pin.text(), "closed_low": par(&p.params, "closed") != "high"}));
                        }
                    }
                    _ if dock_switches.contains(&p.id.as_str()) => {}
                    _ => {
                        out.report.push(format!("{} ({}): a switch that is neither a door's or the lid's (\"mount\": {{\"body\": \"door\"}}) nor one the tool changer names - left out", p.id, p.is));
                        out.left_out.push((p.id.clone(), "switches that are not a door's or the tool changer's"));
                    }
                }
            }
            "probe" => match p.signals.get("signal") {
                Some(pin) if !d.contains_key("probe") => {
                    let mut probe = json!({"pin": pin.text(), "invert": par(&p.params, "triggered") != "high", "z": 2.0});
                    match p.signals.get("coil") {
                        // a pin on the carriage pushed up by what it touches, sensed by a coil its chip counts
                        Some(coil) => {
                            let (hz, hz_per_mm) = (f(par(&p.params, "hz")), f(par(&p.params, "hz_per_mm")));
                            probe["coil"] = json!({"pin": coil.text(), "hz": hz, "hz_per_mm": hz_per_mm});
                            probe["z"] = json!(0.0);
                            let at = &p.raw["mount"]["at"];
                            let off = [f(&at[0]), f(&at[1])];
                            d.insert("probe_offset".into(), json!(off));
                            guesses.push((50, format!("the probe is a pin on the carriage, sensed by a coil the {} chip counts: {} MHz with the pin free, {} kHz more for each \
                                                       millimetre it is pushed in (the firmware triggers at a 20-count change: about {:.3} mm); it sits at {:?} mm from the \
                                                       carriage's place (the factory calibration's figures) - not measured", m.chips[pin.chip].id, hz / 1e6,
                                                      hz_per_mm / 1e3, 20.0 / (144e6 * 500.0 / hz) * hz / hz_per_mm, off)));
                        }
                        None => {
                            guesses.push((50, "the switch probe closes with the nozzle 2 mm over the bed".to_string()));
                            // beside the nozzle (the SV08's: [probe] x_offset, y_offset)
                            let at = &p.raw["mount"]["at"];
                            if at.is_array() && (f(&at[0]) != 0.0 || f(&at[1]) != 0.0) {
                                d.insert("probe_offset".into(), json!([f(&at[0]), f(&at[1])]));
                            }
                        }
                    }
                    d.insert("probe".into(), probe);
                }
                Some(_) => refused.push(format!("parts.{}: a second probe - today's runtime has one", p.id)),
                None => {}
            },
            "fixture" => {
                // the cup in the bed that a tool's tip is lowered into: on a spring, sensed by a coil its chip counts
                if let Some(coil) = p.signals.get("coil").filter(|_| !d.contains_key("fixture")) {
                    let at = &p.raw["mount"]["at"];
                    let (hz, hz_per_mm, radius, depth) =
                        (f(par(&p.params, "hz")), f(par(&p.params, "hz_per_mm")), f(par(&p.params, "radius")), f(par(&p.params, "depth")));
                    d.insert("fixture".into(), json!({"pin": coil.text(), "hz": hz, "hz_per_mm": hz_per_mm, "x": f(&at[0]), "y": f(&at[1]), "radius": radius, "depth": depth}));
                    guesses.push((51, format!("the {}'s cup in the bed under the build plate, at X {} Y {} (T0's factory calibration): {radius} mm for a tip's \
                                               middle to move in it, its bottom {depth} mm under the bed's top, on a spring sensed by a coil ({} MHz, {} kHz for each \
                                               millimetre it is pressed) - not measured", m.chips[coil.chip].id, f(&at[0]), f(&at[1]), hz / 1e6, hz_per_mm / 1e3)));
                }
            }
            "touch" => match (p.signals.get("control"), p.signals.get("signal")) {
                (Some(c), Some(s)) if !d.contains_key("touch") => {
                    d.insert("touch".into(), json!({"control": c.text(), "signal": s.text()}));
                }
                _ => refused.push(format!("parts.{}: a second touch probe - today's runtime has one", p.id)),
            },
            "gauge" => {
                // where it carries the bed ("mount": {"body": "bed", "at": [x, y, z]}); one in the tool head: 0, 0
                let at = &p.raw["mount"]["at"];
                let (x, y) = if p.raw["mount"]["body"] == "bed" && at.is_array() { (f(&at[0]), f(&at[1])) } else { (0.0, 0.0) };
                // read by an HX711 the chip clocks, or - its amplifier's voltage - by the chip's own analogue input
                let entry = match (p.signals.get("clock"), p.signals.get("data"), p.signals.get("signal")) {
                    // (a CS1237, [prtouch_v3]'s: said so - "read_as": "hx711" where the firmware reads it as one)
                    (Some(ck), Some(da), _) if p.is.ends_with("/cs1237") => {
                        cs1237 = Some(par(&p.params, "read_as") != "hx711");
                        Some(json!({"clock": ck.text(), "data": da.text(), "cs1237": par(&p.params, "read_as") != "hx711", "x": x, "y": y}))
                    }
                    (Some(ck), Some(da), _) => Some(json!({"clock": ck.text(), "data": da.text(), "x": x, "y": y})),
                    (_, _, Some(pin)) => match crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin) {
                        Some(channel) => {
                            analogue_guess = Some(format!(
                                "the sensor on an analogue input: half scale (2048) at rest, rising {} of 4095 per mm pressed",
                                par(&p.params, "counts_per_mm")
                            ));
                            Some(json!({"adc_mcu": pin.chip, "adc_channel": channel, "x": x, "y": y}))
                        }
                        None => {
                            refused.push(format!("parts.{}: its pin has no analogue input", p.id));
                            None
                        }
                    },
                    _ => None,
                };
                if let Some(entry) = entry {
                    if gauges.is_empty() {
                        d.insert("gauge_per_mm".into(), par(&p.params, "counts_per_mm").clone());
                    }
                    gauges.push(entry);
                }
            }
            "filament-switch" => {
                if par(&p.params, "present") == "low" {
                    low_parts += 1;
                    if let Some(pin) = p.signals.get("signal") {
                        low.insert(low.len().to_string(), json!(pin.text()));
                    }
                } else if let Some(pin) = p.signals.get("signal") {
                    high.insert(high.len().to_string(), json!(pin.text()));
                }
            }
            // a filament width sensor's two analogue outputs: lowered after the switches, whose numbers its filament follows
            "filament-width" => widths.push(p),
            // the switch at the filament cutter (the Ender-3 V4's, simulated without filament boxes): pressed while the
            // tool head pushes the cutter's lever in
            // the switch beside a lever the head strikes (the K1 CFS kit's): lowered with the lever, after the rest
            // (`super::kit`), where cfg.rs's description had the kit's
            "cut-switch" if m.parts.iter().any(|l| l.rule == "struck-lever") => {}
            "cut-switch" => {
                if let Some(pin) = p.signals.get("signal") {
                    let high = par(&p.params, "rest") == "high";
                    guesses.push((41, format!("the switch at the filament cutter ({}) reads {} with the blade at rest and changes while the head pushes the lever in",
                                              pin.text(), if high { "high" } else { "low" })));
                    if d.insert("cut_switch".into(), json!(pin.text())).is_some() {
                        refused.push(format!("parts.{}: a second switch at the cutter - today's runtime has one", p.id));
                    }
                    d.insert("cut_switch_high".into(), json!(high));
                }
            }
            // the coil around a head's nozzle ([inductance_coil]): with nothing touching it swings in the middle of what the
            // firmware allows
            "coil" => {
                if let Some(pin) = p.signals.get("signal") {
                    let hz = ((f(par(&p.params, "min_hz")) + f(par(&p.params, "max_hz"))) / 2.0).round();
                    coils.push(json!({"pin": pin.text(), "head": head_of_body(&p.raw["mount"]["body"]), "hz": hz}));
                }
            }
            "mains" => {
                if let Some(pin) = p.signals.get("signal") {
                    if mains.replace(pin.text()).is_some() {
                        refused.push(format!("parts.{}: a second mains watch - today's runtime has one", p.id));
                    }
                }
            }
            "mains-lost" => lost.extend(p.signals.get("signal").map(|pin| json!({"pin": pin.text()}))),
            // a feeder's channel: its two wheels turn as the head's extruder moves the filament
            "feeder" => {
                let wheels: Vec<Value> =
                    ["wheel1", "wheel2"].iter().filter_map(|w| p.signals.get(*w)).map(|pin| json!({"pin": pin.text()})).collect();
                let mm = (31.4159 / f(par(&p.params, "ppr")).max(1.0) / 2.0 * 1000.0).round() / 1000.0;
                feeders.push(json!({"head": head_of_tool(par(&p.params, "tool")), "wheels": wheels, "mm": mm}));
            }
            // an analogue sensor of where a head is (the dock's, the carriage's contacts, the latch) or of the filament in it:
            // its level with every head in its dock, and the other one (the levels: guesses, not measured on a printer)
            "park" => {
                let adc = p
                    .signals
                    .get("signal")
                    .and_then(|pin| Some((pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)));
                let (sense, value, carried, what) = match par(&p.params, "senses").as_str() {
                    Some("carriage") => (2, 4095, 2785, "on the carriage"),
                    Some("latch") => (3, 4000, 150, "latched"),
                    Some("filament") => (4, 500, 4095, "filament"),
                    _ => (1, 150, 4000, "dock"),
                };
                match adc {
                    Some((chip, channel)) => analog.push(json!({"mcu": chip, "channel": channel, "value": value, "head": head_of_tool(par(&p.params, "tool")),
                                                                "carried": carried, "sense": sense, "name": format!("{} {what}", p.cfg.split_whitespace().last().unwrap_or(&p.cfg))})),
                    None => refused.push(format!("parts.{}: its pin has no analogue input", p.id)),
                }
            }
            // a port expander on two pins the chip's firmware makes an I2C bus of (the K3's PCF8574: which nozzle each hot end has)
            "i2c" => {
                if let (Some(scl), Some(sda), false) = (p.signals.get("scl"), p.signals.get("sda"), d.contains_key("i2c")) {
                    let kind = p.is.rsplit('/').next().unwrap_or("");
                    let pins = par(&p.params, "pins").as_u64().unwrap_or(0);
                    d.insert(
                        "i2c".into(),
                        json!([{"type": kind, "scl": scl.text(), "sda": sda.text(), "address": par(&p.params, "address"), "pins": pins}]),
                    );
                    guesses.push((
                        71,
                        format!(
                            "the {}'s pins read {pins:#x}: {}",
                            kind.to_uppercase(),
                            if pins == 0xaa { "four 0.4 mm nozzles" } else { "the nozzles the machine says" }
                        ),
                    ));
                }
            }
            // the eddy-current sensor each nozzle is passed over (the K3's [xyz_offset]): where its coil is, how it answers
            "eddy" => {
                if let Some(capture) = p.signals.get("capture") {
                    let at = &p.raw["mount"]["at"];
                    let (hz, rise) = (f(par(&p.params, "hz")), f(par(&p.params, "rise")));
                    d.insert("eddy".into(), json!({"capture": capture.text(), "enable": p.signals.get("enable").map(|x| json!(x.text())).unwrap_or(Value::Null),
                                                   "x": f(&at[0]), "y": f(&at[1]), "hz": par(&p.params, "hz"), "rise": par(&p.params, "rise"),
                                                   "width": f(par(&p.params, "width")), "reach": f(par(&p.params, "reach"))}));
                    guesses.push((74, format!("the eddy-current sensor: {} MHz, {} kHz more with a nozzle on it, falling off over {} mm sideways and {} mm of height",
                                              hz / 1e6, rise / 1000.0, f(par(&p.params, "width")), f(par(&p.params, "reach")))));
                }
            }
            // the switch the nozzle is pressed on (the SV08's, [probe_pressure]): where it stands on the bed, how high
            "pad" => {
                if let Some(pin) = p.signals.get("signal") {
                    let at = &p.raw["mount"]["at"];
                    let (x, y, top) = (f(&at[0]), f(&at[1]), f(par(&p.params, "top")));
                    guesses.push((53, format!("the nozzle's pressure switch stands at X {x} Y {y}, its top {top} mm above the bed, and closes when the nozzle touches it")));
                    if d.insert("pad".into(), json!({"pin": pin.text(), "low": par(&p.params, "pressed") != "high", "x": x, "y": y, "reach": f(par(&p.params, "reach")), "z": top})).is_some() {
                        refused.push(format!("parts.{}: a second pressure switch - today's runtime has one", p.id));
                    }
                }
            }
            // a strip of lights ([neopixel NAME])
            "led" => {
                if let Some(pin) = p.signals.get("signal") {
                    leds.push(json!({"name": p.cfg.split_whitespace().nth(1).unwrap_or("neopixel"), "pin": pin.text(),
                                     "count": par(&p.params, "count").as_i64().unwrap_or(1), "order": par(&p.params, "order").as_str().unwrap_or("GRB")}));
                }
            }
            // a plain light on a pin of its own ([output_pin NAME]): shown with its group's, as one more strip of lights
            // (qemu/hw/arm/printer_boards.c lamp_pin(): three bytes a light, red, green, blue)
            "lamp" => {
                if let Some(pin) = p.signals.get("gate") {
                    let named = p.cfg.split_whitespace().nth(1).unwrap_or(&p.id).to_string();
                    let group = par(&p.params, "group").as_str().filter(|g| !g.is_empty()).map(str::to_string).unwrap_or(named);
                    let color = par(&p.params, "color").as_str().unwrap_or("ffffff").to_ascii_lowercase();
                    if color.len() != 6 || !color.chars().all(|c| c.is_ascii_hexdigit()) {
                        refused.push(format!("parts.{}: \"color\": \"{color}\" is not a colour as RRGGBB", p.id));
                    }
                    let lamp = json!({"pin": pin.text(), "color": color, "low": p.connector["active"] == "low"});
                    match leds.iter_mut().find(|l| l["lamps"].is_array() && l["name"] == group.as_str()) {
                        Some(l) => {
                            let lamps = l["lamps"].as_array_mut().expect("a group of lamps");
                            if lamps.len() >= 8 {
                                refused.push(format!(
                                    "parts.{}: a ninth light in the group \"{group}\" - today's runtime shows 8 together",
                                    p.id
                                ));
                            }
                            lamps.push(lamp);
                            l["count"] = json!(lamps.len());
                        }
                        None => leds.push(json!({"name": group, "pin": Value::Null, "count": 1, "order": "RGB", "lamps": [lamp]})),
                    }
                }
            }
            // a screen the chip draws itself, with its knob (the SV08's UC1701); the buzzer beside it is the machine's buzzer
            "display" => {
                let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
                let beeper = m
                    .parts
                    .iter()
                    .find(|b| b.rule == "buzzer")
                    .and_then(|b| b.signals.get("signal"))
                    .map(|x| json!(x.text()))
                    .unwrap_or(Value::Null);
                let lcd = json!({"type": p.is.rsplit('/').next().unwrap_or(""), "cs": pin("cs"), "a0": pin("a0"), "rst": pin("rst"), "clk": pin("clk"), "mosi": pin("mosi"),
                                 "encoder_a": pin("encoder_a"), "encoder_b": pin("encoder_b"), "click": pin("click"), "click_low": par(&p.params, "click") != "high", "beeper": beeper});
                if d.insert("lcd".into(), lcd).is_some() {
                    refused.push(format!("parts.{}: a second screen - today's runtime has one", p.id));
                }
            }
            "buzzer" => {
                if let Some(pin) = p.signals.get("signal").filter(|_| !d.contains_key("buzzer")) {
                    d.insert("buzzer".into(), json!({"pin": pin.text(), "pwm": par(&p.params, "pwm") == true}));
                }
            }
            // an ADXL345 on the printer's computer's own SPI (a Raspberry Pi's SPI0, read by Klipper's Linux process): its
            // select is a pin of the computer ("host:gpio8"), whose emulator has it (qemu/hw/arm/host_accel.c.inc)
            "accel" if p.is.ends_with("/adxl345-spi") && p.connector["host_pins"]["cs"].is_string() => {
                let Some(map) = axes_map(par(&p.params, "axes_map").as_str().unwrap_or("")) else {
                    refused.push(format!(
                        "parts.{}.set.axes_map: {} is not three of x, y, z (each once, with - for the other way), such as \"x,-z,y\"",
                        p.id,
                        par(&p.params, "axes_map")
                    ));
                    continue;
                };
                let feels = par(&p.params, "feels").as_str().unwrap_or("xy").to_string();
                let cs = format!("host:{}", p.connector["host_pins"]["cs"].as_str().unwrap_or(""));
                let mut a = json!({"type": "adxl345", "cs": cs, "bus": 0, "map": map, "feels": feels});
                if let Some(hz) = par(&p.params, "resonance_hz").as_array().filter(|hz| hz.len() == 2) {
                    a["hz"] = json!(hz);
                }
                match resonance_of(p) {
                    Ok(Some(r)) => a["resonance"] = r,
                    Ok(None) => {}
                    Err(e) => refused.push(e),
                }
                accels.push(a);
            }
            // an ADXL345 on a hardware SPI bus of a chip (the SV08's tool head: the STM32F103's SPI2, select PB12): the
            // bus's number is the connector's ("bus"), the device the chip's SPI controller reaches there
            // (qemu/hw/arm/printer_boards.c board_spi_bus_byte(); a simulated chip's by its select line)
            "accel" if p.is.ends_with("/adxl345-spi") => {
                let Some(map) = axes_map(par(&p.params, "axes_map").as_str().unwrap_or("")) else {
                    refused.push(format!(
                        "parts.{}.set.axes_map: {} is not three of x, y, z (each once, with - for the other way), such as \"x,-z,y\"",
                        p.id,
                        par(&p.params, "axes_map")
                    ));
                    continue;
                };
                let (Some(cs), Some(bus)) = (p.signals.get("cs"), p.connector["bus"].as_i64()) else {
                    refused.push(format!(
                        "parts.{}: an ADXL345 on a chip's SPI needs its select line and the bus's number (the connector's \"bus\")",
                        p.id
                    ));
                    continue;
                };
                let feels = par(&p.params, "feels").as_str().unwrap_or("xy").to_string();
                let mut a = json!({"type": "adxl345", "cs": cs.text(), "bus": bus, "map": map, "feels": feels});
                if let Some(hz) = par(&p.params, "resonance_hz").as_array().filter(|hz| hz.len() == 2) {
                    a["hz"] = json!(hz);
                }
                match resonance_of(p) {
                    Ok(Some(r)) => a["resonance"] = r,
                    Ok(None) => {}
                    Err(e) => refused.push(e),
                }
                accels.push(a);
            }
            // the SPARKX i8's filament selector: a disc a motor turns, its places told by three light barriers
            "selector" => {
                let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
                let lit = par(&p.params, "lit") == "high";
                // the three lines' levels at a pattern (photo0 its top bit): a barrier the disc lets the light through is at the lit level
                let levels = |code: u64| json!((0..3).map(|i| u64::from(((code >> (2 - i)) & 1 == 1) == lit)).collect::<Vec<_>>());
                let codes: Vec<u64> = par(&p.params, "codes").as_array().into_iter().flatten().filter_map(Value::as_u64).collect();
                let sel = json!({"motor1": pin("motor1"), "motor2": pin("motor2"), "photo0": pin("photo0"), "photo1": pin("photo1"), "photo2": pin("photo2"),
                                 "places": codes.iter().map(|&c| levels(c)).collect::<Vec<_>>(), "dark": levels(0)});
                if d.insert("selector".into(), sel).is_some() {
                    refused.push(format!("parts.{}: a second filament selector - today's runtime has one", p.id));
                }
            }
            "fan" if p.signals.contains_key("tach") => {
                // a fan with a speed signal: the firmware checks that it turns
                match (p.signals.get("gate"), p.signals.get("tach")) {
                    (Some(gate), Some(tach)) => {
                        if par(&p.params, "paired") != "configured" {
                            guesses.push((60, format!("speed signal {} belongs to the fan switched by {}", tach.text(), gate.text())));
                        }
                        let mut fan = json!({"drive0": gate.text(), "drive1": Value::Null, "tach": tach.text(), "drive_low": p.connector["active"] == "low"});
                        if let Some(ppr) = par(&p.params, "ppr").as_f64() {
                            fan["ppr"] = json!(ppr);
                        }
                        fans.push(fan);
                    }
                    // a speed signal the firmware checks, of a fan no pin of a chip switches (fan/tach-signal: the K2's)
                    (None, Some(tach)) => {
                        guesses.push((60, format!("speed signal {} belongs to the fan switched by nothing", tach.text())));
                        fans.push(json!({"drive0": Value::Null, "drive1": Value::Null, "tach": tach.text(), "drive_low": false}));
                    }
                    _ => {}
                }
            }
            "accel" if !p.is.ends_with("/adxl345") => {
                // an LIS2DW12 (or the K3's LSM6DSO) on a software bus of its chip's pins, or on a hardware bus the
                // chip's firmware names by number: what it rides on, and how that rings where the machine says
                let kind = p.is.rsplit('/').next().unwrap_or("").trim_end_matches("-soft");
                let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
                let Some(map) = axes_map(par(&p.params, "axes_map").as_str().unwrap_or("")) else {
                    refused.push(format!(
                        "parts.{}.set.axes_map: {} is not three of x, y, z (each once, with - for the other way), such as \"x,-z,y\"",
                        p.id,
                        par(&p.params, "axes_map")
                    ));
                    continue;
                };
                let feels = par(&p.params, "feels").as_str().unwrap_or("xy");
                if feels != "xy" {
                    guesses.push((
                        70,
                        format!(
                            "accelerometer [{}] rides on the {}: it feels the travel in {} only",
                            p.cfg,
                            if feels == "x" { "tool head" } else { "bed" },
                            feels.to_uppercase()
                        ),
                    ));
                }
                let mut a = match p.signals.get("clk") {
                    Some(_) => {
                        json!({"type": kind, "cs": pin("cs"), "clk": pin("clk"), "mosi": pin("mosi"), "miso": pin("miso"), "map": map, "feels": feels})
                    }
                    None => json!({"type": kind, "cs": pin("cs"), "bus": p.connector["bus"], "map": map, "feels": feels}),
                };
                // in a tool head the carriage takes from its dock: it feels the carriage only while that head is carried
                if docks_back {
                    a["head"] = json!(head_of_body(&p.raw["mount"]["body"]));
                }
                if let Some(hz) = par(&p.params, "resonance_hz").as_array().filter(|hz| hz.len() == 2) {
                    a["hz"] = json!(hz);
                    guesses.push((70, format!("accelerometer [{}]: the carriage it rides on resonates at {} Hz in X and {} Hz in Y (not measured on a real printer)", p.cfg, hz[0], hz[1])));
                }
                match resonance_of(p) {
                    Ok(Some(r)) => a["resonance"] = r,
                    Ok(None) => {}
                    Err(e) => refused.push(e),
                }
                accels.push(a);
            }
            "accel" => {
                let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
                match axes_map(par(&p.params, "axes_map").as_str().unwrap_or("")) {
                    Some(map) if !d.contains_key("accel") => {
                        let mut a = json!({"cs": pin("cs"), "clk": pin("clk"), "mosi": pin("mosi"), "miso": pin("miso"), "map": map});
                        match resonance_of(p) {
                            Ok(Some(r)) => a["resonance"] = r,
                            Ok(None) => {}
                            Err(e) => refused.push(e),
                        }
                        d.insert("accel".into(), a);
                    }
                    Some(_) => refused
                        .push(format!("parts.{}: a second accelerometer on a chip's pins - today's runtime has one of this kind", p.id)),
                    None => refused.push(format!(
                        "parts.{}.set.axes_map: {} is not three of x, y, z (each once, with - for the other way), such as \"x,-z,y\"",
                        p.id,
                        par(&p.params, "axes_map")
                    )),
                }
            }
            // the filament cutter's lever, found by a motor's "stalled" line: where it stands (and, with the lever at
            // the low end, where the same line finds the frame at the other)
            "cutter" => {
                if let Some(pin) = p.signals.get("stalled") {
                    let mut c = Map::new();
                    c.insert("stalled".into(), json!(pin.text()));
                    c.insert("at".into(), json!(f(par(&p.params, "at"))));
                    if !par(&p.params, "below").is_null() {
                        c.insert("below".into(), par(&p.params, "below").clone());
                    }
                    if !par(&p.params, "end").is_null() {
                        c.insert("end".into(), json!(f(par(&p.params, "end"))));
                    }
                    let how = if par(&p.params, "said_by") == "driver" { " (the X driver says \"stalled\" there)" } else { "" };
                    guesses.push((41, format!("where the filament cutter's lever stands: X {} mm{how}", par(&p.params, "at"))));
                    // the lever at the high end of X (the Ender-3 V4): the same line finds the frame at the low end, where the printer purges
                    if par(&p.params, "below") == false && !par(&p.params, "end").is_null() {
                        guesses.push((
                            41,
                            format!(
                                "where X meets the frame at its low end: {} mm (the same line; the printer purges near there)",
                                f(par(&p.params, "end"))
                            ),
                        ));
                    }
                    if d.insert("cutter".into(), Value::Object(c)).is_some() {
                        refused.push(format!("parts.{}: a second cutter lever - today's runtime has one", p.id));
                    }
                }
            }
            // a light barrier at the far end of Z, one for each Z motor ([z_align]): the first two
            "z-limit" => {
                if let Some(pin) = p.signals.get("signal") {
                    let n = z_limits.iter().filter(|(k, _)| k.len() == 1).count();
                    if n == 0 {
                        z_limits.insert("0".into(), json!(pin.text()));
                        z_limits.insert("at".into(), json!(f(&p.raw["at"]["pos"])));
                        z_limits.insert("high".into(), json!(par(&p.params, "blocked") == "high"));
                        guesses.push((42, format!("where the Z limit switches trip: {} mm", p.raw["at"]["pos"])));
                    } else if n == 1 {
                        z_limits.insert("1".into(), json!(pin.text()));
                    } else {
                        refused.push(format!("parts.{}: a third Z limit switch - today's runtime has two", p.id));
                    }
                }
            }
            // a fan the firmware runs by the chamber's temperature ([temperature_fan NAME], mounted in the chamber): with
            // a chamber heater it moves the chamber's air out ("chamber_fans"); without one it is a fan like any other
            "fan" if p.cfg.starts_with("temperature_fan ") && p.raw["mount"]["body"] == "chamber" && p.signals.contains_key("gate") => {
                chamber_fans.push((json!({"name": p.cfg.split_whitespace().nth(1).unwrap_or(&p.cfg), "pin": p.signals["gate"].text(), "low": p.connector["active"] == "low"}),
                                   (p.id.clone(), fan_left_out(p))));
            }
            "fan" => {
                out.report.push(fan_left_out(p));
                out.left_out.push((p.id.clone(), NO_TACH));
            }
            // the K1 CFS kit's lever, the regions of the frame, the USB cable and the boxes on it: lowered after the rest
            // (`super::kit`), as the kit was before it was parts
            r if super::kit::KIT_RULES.contains(&r) => {}
            // a network device: no part of the simulated machine; the printer's network is the runner's (`super::net`)
            "net" => {}
            // a camera on USB: no part of the simulated machine; the run plugs it in (`crate::webcam::fitted`)
            "camera" => {}
            // OpenAMS's Cortex Bridge, its buffer, splitter and AMS units: the run plugs the bridge in (`crate::openams`)
            r if crate::openams::RULES.contains(&r) => {}
            // an eddy probe that is a Klipper chip of its own on the USB socket (the BTT Eddy): the record `scribbler
            // attach` keeps for one, which a start fits exactly as it fits an attached one (`probes::fit`) - its chip
            // one more of "mcus", its coil a probe of kind "eddy" over the simulated bed
            "eddy-probe" => {
                let ty = defs.get("devices", &p.is).cloned().unwrap_or_default();
                let kind = match p.raw["run"].as_str() {
                    Some("emulated") => Some("firmware"),
                    Some("simulated") => Some(crate::simchips::SIMULATED),
                    _ => None,
                };
                let record = crate::probes::from_part(
                    &p.id,
                    ty["params"]["attachment"].as_str().unwrap_or("btt-eddy"),
                    par(&p.params, "chip").as_str().unwrap_or("eddy"),
                    kind,
                    [f(par(&p.params, "x_offset")), f(par(&p.params, "y_offset")), f(par(&p.params, "z"))],
                    par(&p.params, "seed").as_u64().unwrap_or(1),
                );
                match d.get_mut(crate::probes::FITTED).and_then(Value::as_array_mut) {
                    Some(l) if l.iter().any(|q| q["type"] == record["type"]) => {
                        refused.push(format!("parts.{}: the machine has an eddy probe of its own chip already: one at a time", p.id))
                    }
                    Some(l) => l.push(record),
                    None => {
                        d.insert(crate::probes::FITTED.into(), json!([record]));
                    }
                }
            }
            // a part the runtime has no model of where it is (an LDC1612 on a chip's I2C): kept in the file, not built
            "attachment" => {
                out.report.push(format!(
                    "{} ({}): the simulated machine has no such part on a chip's own bus - it is kept in the file and not built (a BTT Eddy on USB is the part type probe/btt-eddy)",
                    p.id, p.is
                ));
                out.left_out.push((p.id.clone(), ATTACHED_ONLY));
            }
            other => refused.push(format!("parts.{}: this version's bridge has no rule for a {} (\"{other}\")", p.id, p.is)),
        }
    }
    match cs1237 {
        Some(_) if gauges.len() == 1 => {
            guesses.push((40, format!("how stiff the nozzle's pressure sensor is: {} per mm", d["gauge_per_mm"])))
        }
        Some(real) if gauges.len() == 4 => guesses.push((
            40,
            format!(
                "four pressure sensors ({}) under the bed, at its corners in the order given; how stiff the bed is: {} per mm",
                if real { "CS1237" } else { "HX711, as the firmware reads them" },
                d["gauge_per_mm"]
            ),
        )),
        _ if gauges.len() > 1 => {
            guesses.push((40, format!("{} gauges under the bed, at its corners in the order given; how stiff the bed is", gauges.len())))
        }
        _ => {}
    }
    guesses.extend(analogue_guess.map(|g| (40, g)));
    if !hotends.is_empty() {
        d.insert("hotends".into(), Value::Array(hotends));
    }
    // ---- the Creator 5's board fan and odd inputs ("c5_sense"; cfg.rs's order of its keys)
    let c5 = m.chips.iter().any(|c| c.wiring.as_deref() == Some("creator5"));
    let mut sense = Map::new();
    if let Some(gate) =
        m.parts.iter().find(|p| c5 && p.rule == "fan" && p.raw["mount"]["body"] == "mainboard").and_then(|p| p.signals.get("gate"))
    {
        sense.insert("board_fan".into(), json!(gate.text()));
    }
    for key in ["lock_position", "lock_current", "heater_current"] {
        if let Some(input) = monitors.get(key) {
            sense.insert(key.into(), input.clone());
        }
    }
    let lock_motor = named("motor").and_then(|id| m.part(&id).cloned());
    let lock_stop = named("stop").and_then(|id| m.part(&id).cloned());
    if let (true, Some(lm)) = (sense.contains_key("lock_current"), &lock_motor) {
        // the lock motor's sense voltage follows its enable line and the PWM that sets its current
        if let Some(en) = lm.signals.get("en") {
            sense.insert("lock_enable".into(), json!(en.text()));
            sense.insert("lock_enable_low".into(), json!(lm.driver.as_ref().is_none_or(|dr| par(&dr.params, "enable") != "high")));
        }
        if let Some(vref) = lm.signals.get("vref") {
            sense.insert("lock_vref".into(), json!(vref.text()));
        }
    }
    if !sense.is_empty() {
        guesses.push((21, "the chips' own temperatures: the mainboard's the room + 18 C, + 4.5 C an ampere in its motors' coils, the rise up to \
                           half less with its fan (2 min); an N32G455 the air around it + 12 C (90 s); motor_value the tool lock motor's sense \
                           voltage (its VREF / 8 while enabled), extruder_servo_value the lock's position (0.3 V open to 3.0 V closed), \
                           adc_current_value the heaterBoard's heaters' current (0.1 V an ampere over 0.02 V) - not measured".to_string()));
        d.insert("c5_sense".into(), Value::Object(sense));
    }
    if !heaters.is_empty() {
        let chamber_heater = heaters.iter().any(|h| h["role"] == "chamber");
        d.insert("heaters".into(), Value::Array(heaters));
        guesses.push((22, "further heaters ([heater_generic], [heater_chamber]): a chamber heater 200 W (a PTC element with its fan, \
                           100 J/K, 100 C above the air at full power), a heater of anything else 40 W on a lump of 150 J/K (80 C above the room)".to_string()));
        if chamber_heater {
            if !chamber_fans.is_empty() {
                d.insert("chamber_fans".into(), Value::Array(chamber_fans.drain(..).map(|(fan, _)| fan).collect()));
            }
            guesses.push((
                22,
                "the chamber: its air and what warms with it 4000 J/K, 4 W/K through the walls to the room, 0.7 W/K from the bed, \
                               0.05 W/K from each hot end, 12 W/K more with all its fans running (moving air out)"
                    .to_string(),
            ));
        }
    }
    for (_, (id, said)) in chamber_fans {
        out.report.push(said);
        out.left_out.push((id, NO_TACH));
    }
    // ---- the silicone strip the nozzle is wiped on (mechanics.wiper: {"x": [left, right], "y": its middle line,
    // "reach": how far about it the strip is felt, "counts": how hard it pushes, in the nozzle sensor's counts)
    let wiper = &mech["wiper"];
    if wiper.is_object() {
        let reach = f(&wiper["reach"]);
        d.insert("wiper".into(), json!({"x0": f(&wiper["x"][0]) - reach, "x1": f(&wiper["x"][1]) + reach, "y": f(&wiper["y"]), "reach": reach, "counts": f(&wiper["counts"])}));
        guesses.push((41, format!("how hard the nozzle wiper pushes: {} counts of the nozzle sensor", f(&wiper["counts"]))));
    }
    // ---- the tool changer: holders the carriage comes into, a lock on the carriage that a motor turns
    if docks_back {
        // heads in docks along the back (the Snapmaker U1's): the carriage takes a head by its sideways travel in the
        // dock ("latch", signed: which way) and lets it go by the travel back; each head's own extruder motor and driver
        let mut heads = Vec::new();
        let mut offsets: Vec<[f64; 3]> = Vec::new();
        for (n, k) in changer["docks"].as_array().into_iter().flatten().enumerate() {
            let tool = mech["tools"].as_array().into_iter().flatten().find(|t| t["id"] == k["tool"]);
            let off = tool.map(|t| [f(&t["nozzle"][0]), f(&t["nozzle"][1]), f(&t["nozzle"][2])]).unwrap_or_default();
            let Some(motor) = tool.and_then(|t| t["motor"].as_str()).and_then(|id| m.part(id)) else {
                refused.push(format!("mechanics.changer.docks[{n}]: its tool has no \"motor\" (its extruder's motor part)"));
                continue;
            };
            let pin = |s: &str| motor.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
            let driver = driver_of(motor, d.get("drivers"));
            heads.push(json!({"x": f(&k["at"][0]), "y": f(&k["at"][1]), "latch": f(&k["latch"]), "retract": f(&k["retract"]), "offset": off,
                              "step": pin("step"), "dir": pin("dir"), "dir_low_is_up": f(par(&motor.params, "sense")) < 0.0, "driver": driver}));
            offsets.push(off);
        }
        // the coils' answer to the nozzle touching: the first head's coil shifts by trigger_hz with the nozzle trigger_mm in
        let first = changer["docks"][0]["tool"].clone();
        let coil = m.parts.iter().find(|p| p.rule == "coil" && head_of_body(&p.raw["mount"]["body"]) == head_of_tool(&first));
        let (trig, mm) = coil.map(|c| (f(par(&c.params, "trigger_hz")), f(par(&c.params, "trigger_mm")))).unwrap_or((300.0, 0.05));
        let hz_per_mm = if mm > 0.001 { (trig / mm).round() } else { 6000.0 };
        let hole = &changer["hole"];
        let (hx, hy, radius, depth) = (f(&hole["at"][0]), f(&hole["at"][1]), f(&hole["radius"]), f(&hole["depth"]));
        let plate = mech["bodies"]["bed"]["plate"].as_f64().unwrap_or(0.6);
        let n = heads.len();
        if n > 4 {
            refused.push(format!(
                "this machine has {n} tool docks; today's runtime carries 4 (it needs the sized runtime, hw-netlist-design.md section 8)"
            ));
        }
        d.insert(
            "docks".into(),
            json!({"heads": heads, "hz_per_mm": hz_per_mm, "plate": plate, "hole": {"x": hx, "y": hy, "radius": radius, "depth": depth}}),
        );
        guesses.push((30, format!("{n} tool heads in docks along the back: a head is latched onto the carriage by the configuration's sideways travel \
                                   in its dock and let go by the travel back; the tolerances (in the dock within 0.5 mm of its depth, aligned \
                                   within 1 mm) and the sensors' levels are guesses")));
        guesses.push((
            30,
            format!(
                "the nozzles' coils sense the nozzle touching: {hz_per_mm} Hz for a millimetre pressed in (the configuration's {trig} Hz \
                                   at {mm} mm), the same sideways; not measured on a printer"
            ),
        ));
        guesses.push((30, format!("the bed's calibration hole at X {hx} Y {hy} (the firmware's own figures): radius {radius} mm for the nozzle's middle, {depth} mm \
                                   deep, the build plate {plate} mm thick - guesses; the nozzles of heads 1 to 3 sit {:?} mm off the first's", offsets.get(1..).unwrap_or(&[]))));
    } else if changer["model"] == "nozzle-rack" {
        // hot ends in a rack along the back, one tool head that takes one out and puts it back (the K3's): each place's
        // switch, the head's, its clamp's (worked by the extruder's motor), the calibration buttons; "on": the level of a
        // switch's line while what it says is so
        let sw = |id: &Value| id.as_str().and_then(|id| m.part(id));
        let line = |p: Option<&Part>, s: &str| p.and_then(|p| p.signals.get(s)).map(|x| json!(x.text())).unwrap_or(Value::Null);
        let on = |p: Option<&Part>| p.is_some_and(|p| par(&p.params, "closed") == "high");
        let docks = changer["docks"].as_array().cloned().unwrap_or_default();
        let places: Vec<Value> = docks.iter().map(|k| json!({"pin": line(sw(&k["docked"]), "signal"), "x": f(&k["at"][0])})).collect();
        let (head, clamp) = (sw(&changer["head"]), sw(&changer["clamp"]["stop"]));
        let motor = sw(&changer["clamp"]["motor"]);
        let travel = f(&changer["clamp"]["travel"]);
        let mut c = json!({"places": places, "place_y": f(&docks.first().unwrap_or(&Value::Null)["at"][1]), "place_on": on(docks.first().and_then(|k| sw(&k["docked"]))),
                           "head": line(head, "signal"), "head_on": on(head), "clamp": line(clamp, "signal"), "clamp_on": on(clamp),
                           "clamp_motor": line(motor, "en"), "clamp_motor_on": motor.and_then(|p| p.driver.as_ref()).is_some_and(|dr| par(&dr.params, "enable") == "high"),
                           "clamp_travel": travel, "in_head": -1, "front": f(&changer["front"]), "slot": [f(&changer["slot"][0]), f(&changer["slot"][1])]});
        let buttons: Vec<Value> = changer["buttons"].as_array().into_iter().flatten().map(|b| {
            let p = sw(&b["part"]);
            json!({"pin": line(p, "signal"), "on": on(p), "x": f(&b["at"][0]), "y": f(&b["at"][1]), "axis": b["axis"], "toward": b["toward"]})
        }).collect();
        if !buttons.is_empty() {
            c["buttons"] = Value::Array(buttons);
        }
        let x0 = f(&docks.first().unwrap_or(&Value::Null)["at"][0]);
        let every = docks.get(1).map_or(58.0, |k| f(&k["at"][0]) - x0);
        guesses.push((72, format!("the nozzle changer: places at X {x0} mm and every {every} mm, Y {}; the clamp opens after {travel} mm of the extruder running back; \
                                   all hot ends in the rack at power-on", c["place_y"].as_f64().unwrap_or(0.0))));
        d.insert("changer".into(), c);
    } else if changer.is_object() {
        if changer["model"] != "carriage-lock" {
            refused.push(format!("mechanics.changer.model: {} - this version's bridge knows \"carriage-lock\" (holders at the side, a lock on the carriage that a motor turns: the Creator 5's) \"docks-back\" (docks along the back the carriage takes a head from by its sideways travel: the Snapmaker U1's) and \"nozzle-rack\" (hot ends in a rack, one head that takes one: the K3's)", changer["model"]));
        }
        let mut heads = Vec::new();
        for k in changer["docks"].as_array().into_iter().flatten() {
            let tool = mech["tools"].as_array().into_iter().flatten().find(|t| t["id"] == k["tool"]);
            let offset = tool.map(|t| &t["nozzle"]).unwrap_or(&Value::Null);
            let switch = |key: &str| k[key].as_str().and_then(|id| m.part(id));
            let pin = |s: Option<&Part>| s.and_then(|s| s.signals.get("signal")).map(|x| json!(x.text())).unwrap_or(Value::Null);
            let low = |s: Option<&Part>| s.is_some_and(|s| par(&s.params, "closed") != "high");
            heads.push(
                json!({"x": f(&k["at"][0]), "y": f(&k["at"][1]), "latch": 0, "offset": [f(&offset[0]), f(&offset[1]), f(&offset[2])],
                              "dock_pin": pin(switch("docked")), "dock_low": low(switch("docked")),
                              "grab_pin": pin(switch("grabbed")), "grab_low": low(switch("grabbed"))}),
            );
        }
        if heads.len() > 4 {
            refused.push(format!(
                "this machine has {} tool holders; today's runtime carries 4 (it needs the sized runtime, hw-netlist-design.md section 8)",
                heads.len()
            ));
        }
        let n = heads.len();
        let mut docks = json!({"heads": heads, "plate": mech["bodies"]["bed"]["plate"].as_f64().unwrap_or(1.0)});
        if let Some(lm) = &lock_motor {
            let pin = |s: &str| lm.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
            let microsteps = lm.driver.as_ref().map(|dr| f(par(&dr.params, "microsteps"))).unwrap_or(16.0);
            let steps = f(par(&lm.params, "steps_per_rev")) * microsteps
                / f(&mech["joints"][lm.raw["drives"].as_str().unwrap_or("")]["mm_per_rev"]);
            docks["lock"] = json!({"step": pin("step"), "dir": pin("dir"), "dir_low_is_up": f(par(&lm.params, "sense")) < 0.0,
                                   "stop": lock_stop.as_ref().and_then(|s| s.signals.get("signal")).map(|x| json!(x.text())).unwrap_or(Value::Null),
                                   "stop_low": lock_stop.as_ref().is_some_and(|s| par(&s.params, "pressed") != "high"), "steps_per_mm": steps,
                                   "holds": f(&changer["lock"]["holds"]), "stroke": f(&changer["lock"]["stroke"])});
            guesses.push((
                30,
                format!(
                    "the tool lock on the carriage holds a head once turned {} from its open end (half the firmware's first turn), \
                                       {} at most",
                    docks["lock"]["holds"], docks["lock"]["stroke"]
                ),
            ));
        }
        guesses.push((
            30,
            format!(
                "{n} tool heads in holders at the right: the carriage is at a holder within 2 mm of its Y and 1 mm of its X; \
                                   the build plate 1 mm thick - guesses"
            ),
        ));
        d.insert("docks".into(), docks);
    }
    if !doors.is_empty() {
        d.insert("doors".into(), Value::Object(doors));
    }
    if !coils.is_empty() {
        d.insert("coils".into(), Value::Array(coils));
    }
    // ---- where the filament cutter stops the head going right (mechanics.cutter_stop: the K3's), between two Ys
    let stop = &mech["cutter_stop"];
    if stop.is_object() {
        let (x, y0, y1) = (f(&stop["x"]), f(&stop["y"][0]), f(&stop["y"][1]));
        d.insert("x_stop".into(), json!({"x": x, "y0": y0, "y1": y1}));
        guesses.push((73, format!("where the filament cutter stops the head: X {x} mm at Y {} mm", (y0 + y1) / 2.0)));
    }
    match mains {
        Some(pin) => {
            d.insert("mains".into(), json!({"pin": pin, "hz": 100, "high": 0.7, "lost": lost}));
            guesses.push((
                31,
                "the mains signal the firmware's power-loss watch looks at: 100 pulses a second (50 Hz mains, both half-waves), high for \
                               0.7 of the time (read as 230 V); the tool heads' lines low while there is power - not measured on a printer"
                    .to_string(),
            ));
        }
        None if !lost.is_empty() => {
            refused.push("a power-loss line without the mains watch it belongs to (power/u1-mains-watch)".to_string())
        }
        None => {}
    }
    if !feeders.is_empty() {
        guesses.push((
            32,
            format!(
                "{} filament feeder channels: their wheels turn as the tool head's extruder moves the filament (it is always in \
                                   the head); the feeders' motors, their speed signals and the ports' sensors are not simulated",
                feeders.len()
            ),
        ));
        d.insert("feeders".into(), Value::Array(feeders));
    }
    // ---- Hall filament width sensors: each output an analogue input held at one level with filament in the sensor
    // and at another without. Whether filament is there is the world's bit for it, as for a filament switch
    // (`control filamentN=out`): the sensors count on after the switches.
    for (k, p) in widths.iter().enumerate() {
        let n = low_parts.max(low.len()).max(high.len()) + k;
        if n >= 4 {
            refused.push(format!("parts.{}: today's runtime carries 4 filament switches and width sensors together", p.id));
            continue;
        }
        let pins: Vec<(usize, Option<i64>)> = ["adc1", "adc2"]
            .iter()
            .filter_map(|s| p.signals.get(*s))
            .map(|pin| (pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)))
            .collect();
        let (dia1, raw1, dia2, raw2) =
            (f(par(&p.params, "cal_dia1")), f(par(&p.params, "raw_dia1")), f(par(&p.params, "cal_dia2")), f(par(&p.params, "raw_dia2")));
        if pins.len() != 2 || pins.iter().any(|(_, channel)| channel.is_none()) {
            refused.push(format!("parts.{}: its two outputs need a pin with an analogue input each", p.id));
            continue;
        }
        if dia1 == dia2 || raw1 == raw2 {
            refused.push(format!("parts.{}.set: the two calibration points are the same, so no diameter can be told from them", p.id));
            continue;
        }
        // the two outputs for a diameter, of 4095 each: their sum as the calibration's line gives it, split evenly
        let levels = |mm: f64| -> (i64, i64) {
            let raw = raw1 + (mm - dia1) * (raw2 - raw1) / (dia2 - dia1);
            let sum = (raw * 4095.0 / 10000.0).round().clamp(0.0, 8190.0) as i64;
            (sum / 2, sum - sum / 2)
        };
        let (with, without) = (levels(f(par(&p.params, "diameter"))), levels(f(par(&p.params, "empty"))));
        let name = p.cfg.split_whitespace().next().unwrap_or(&p.cfg).to_string();
        for (i, (chip, channel)) in pins.iter().enumerate() {
            let (value, carried) = if i == 0 { (with.0, without.0) } else { (with.1, without.1) };
            analog.push(json!({"mcu": chip, "channel": channel, "value": value, "head": n, "carried": carried, "sense": 4,
                               "name": format!("{name} adc{}", i + 1)}));
        }
        guesses.push((
            41,
            format!(
                "the filament width sensor ({}): its two outputs read {} and {} of 4095 with {} mm filament in it, {} and {} with none \
                 (control filament{n}=out); how the sum divides between them and what an empty sensor reads are assumed",
                p.id,
                with.0,
                with.1,
                par(&p.params, "diameter"),
                without.0,
                without.1
            ),
        ));
    }
    if !analog.is_empty() {
        d.insert("analog".into(), Value::Array(analog));
    }
    if !accels.is_empty() {
        d.insert("accels".into(), Value::Array(accels));
    }
    // a line between two chips: the trace Creality's prtouch tests and times its probing by
    let wires: Vec<&super::Wire> = m
        .wires
        .iter()
        .filter(|w| {
            let simulated = !on_core(&w.a) && !on_core(&w.b);
            if !simulated {
                out.report.push(format!(
                    "the line {} - {}: one end is a pin of the SoC's own core, which today's runtime does not simulate yet - left out",
                    w.ends[0], w.ends[1]
                ));
                out.left_out.push((format!("the line {} - {}", w.ends[0], w.ends[1]), ON_CORE));
            }
            simulated
        })
        .collect();
    match &wires[..] {
        [] => {}
        [w] => {
            d.insert("wire".into(), json!({"0": w.a.text(), "1": w.b.text()}));
        }
        more => refused.push(format!("nets: {} lines between chips - today's runtime has one (the probe's)", more.len())),
    }
    if !z_limits.is_empty() {
        d.insert("z_limits".into(), Value::Object(z_limits));
    }
    d.insert("thermistors".into(), Value::Array(thermistors));
    d.insert("gauges".into(), Value::Array(gauges));
    d.insert("leds".into(), Value::Array(leds));
    if !tables.is_empty() {
        d.insert("thermistor_tables".into(), Value::Object(tables));
    }
    // ---- four Z motors, each lifting a corner of the gantry (the SV08: mechanics.kinematics.z_motors, the first the axes' Z),
    // or two, one at each side of a bed (the QIDI Plus 4, [z_tilt])
    let zs = mech["kinematics"]["z_motors"].as_array().cloned().unwrap_or_default();
    if !zs.is_empty() {
        let mut motors = Vec::new();
        for (i, z) in zs.iter().enumerate() {
            let Some(p) = z["motor"].as_str().and_then(|id| m.part(id)) else {
                refused.push(format!("mechanics.kinematics.z_motors[{i}].motor: {} is not a motor part of the machine", z["motor"]));
                continue;
            };
            let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
            let mut microsteps = p.driver.as_ref().map(|dr| f(par(&dr.params, "microsteps"))).unwrap_or(16.0);
            // (the microsteps the configuration sets in the driver, as for the axes' motors - the first is the Z axis's
            // own and said there already)
            for (name, key, own) in p.driver.iter().flat_map(|dr| &dr.by_firmware).filter(|(name, _, _)| name == "microsteps") {
                let (v, said) = imposed(p, name, key, *own, cfg);
                microsteps = v;
                if i > 0 {
                    out.from_firmware.push(said);
                }
            }
            let steps = f(par(&p.params, "steps_per_rev")) * microsteps * 1.0 / f(&mech["joints"]["z"]["mm_per_rev"]);
            let driver = driver_of(p, d.get("drivers"));
            motors.push(
                json!({"step": pin("step"), "dir": pin("dir"), "dir_low_is_up": f(par(&p.params, "sense")) < 0.0, "steps_per_mm": steps,
                               "driver": driver, "x": f(&z["at"][0]), "y": f(&z["at"][1])}),
            );
        }
        if ![2, 4].contains(&motors.len()) || zs[0]["motor"] != mech["kinematics"]["motors"]["z"] {
            refused.push(
                "mechanics.kinematics.z_motors: today's runtime has four Z motors at a gantry's corners or two, one at each side, the first of them the Z axis's motor"
                    .to_string(),
            );
        }
        let motors_n = motors.len();
        d.insert("z_motors".into(), Value::Array(motors));
        let points: Vec<Value> =
            mech["kinematics"]["gantry_points"].as_array().into_iter().flatten().map(|pt| json!([f(&pt[0]), f(&pt[1])])).collect();
        d.insert("gantry_points".into(), Value::Array(points));
        // (in cfg.rs's order: four before the SV08's pressure switch, two last - after what [z_tilt] machines have)
        guesses.push(if motors_n == 2 {
            (75, "two Z motors, one at each side; they start level with each other".to_string())
        } else {
            (52, "four Z motors lift the gantry's corners; how far apart they start is the simulator's to say".to_string())
        });
    }
    d.insert("held_low".into(), Value::Object(low));
    d.insert("fans".into(), Value::Array(fans));
    if !high.is_empty() {
        d.insert("held_high".into(), Value::Object(high));
    }

    // ---- the runtime's fixed tables
    for (key, most, what) in LIMITS {
        let n = match d.get(*key).unwrap_or(&Value::Null) {
            Value::Array(a) => a.len(),
            Value::Object(o) => o.len().max(if *key == "held_low" { low_parts } else { 0 }),
            _ => 0,
        };
        if n > *most {
            refused.push(format!(
                "this machine has {n} {what}; today's runtime carries {most} (it needs the sized runtime, hw-netlist-design.md section 8)"
            ));
        }
    }
    refused.extend(crate::openams::chain_issues(m));
    if !refused.is_empty() {
        return Err(refused);
    }
    let after: &[(&str, &str)] = if m.chips.iter().any(|c| c.wiring.as_deref() == Some("creator5")) {
        &[("c5_sense", "hotends"), ("doors", "docks"), ("probe_offset", "probe"), ("fixture", "probe")]
    } else {
        &[]
    };
    // the thermistors the firmware reads through a table of its configuration's own (`cfg::thermistor_tables`):
    // the firmware's, read at each start as cfg.rs reads them
    if let Some(tables) = cfg.map(crate::cfg::thermistor_tables).filter(|t| !t.is_empty()) {
        d.insert("thermistor_tables".into(), Value::Object(tables));
    }
    out.description = ordered(d, after);
    // cfg.rs's order of saying them: the frame and the motors, the machine's notes, the further heaters, the tool
    // changer, the gauges, the probe, the fans' speed signals, the accelerometers
    guesses.extend(m.notes.iter().cloned().map(|n| (20, n)));
    guesses.sort_by_key(|(place, _)| *place);
    out.guesses = guesses.into_iter().map(|(_, g)| g).collect();
    Ok(out)
}
