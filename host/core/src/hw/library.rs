//! The parts library (host/core/parts/, compiled in): chip families, boards, devices. Each file is
//! one part; its id is its path under its kind's folder without ".json" ("gd32f303",
//! "creality/k1-mainboard", "driver/tmc2209"). parts/README.md has the schemas; `validate` checks
//! every file against them (a unit test runs it on the whole library).

use super::is_port_pin;
use indexmap::IndexMap;
use serde_json::{json, Value};
use std::sync::OnceLock;

include!("library_files.rs");

/// The kinds of library file, by their folder ("printers": the templates of hw/netlist; "kits": parts that are added together).
pub const KINDS: [&str; 5] = ["chips", "boards", "devices", "printers", "kits"];

pub struct Library {
    /// "chips/gd32f303" ... -> the file
    pub files: IndexMap<String, Value>,
}

pub fn library() -> &'static Library {
    static L: OnceLock<Library> = OnceLock::new();
    L.get_or_init(|| {
        let mut files = IndexMap::new();
        for (path, text) in FILES {
            let mut v: Value = serde_json::from_str(text).unwrap_or_else(|e| json!({"error": format!("{path}: {e}")}));
            // a chip family's "simulated" is the simulated chips' own word (`simchips::family_simulated`), not the
            // file's: one list. (A test holds the files to it, so that they read true as well.)
            if let Some(family) = path.strip_prefix("chips/").map(|f| f.trim_end_matches(".json")).filter(|_| v.get("simulated").is_some())
            {
                v["simulated"] = json!(crate::simchips::family_simulated(family));
            }
            files.insert(path.trim_end_matches(".json").to_string(), v);
        }
        Library { files }
    })
}

/// A part by its kind's folder and id ("chips", "gd32f303").
pub fn get(kind: &str, id: &str) -> Option<&'static Value> {
    library().files.get(&format!("{kind}/{id}"))
}

pub fn chip(family: &str) -> Option<&'static Value> {
    get("chips", family)
}

pub fn board(id: &str) -> Option<&'static Value> {
    get("boards", id)
}

pub fn device(id: &str) -> Option<&'static Value> {
    get("devices", id)
}

/// The parts of a kind's folder ("chips", "boards", "devices", or a device kind: "driver",
/// "accel" ...), (id, file).
pub fn list(kind: &str) -> Vec<(String, &'static Value)> {
    library()
        .files
        .iter()
        .filter_map(|(k, v)| {
            let (folder, id) = k.split_once('/')?;
            let device_kind = if folder == "devices" { id.split('/').next().unwrap_or("") } else { "" };
            (kind.is_empty() || kind == folder || kind == device_kind).then(|| (id.to_string(), v))
        })
        .collect()
}

/// The board of a model's chip ("fits": [{"model": "k1c", "chip": "mcu"}]).
pub fn board_for(model: &str, chip: &str) -> Option<String> {
    list("boards")
        .into_iter()
        .find(|(_, b)| b["fits"].as_array().into_iter().flatten().any(|f| f["model"] == model && f["chip"] == chip))
        .map(|(id, _)| id)
}

/// The host board (SoC board) of boards.json's board and variant ("host": {"board": "t113", "variant": "k2"}).
pub fn host_board_for(board: &str, variant: Option<&str>) -> Option<String> {
    list("boards").into_iter().find(|(_, b)| b["host"]["board"] == board && b["host"]["variant"].as_str() == variant).map(|(id, _)| id)
}

/// A label of a board's connectors -> the chip's pin: "X-STOP" (a connector with one signal pin)
/// or "BLTOUCH.signal" (that pin of the connector).
pub fn label_pin(board_id: &str, _chip: &str, label: &str) -> Option<String> {
    let b = board(board_id)?;
    let (conn, pin) = match label.split_once('.') {
        Some((c, p)) => (c, Some(p)),
        None => (label, None),
    };
    let pins = b["connectors"][conn]["pins"].as_object()?;
    let p = match pin {
        Some(p) => pins.get(p)?,
        None if pins.len() == 1 => pins.values().next()?,
        None => return None,
    };
    p.as_str().map(str::to_string)
}

/// The converter channel of an analogue input as the simulator numbers it (cfg.rs: on most
/// families the input's number; on a GD32H737 32 times the converter plus its input).
pub fn adc_channel(family: &str, pin: &str) -> Option<i64> {
    chip(family)?["adc"].get(pin)?.as_i64()
}

/// The pin of a converter channel.
pub fn adc_pin(family: &str, channel: i64) -> Option<String> {
    chip(family)?["adc"].as_object()?.iter().find(|(_, v)| v.as_i64() == Some(channel)).map(|(k, _)| k.clone())
}

/// Is this a pin a chip of that family has?
pub fn chip_has_pin(family: &str, pin: &str) -> bool {
    let Some(c) = chip(family) else { return false };
    if !is_port_pin(pin) {
        return c["pins"].as_array().is_some_and(|p| p.iter().any(|x| x == pin));
    }
    let port = pin.as_bytes()[1] as char;
    let n: u32 = pin[2..].parse().unwrap_or(99);
    let ports = c["ports"].as_str().unwrap_or("");
    // "A-G", or a list "A,B,C,F"; virtual ports (the K3's motor port J) are listed under "virtual_ports"
    let has = |spec: &str| {
        spec.split(',').map(str::trim).any(|part| match part.split_once('-') {
            Some((a, b)) => a.len() == 1 && b.len() == 1 && (a.as_bytes()[0] as char..=b.as_bytes()[0] as char).contains(&port),
            None => part.len() == 1 && part.starts_with(port),
        })
    };
    let per_port = c["pins_per_port"].as_u64().unwrap_or(16) as u32;
    // a port that has only some of its pins ("port_pins": {"C": [13, 14, 15]}, an N32G430's)
    let bonded = match c["port_pins"][port.to_string()].as_array() {
        Some(list) => list.iter().any(|x| x.as_u64() == Some(n as u64)),
        None => true,
    };
    (has(ports) && bonded || c["virtual_ports"].as_str().is_some_and(has)) && n < per_port
}

fn need(v: &Value, key: &str, what: &str, errs: &mut Vec<String>, path: &str) {
    if v.get(key).is_none_or(|x| x.is_null()) {
        errs.push(format!("{path}: no \"{key}\" ({what})"));
    }
}

/// The part kinds a device file's "machine_kinds" may name (the retired format 1 machine file's).
const MACHINE_KINDS: &[&str] = &[
    "stepper",
    "stepper-driver",
    "heater",
    "thermistor",
    "fan",
    "tool-docks",
    "nozzle-coil",
    "mains-watch",
    "feeder-wheels",
    "park-sensor",
    "probe",
    "test-trace",
    "cutter-finder",
    "nozzle-wiper",
    "z-limit-switches",
    "load-cell",
    "led-strip",
    "display",
    "buzzer",
    "fixed-level",
    "filament-selector",
    "accelerometer",
    "io-expander",
    "tool-changer",
    "x-stop",
    "eddy-coil",
    "z-motor",
    "thermistor-table",
    "mod-kit",
    "box-coupling",
    "attached-probe",
    "cutter-switch",
    "unknown",
    "unit",
];

/// The errors of one library file (its path under parts/, its contents).
pub fn validate(path: &str, v: &Value) -> Vec<String> {
    let mut errs = Vec::new();
    if let Some(e) = v["error"].as_str() {
        return vec![e.to_string()];
    }
    let Some((folder, rest)) = path.trim_end_matches(".json").split_once('/') else {
        return vec![format!("{path}: not in a kind's folder")];
    };
    if v["id"].as_str() != Some(rest) {
        errs.push(format!("{path}: \"id\" must be \"{rest}\" (its path)"));
    }
    need(v, "name", "what it is called", &mut errs, path);
    if v["sources"].as_array().is_none_or(Vec::is_empty) {
        errs.push(format!("{path}: no \"sources\" (where its figures come from)"));
    }
    match folder {
        "chips" => {
            if v["schema"] != "chip" {
                errs.push(format!("{path}: \"schema\" must be \"chip\""));
            }
            for k in ["core", "emulator"] {
                need(v, k, "", &mut errs, path);
            }
            if v["ports"].as_str().is_none() && v["pins"].as_array().is_none() {
                errs.push(format!("{path}: neither \"ports\" nor \"pins\""));
            }
            for (pin, ch) in v["adc"].as_object().into_iter().flatten() {
                if !ch.is_i64() {
                    errs.push(format!("{path}: adc {pin}: not a channel number"));
                }
                if !chip_has_pin(rest, pin) && chip(rest).is_some() {
                    errs.push(format!("{path}: adc {pin}: no such pin"));
                }
            }
            for (name, p) in v["peripherals"].as_object().into_iter().flatten() {
                for (signal, options) in p.as_object().into_iter().flatten() {
                    for o in options.as_array().into_iter().flatten() {
                        if o.as_str().is_some_and(|o| is_port_pin(o) && !chip_has_pin(rest, o)) {
                            errs.push(format!("{path}: {name}.{signal}: {o} is not a pin of the chip"));
                        }
                    }
                }
            }
        }
        "boards" => {
            if v["schema"] != "board" {
                errs.push(format!("{path}: \"schema\" must be \"board\""));
            }
            let host = v["host"].is_object();
            if !host && v["chips"].as_array().is_none_or(Vec::is_empty) {
                errs.push(format!("{path}: a board with no chips and not a host board"));
            }
            let families: Vec<&str> = v["chips"].as_array().into_iter().flatten().filter_map(|c| c["family"].as_str()).collect();
            for f in &families {
                if chip(f).is_none() {
                    errs.push(format!("{path}: chip family \"{f}\" is not in the library"));
                }
            }
            let family = families.first().copied().unwrap_or("");
            for (pin, _) in v["pins"].as_object().into_iter().flatten() {
                if !family.is_empty() && !chip_has_pin(family, pin) {
                    errs.push(format!("{path}: pin {pin}: not a pin of a {family}"));
                }
            }
            for (name, c) in v["connectors"].as_object().into_iter().flatten() {
                for (signal, pin) in c["pins"].as_object().into_iter().flatten() {
                    if pin.as_str().is_some_and(|p| !family.is_empty() && !chip_has_pin(family, p)) {
                        errs.push(format!("{path}: connector {name}.{signal}: {pin} is not a pin of a {family}"));
                    }
                }
            }
            for s in v["soldered"].as_array().into_iter().flatten() {
                if s["part"].as_str().is_some_and(|p| device(p).is_none()) {
                    errs.push(format!("{path}: soldered part {}: not in the library", s["part"]));
                }
            }
            if host && v["host"]["board"].as_str().is_none() {
                errs.push(format!("{path}: \"host\" without the boards.json board"));
            }
        }
        "devices" => {
            if v["schema"] != "device" {
                errs.push(format!("{path}: \"schema\" must be \"device\""));
            }
            let kind = rest.split('/').next().unwrap_or("");
            if v["kind"].as_str() != Some(kind) {
                errs.push(format!("{path}: \"kind\" must be \"{kind}\" (its folder)"));
            }
            // (a type that only format 3 machines use says its ports and parameters under "netlist" instead)
            if v["machine_kinds"].as_array().is_none_or(Vec::is_empty) && !v["netlist"].is_object() {
                errs.push(format!("{path}: no \"machine_kinds\" (the machine file's part kinds it can be)"));
            }
            for k in v["machine_kinds"].as_array().into_iter().flatten() {
                if !MACHINE_KINDS.contains(&k.as_str().unwrap_or("")) {
                    errs.push(format!("{path}: machine kind {k} is not one of the machine file's"));
                }
            }
            for (role, p) in v["pins"].as_object().into_iter().flatten() {
                if p["dir"].as_str().is_none_or(|d| !["out", "in", "analog", "bidir", "bus"].contains(&d)) {
                    errs.push(format!("{path}: pin {role}: \"dir\" must be out, in, analog, bidir or bus"));
                }
            }
        }
        "printers" => {
            if v["schema"] != "printer" {
                errs.push(format!("{path}: \"schema\" must be \"printer\""));
            }
            if v["fits"].as_array().is_none_or(Vec::is_empty) {
                errs.push(format!("{path}: no \"fits\" (the models it is the template of)"));
            }
            // the machine itself must read without an error or a warning, and today's runtime must run it
            let machine = super::netlist::adopt::machine_from(rest, v, None);
            let doc = super::netlist::jsonc::Doc { value: machine, ..Default::default() };
            let defs = super::netlist::Defs::library();
            let (m, issues) = super::netlist::read(&doc, &defs);
            errs.extend(issues.iter().map(|i| format!("{path}: machine: {}: {}", i.path, i.what)));
            if let Some(Err(refused)) = m.map(|m| super::netlist::bridge::lower(&m, &defs, None, None)) {
                errs.extend(refused.iter().map(|r| format!("{path}: machine: {r}")));
            }
        }
        "kits" => {
            if v["schema"] != "kit" {
                errs.push(format!("{path}: \"schema\" must be \"kit\""));
            }
            if v["fits"].as_array().is_none_or(Vec::is_empty) || v["parts"].as_object().is_none_or(|p| p.is_empty()) {
                errs.push(format!("{path}: a kit has \"fits\" (the models it is for) and \"parts\""));
            }
            // added to each template of a model it fits, the machine must read and run
            for model in v["fits"].as_array().into_iter().flatten().filter_map(Value::as_str) {
                let Some((tid, t)) = super::netlist::adopt::template_for(model) else { continue };
                let machine = super::netlist::adopt::machine_from(&tid, t, None);
                let text = super::netlist::adopt::text_of(&machine, &[]);
                let defs = super::netlist::Defs::library();
                match super::netlist::kit::apply(&text, rest, &defs, &[]) {
                    Ok((with, _)) => match super::netlist::read_text(&with, &defs) {
                        Ok((m, issues)) => {
                            errs.extend(issues.iter().map(|i| format!("{path}: on {tid}: {}: {}", i.path, i.what)));
                            if let Err(refused) = super::netlist::bridge::lower(&m, &defs, None, None) {
                                errs.extend(refused.iter().map(|r| format!("{path}: on {tid}: {r}")));
                            }
                        }
                        Err(e) => errs.push(format!("{path}: on {tid}: {e:#}")),
                    },
                    Err(e) => errs.push(format!("{path}: on {tid}: {e:#}")),
                }
            }
        }
        _ => errs.push(format!("{path}: \"{folder}\" is not a kind of the library ({})", KINDS.join(", "))),
    }
    errs
}

/// Every library file's errors.
pub fn validate_all() -> Vec<String> {
    library().files.iter().flat_map(|(k, v)| validate(&format!("{k}.json"), v)).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A chip file's "simulated" reads as the simulated chips have it (`simchips::family_simulated`): the
    /// library takes the value from there, and the files are held to it so that nobody reads a stale word.
    #[test]
    fn chip_files_say_simulated_as_the_simulated_chips_do() {
        let mut seen = 0;
        for (path, text) in FILES.iter().filter(|(p, _)| p.starts_with("chips/")) {
            let family = path.trim_start_matches("chips/").trim_end_matches(".json");
            let file: Value = serde_json::from_str(text).unwrap();
            assert_eq!(
                file["simulated"],
                json!(crate::simchips::family_simulated(family)),
                "{path}: \"simulated\" is not what simchips says of a {family}"
            );
            assert_eq!(chip(family).unwrap()["simulated"], file["simulated"]);
            seen += 1;
        }
        assert!(
            seen >= 10
                && crate::simchips::family_simulated("at32f403a")
                && crate::simchips::family_simulated("at32f415")
                && !crate::simchips::family_simulated("gd32h737")
        );
    }
}
