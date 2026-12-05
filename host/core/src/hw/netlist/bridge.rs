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
//!   boards;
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
    // (no joint of these machines runs against the frame to home: that rule comes with the first model that does)
    d.insert("travel".into(), json!([[0, 0], [0, 0]]));
    d.insert("sensorless".into(), json!(false));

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
    let mut low = Map::new();
    let mut low_parts = 0;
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
                        d.insert(key.into(), h);
                    }
                    _ => out.report.push(format!("{} ({}): no thermistor senses it (\"senses\": \"{}\" on a thermistor): today's runtime needs both - left out", p.id, p.is, p.id)),
                }
            }
            "thermistor" => {
                let heater = p.raw["senses"].as_str().and_then(|h| m.part(h));
                if !heater.is_some_and(|h| h.rule == "hotend" || h.rule == "bed") {
                    refused.push(format!("parts.{}: a thermistor that senses no heater - this version's bridge has no rule for it yet", p.id));
                }
            }
            "touch" => match (p.signals.get("control"), p.signals.get("signal")) {
                (Some(c), Some(s)) if !d.contains_key("touch") => {
                    d.insert("touch".into(), json!({"control": c.text(), "signal": s.text()}));
                }
                _ => refused.push(format!("parts.{}: a second touch probe - today's runtime has one", p.id)),
            },
            "gauge" => {
                if let (Some(ck), Some(da)) = (p.signals.get("clock"), p.signals.get("data")) {
                    if gauges.is_empty() {
                        d.insert("gauge_per_mm".into(), par(&p.params, "counts_per_mm").clone());
                    }
                    // (one gauge: under the nozzle; several at the bed's corners come with the model that has them)
                    gauges.push(json!({"clock": ck.text(), "data": da.text(), "x": 0.0, "y": 0.0}));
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
            "fan" => out.report.push(format!("{} ({}, [{}]): a fan without a speed signal - today's runtime carries only fans the firmware checks the speed of - left out", p.id, p.is, p.cfg)),
            other => refused.push(format!("parts.{}: this version's bridge has no rule for a {} (\"{other}\")", p.id, p.is)),
        }
    }
    d.insert("thermistors".into(), json!([]));
    d.insert("gauges".into(), Value::Array(gauges));
    d.insert("leds".into(), json!([]));
    d.insert("held_low".into(), Value::Object(low));
    d.insert("fans".into(), json!([]));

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
    out.guesses = m.notes.clone();
    Ok(out)
}
