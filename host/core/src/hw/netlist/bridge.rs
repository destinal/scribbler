//! The bridge: a format 3 machine -> the description cfg.rs makes of a printer.cfg today (the
//! "config" stage of printer.json; `prepare` adds the kit, "box", "guesses" and "heat" after it
//! as before, the run the attached probes). One lowering rule per kind of part.
//!
//! The simulator's tables are positional and its JSON is compared byte for byte, so three
//! things of cfg.rs are reproduced here and nowhere else:
//! - **the order of the keys**: `super::super::ORDER` (the table the format 1 compiler keeps
//!   already) - the rules below insert in any order and `ordered` sorts by it;
//! - **the order inside the arrays**: axes X, Y, Z, E by the kinematics' motors; drivers in the
//!   axes' order; everything else in the file's order of parts; chips in the file's order of
//!   boards; the "guesses" in the order cfg.rs says them (where the frame stops X and Y, the
//!   machine's notes, the gauges under the bed, a gauge on an analogue input, each fan's speed signal);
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
];

/// What the bridge made of a machine.
#[derive(Debug, Clone, Default)]
pub struct Output {
    /// the description, as cfg.rs would have made it
    pub description: Value,
    /// what `prepare` writes as "guesses" (the machine's notes)
    pub guesses: Vec<String>,
    /// parts that are in the machine and not in the description: today's runtime does not carry them
    pub report: Vec<String>,
    /// values taken from the firmware's configuration, because the firmware writes them into hardware at run time
    pub from_firmware: Vec<String>,
}

fn f(v: &Value) -> f64 {
    v.as_f64().unwrap_or(0.0)
}

/// A parameter of a part or driver (Null where its type has none of that name).
fn par<'a>(params: &'a Map<String, Value>, name: &str) -> &'a Value {
    static NONE: Value = Value::Null;
    params.get(name).unwrap_or(&NONE)
}

/// The description's keys in cfg.rs's order (a key the table does not know goes to the end).
fn ordered(d: Map<String, Value>) -> Value {
    let place = |k: &str| super::super::ORDER.iter().position(|(key, _)| *key == k).unwrap_or(usize::MAX);
    let mut items: Vec<(String, Value)> = d.into_iter().collect();
    items.sort_by_key(|(k, _)| place(k));
    Value::Object(items.into_iter().collect())
}

/// A value the firmware imposes on a driver (its microsteps): from the configuration's section
/// of the motor where there is one, else the type's default. (value, where it came from)
fn imposed(part: &Part, name: &str, key: &str, cfg: Option<&Config>) -> (f64, String) {
    let default = part.driver.as_ref().map(|d| f(par(&d.params, name))).unwrap_or(0.0);
    match cfg.and_then(|c| c.get(&part.cfg)).and_then(|s| s.get(key)).and_then(|v| v.trim().parse::<f64>().ok()) {
        Some(v) => (v, format!("{}: {name} {v}, from printer.cfg's [{}] {key} (the driver is told at run time)", part.id, part.cfg)),
        None if cfg.is_some() => (default, format!("{}: {name} {default}, the driver's default: printer.cfg's [{}] has no {key}", part.id, part.cfg)),
        None => (default, format!("{}: {name} {default}, the driver's default: there is no printer.cfg to take it from", part.id)),
    }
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

/// The power today's runtime gives a heater whose description names none (qemu/hw/arm/printer_boards.c:
/// hotend_default, bed_default).
fn heater_default_watts(rule: &str) -> f64 {
    if rule == "bed" { 300.0 } else { 60.0 }
}

/// The parameters each rule below reads (a part's own, or its driver's).
const READ: &[(&str, &[&str])] = &[("motor", &["steps_per_rev", "sense"]), ("driver", &["microsteps"]), ("endstop", &["pressed"]),
                                   ("filament-switch", &["present"]), ("hotend", &["watts"]), ("bed", &["watts"]),
                                   ("gauge", &["counts_per_mm"]), ("accel", &["axes_map"])];

/// The parameters of a part that today's simulated machine does not use, each with why: (name, why). A value can
/// be written for them and is kept; nothing of the machine changes with it.
pub fn not_used(m: &Machine, p: &Part) -> Vec<(String, String)> {
    let mut out = Vec::new();
    let read = READ.iter().find(|(rule, _)| *rule == p.rule).map(|(_, names)| *names).unwrap_or(&[]);
    for name in p.params.keys() {
        if !read.contains(&name.as_str()) {
            out.push((name.clone(), "this version's bridge has no use for it".to_string()));
        } else if p.rule == "gauge" && name == "counts_per_mm" && m.parts.iter().find(|g| g.rule == "gauge").is_some_and(|first| first.id != p.id) {
            out.push((name.clone(), format!("today's runtime has one figure for all the gauges, the first one's ({})", m.parts.iter().find(|g| g.rule == "gauge").map(|g| g.id.as_str()).unwrap_or("?"))));
        }
    }
    out
}

/// Lowers a machine. `fw`: the folder with the chips' firmware files (None: no "firmware" in
/// the chips' entries, as cfg.rs without one). `cfg`: the firmware's configuration as it is now,
/// read ONLY for the values the firmware imposes on hardware (hw-netlist-design.md 5.5).
/// Err: why today's runtime cannot run this machine, one line each.
pub fn lower(m: &Machine, _defs: &Defs, fw: Option<&Path>, cfg: Option<&Config>) -> Result<Output, Vec<String>> {
    let mut refused: Vec<String> = Vec::new();
    let mut out = Output::default();
    let mut d = Map::new();
    let mech = &m.mechanics;

    let kin = mech["kinematics"]["type"].as_str().unwrap_or("cartesian");
    if kin != "cartesian" && kin != "corexy" {
        refused.push(format!("mechanics.kinematics.type: \"{kin}\" - today's runtime moves cartesian and corexy machines only (it needs the kinematics module)"));
    }
    d.insert("name".into(), json!(m.title));
    d.insert("kinematics".into(), json!(kin));
    d.insert("corexy".into(), json!(kin == "corexy"));

    // ---- the chips
    let mut chips = Vec::new();
    for c in &m.chips {
        let mut e = Map::new();
        e.insert("name".into(), json!(c.id));
        e.insert("family".into(), json!(c.family));
        e.insert("serial".into(), json!(c.serial));
        if let Some(fw) = fw {
            let found = c.firmware.as_deref().and_then(|prefix| crate::cfg::newest_firmware(fw, prefix));
            match found {
                Some(file) => {
                    e.insert("firmware".into(), json!(file.file_name().unwrap_or_default().to_string_lossy()));
                }
                None => refused.push(format!("boards.{}: chip {} has no firmware ({}*.bin) in {}", c.board, c.id, c.firmware.as_deref().unwrap_or("?"), fw.display())),
            }
        }
        chips.push(Value::Object(e));
    }
    d.insert("mcus".into(), Value::Array(chips));
    d.insert("absent".into(), json!([]));

    // ---- the axes X, Y, Z, E and their drivers
    let mut axes = Vec::new();
    let mut drivers: Vec<Value> = Vec::new();
    // where the frame stops X and Y: for a joint that says "hard_stops" and has no end switch (its axis homes by
    // running against the frame: "sensorless") - cfg.rs's "travel", and its guess
    let mut travel = vec![json!([0, 0]), json!([0, 0])];
    let mut sensorless = false;
    let mut frame_guesses = Vec::new();
    for (i, axis) in ["x", "y", "z", "e"].iter().enumerate() {
        let motor = mech["kinematics"]["motors"][*axis].as_str().and_then(|id| m.part(id));
        let joint = &mech["joints"][*axis];
        let Some(p) = motor else {
            axes.push(json!({"step": null, "dir": null, "stop": null, "dir_low_is_up": false, "steps_per_mm": 200.0 * 16.0 / 40.0, "driver": -1, "stop_at": 0, "stop_high": false}));
            continue;
        };
        let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
        // steps per mm: cfg.rs's full_steps_per_rotation * microsteps * gear / rotation_distance
        let mut microsteps = p.driver.as_ref().map(|dr| f(par(&dr.params, "microsteps"))).unwrap_or(16.0);
        if let Some(dr) = &p.driver {
            for (name, key) in &dr.by_firmware {
                let (v, said) = imposed(p, name, key, cfg);
                out.from_firmware.push(said);
                if name == "microsteps" {
                    microsteps = v;
                }
            }
        }
        let steps = f(par(&p.params, "steps_per_rev")) * microsteps * 1.0 / f(&joint["mm_per_rev"]);
        // the joint's end switch (X, Y, Z; not the filament's)
        let switch = m.parts.iter().find(|s| s.rule == "endstop" && s.raw["at"]["joint"] == *axis).filter(|_| i < 3);
        let (stop, stop_at, stop_high) = match switch.and_then(|s| Some((s, s.signals.get("signal")?))) {
            Some((s, pin)) => (json!(pin.text()), json!(f(&s.raw["at"]["pos"])), par(&s.params, "pressed") == "high"),
            None => (Value::Null, json!(0), false),
        };
        if let (true, None, true, Some(lo), Some(hi)) = (i < 2, switch, joint["hard_stops"] == true, joint["range"][0].as_f64(), joint["range"][1].as_f64()) {
            sensorless = true;
            travel[i] = json!([lo, hi]);
            frame_guesses.push(format!("where the frame stops {}: [{lo}, {hi}]", p.cfg));
        }
        let mut driver = -1i64;
        if let (Some(dr), Some(uart)) = (p.driver.as_ref().filter(|dr| dr.interface == "uart"), p.signals.get("uart")) {
            driver = drivers.len() as i64;
            let tx = p.signals.get("uart_tx").unwrap_or(uart);
            drivers.push(json!({"tx": tx.text(), "rx": uart.text(), "diag": pin("diag"), "version": par(&dr.params, "version")}));
        }
        let mut a = json!({"step": pin("step"), "dir": pin("dir"), "stop": stop, "dir_low_is_up": f(par(&p.params, "sense")) < 0.0,
                           "steps_per_mm": steps, "driver": driver, "stop_at": stop_at, "stop_high": stop_high});
        // a switch at the high end of X or Y: pressed at and above its place
        if let (true, Some(s), Some(lo), Some(hi)) = (i < 2, switch, joint["range"][0].as_f64(), joint["range"][1].as_f64()) {
            let home = f(&s.raw["at"]["pos"]);
            if (home - hi).abs() < (home - lo).abs() {
                a["stop_above"] = json!(true);
            }
        }
        axes.push(a);
    }
    d.insert("axes".into(), Value::Array(axes));
    d.insert("drivers".into(), Value::Array(drivers));
    d.insert("travel".into(), Value::Array(travel));
    d.insert("sensorless".into(), json!(sensorless));

    // ---- the figures of the mechanics
    let size = &mech["bodies"]["bed"]["size"];
    let bed = [f(&size[0]), f(&size[1])];
    d.insert("bed_size".into(), json!(bed));
    d.insert("height".into(), json!(f(&mech["joints"]["z"]["range"][1])));
    // where the simulation begins: over the bed's middle, 20 mm up - or the machine's own "start"
    let start = &mech["start"];
    d.insert("start".into(), if start.is_array() { json!([f(&start[0]), f(&start[1]), start[2]]) } else { json!([bed[0] / 2.0, bed[1] / 2.0, 20]) });

    // ---- the parts, each by its rule, in the file's order
    let mut gauges = Vec::new();
    let mut thermistors = Vec::new();
    let mut fans = Vec::new();
    let mut fan_guesses = Vec::new();
    let mut low = Map::new();
    let mut low_parts = 0;
    let mut analogue_guess = None;
    for p in &m.parts {
        match p.rule.as_str() {
            "motor" | "endstop" => {
                let used = if p.rule == "motor" {
                    mech["kinematics"]["motors"].as_object().is_some_and(|ms| ms.values().any(|v| v == &json!(p.id)))
                } else {
                    ["x", "y", "z"].contains(&p.raw["at"]["joint"].as_str().unwrap_or(""))
                };
                if !used {
                    out.report.push(format!("{} ({}): today's runtime has the motors and end switches of X, Y, Z and E only - left out", p.id, p.is));
                }
            }
            "hotend" | "bed" => {
                // a heater with the thermistor that senses it: one entry, the analogue channel from the chip family
                let key = p.rule.as_str();
                if d.contains_key(key) {
                    refused.push(format!("parts.{}: a second {} - today's runtime has one (further hot ends come with the model that has them)", p.id, if key == "bed" { "heated bed" } else { "hot end" }));
                    continue;
                }
                let sensor = m.parts.iter().find(|t| t.rule == "thermistor" && t.raw["senses"] == json!(p.id));
                let adc = sensor.and_then(|t| t.signals.get("signal")).and_then(|pin| Some((pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)));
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
                        d.insert(key.into(), h);
                    }
                    _ => out.report.push(format!("{} ({}): no thermistor senses it (\"senses\": \"{}\" on a thermistor): today's runtime needs both - left out", p.id, p.is, p.id)),
                }
            }
            "thermistor" if p.raw["senses"].is_null() => {
                // a thermistor on no heater: the first one in the chamber (its "mount" says so) feels the enclosure's
                // air, any other the room - by the name of its section, as cfg.rs has them
                let adc = p.signals.get("signal").and_then(|pin| Some((pin.chip, crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin)?)));
                match adc {
                    Some((chip, channel)) if p.raw["mount"]["body"] == "chamber" && !d.contains_key("chamber") => {
                        d.insert("chamber".into(), json!({"mcu": chip, "channel": channel}));
                    }
                    Some((chip, channel)) => thermistors.push(json!({"mcu": chip, "channel": channel, "name": p.cfg.split_whitespace().last().unwrap_or(&p.cfg)})),
                    None => refused.push(format!("parts.{}: its pin has no analogue input", p.id)),
                }
            }
            "thermistor" => {
                let heater = p.raw["senses"].as_str().and_then(|h| m.part(h));
                if !heater.is_some_and(|h| h.rule == "hotend" || h.rule == "bed") {
                    refused.push(format!("parts.{}: a thermistor that senses \"{}\", which is not a heater fitted in this machine - this version's bridge has no rule for it (take \"senses\" out: it then feels the room, or the chamber with \"mount\": {{\"body\": \"chamber\"}})",
                                         p.id, p.raw["senses"].as_str().unwrap_or("?")));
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
                    (Some(ck), Some(da), _) => Some(json!({"clock": ck.text(), "data": da.text(), "x": x, "y": y})),
                    (_, _, Some(pin)) => match crate::hw::library::adc_channel(&m.chips[pin.chip].family, &pin.pin) {
                        Some(channel) => {
                            analogue_guess = Some(format!("the sensor on an analogue input: 0 at rest, rising {} of 4095 per mm pressed", par(&p.params, "counts_per_mm")));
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
                } else {
                    out.report.push(format!("{} ({}): a switch that is high with filament in it needs nothing held - not in the description", p.id, p.is));
                }
            }
            "fan" if p.signals.contains_key("tach") => {
                // a fan with a speed signal: the firmware checks that it turns
                if let (Some(gate), Some(tach)) = (p.signals.get("gate"), p.signals.get("tach")) {
                    fan_guesses.push(format!("speed signal {} belongs to the fan switched by {}", tach.text(), gate.text()));
                    fans.push(json!({"drive0": gate.text(), "drive1": Value::Null, "tach": tach.text(), "drive_low": p.connector["active"] == "low"}));
                }
            }
            "accel" => {
                let pin = |s: &str| p.signals.get(s).map(|x| json!(x.text())).unwrap_or(Value::Null);
                match axes_map(par(&p.params, "axes_map").as_str().unwrap_or("")) {
                    Some(map) if !d.contains_key("accel") => {
                        d.insert("accel".into(), json!({"cs": pin("cs"), "clk": pin("clk"), "mosi": pin("mosi"), "miso": pin("miso"), "map": map}));
                    }
                    Some(_) => refused.push(format!("parts.{}: a second accelerometer on a chip's pins - today's runtime has one of this kind", p.id)),
                    None => refused.push(format!("parts.{}.set.axes_map: {} is not three of x, y, z (each once, with - for the other way), such as \"x,-z,y\"", p.id, par(&p.params, "axes_map"))),
                }
            }
            "fan" => out.report.push(format!("{} ({}, [{}]): a fan without a speed signal - today's runtime carries only fans the firmware checks the speed of - left out", p.id, p.is, p.cfg)),
            other => refused.push(format!("parts.{}: this version's bridge has no rule for a {} (\"{other}\")", p.id, p.is)),
        }
    }
    let mut gauge_guess = Vec::new();
    if gauges.len() > 1 {
        gauge_guess.push(format!("{} gauges under the bed, at its corners in the order given; how stiff the bed is", gauges.len()));
    }
    gauge_guess.extend(analogue_guess);
    // a line between two chips: the trace Creality's prtouch tests and times its probing by
    match &m.wires[..] {
        [] => {}
        [w] => {
            d.insert("wire".into(), json!({"0": w.a.text(), "1": w.b.text()}));
        }
        more => refused.push(format!("nets: {} lines between chips - today's runtime has one (the probe's)", more.len())),
    }
    d.insert("thermistors".into(), Value::Array(thermistors));
    d.insert("gauges".into(), Value::Array(gauges));
    d.insert("leds".into(), json!([]));
    d.insert("held_low".into(), Value::Object(low));
    d.insert("fans".into(), Value::Array(fans));

    // ---- the runtime's fixed tables
    for (key, most, what) in LIMITS {
        let n = match d.get(*key).unwrap_or(&Value::Null) {
            Value::Array(a) => a.len(),
            Value::Object(o) => o.len().max(if *key == "held_low" { low_parts } else { 0 }),
            _ => 0,
        };
        if n > *most {
            refused.push(format!("this machine has {n} {what}; today's runtime carries {most} (it needs the sized runtime, hw-netlist-design.md section 8)"));
        }
    }
    if !refused.is_empty() {
        return Err(refused);
    }
    out.description = ordered(d);
    // cfg.rs's order of saying them
    out.guesses = frame_guesses.into_iter().chain(m.notes.iter().cloned()).chain(gauge_guess).chain(fan_guesses).collect();
    Ok(out)
}
