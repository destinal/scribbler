//! The window's Hardware page: a printer's hardware file (scribbler_core::hw::netlist), and the editing commands of
//! `scribbler hw ID ...` for it.

use super::{guarded, text};
use scribbler_core::hw;
use scribbler_core::machine::Machine;
use std::ffi::c_char;

/// What the three calls of the retired format 1 page answer: an error that says what the page's printer needs.
fn retired(id: &str, what: &str) -> anyhow::Error {
    anyhow::anyhow!(
        "{what} belonged to the format 1 machine file and the hardware read from printer.cfg at each start, which are retired: {}",
        hw::no_file(id)
    )
}

/// Retired (2026-12-08): the format 1 Hardware page's view. Kept so that a window built against it still links;
/// always an error. A printer's hardware is `nvm_hw_file_json`'s.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_view_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Err(retired(&id, "this view")))
}

/// Retired (2026-12-08): the format 1 page's add/remove/set. Always an error. Changes go through `nvm_hw_do_json`.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_change_json(id: *const c_char, _op: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Err(retired(&id, "this change")))
}

/// Retired (2026-12-08): the format 1 page's export of printer.cfg lines. Always an error. A part's lines:
/// `nvm_hw_do_json` with "export".
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_config_json(id: *const c_char, _what: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Err(retired(&id, "this export")))
}

// ---- a printer on its own hardware file (hw-netlist-design.md, format 3): what the window's
// Hardware page reads, and the editing commands of `scribbler hw ID ...` for it

use scribbler_core::hw::netlist;
use serde_json::{json, Value};

/// "mcu.PC2" -> ("mcu", "PC2")
fn chip_pin(text: &str) -> Option<(&str, &str)> {
    text.split_once('.')
}

/// What an Add or a Move dialog offers: the part types a format 3 machine can have, each
/// board's connectors with what is plugged into them, and each chip's pins with nothing on them.
fn choices(m: &Machine, file: &Value) -> Value {
    let defs = netlist::defs_of(&m.dir);
    let types: Vec<Value> = hw::library::list("devices")
        .into_iter()
        .filter(|(_, d)| d["netlist"]["rule"].is_string())
        .map(|(id, d)| {
            json!({"id": id, "name": d["name"], "kind": d["kind"], "about": d["about"], "plugs": d["netlist"]["plugs"],
               "signals": d["netlist"]["signals"], "params": d["netlist"]["params"]})
        })
        .collect();
    // where each part is: a connector ("main.X_MOTOR"), or pins ("main.mcu.PA8", or signal by signal)
    let mut plugged: Vec<(String, String, bool)> = Vec::new();
    for (id, p) in file["parts"].as_object().into_iter().flatten() {
        let on = p["enabled"] != false;
        match &p["on"] {
            Value::String(s) => plugged.push((s.clone(), id.clone(), on)),
            Value::Object(o) => plugged.extend(o.values().filter_map(Value::as_str).map(|s| (s.to_string(), id.clone(), on))),
            _ => {}
        }
    }
    let (mut connectors, mut pins) = (Vec::new(), Vec::new());
    for (board, b) in file["boards"].as_object().into_iter().flatten() {
        let Some(def) = defs.get("boards", b["is"].as_str().unwrap_or("")) else { continue };
        let mut used: Vec<String> = Vec::new(); // "mcu.PC2": pins a connector, a driver or a part has
        for d in def["onboard"].as_object().into_iter().flatten() {
            used.extend(d.1["pins"].as_object().into_iter().flatten().filter_map(|(_, v)| v.as_str()).map(str::to_string));
        }
        for (name, c) in def["connectors"].as_object().into_iter().flatten() {
            // its lines: its own signals, or those of the on-board driver it comes from ("drv_x.motor")
            let from = c["from"].as_str().and_then(|f| f.split_once('.')).map(|(d, _)| &def["onboard"][d]["pins"]);
            let signals: Vec<(String, String)> = c["signals"]
                .as_object()
                .or(from.and_then(Value::as_object))
                .into_iter()
                .flatten()
                .filter_map(|(k, v)| Some((k.clone(), v.as_str()?.to_string())))
                .collect();
            used.extend(signals.iter().map(|(_, p)| p.clone()));
            let wh = format!("{board}.{name}");
            let part = plugged.iter().find(|(w, _, _)| *w == wh);
            connectors.push(json!({"where": wh, "board": board, "name": name, "type": c["type"],
                "chip": signals.iter().find_map(|(_, p)| chip_pin(p).map(|(c, _)| c.to_string())),
                "pins": signals.iter().filter(|(k, _)| k != "en").map(|(k, p)| format!("{k} {}", chip_pin(p).map(|(_, p)| p).unwrap_or(p))).collect::<Vec<_>>(),
                "part": part.map(|(_, id, _)| id.clone()), "part_enabled": part.map(|(_, _, on)| *on)}));
        }
        for chip in def["chips"].as_array().into_iter().flatten() {
            let (Some(cid), Some(family)) = (chip["id"].as_str(), chip["family"].as_str()) else { continue };
            let Some(cdef) = hw::library::chip(family) else { continue };
            let (Some(ports), per) = (cdef["ports"].as_str(), cdef["pins_per_port"].as_u64().unwrap_or(16)) else { continue };
            let (first, last) = (ports.chars().next().unwrap_or('A'), ports.chars().last().unwrap_or('A'));
            let mut free = Vec::new();
            for port in first..=last {
                for n in 0..per {
                    let pin = format!("P{port}{n}");
                    let (on_board, as_part) = (format!("{cid}.{pin}"), format!("{board}.{cid}.{pin}"));
                    if used.contains(&on_board)
                        || plugged.iter().any(|(w, _, on)| *on && *w == as_part)
                        || !def["unmodelled"][&on_board].is_null()
                    {
                        continue;
                    }
                    free.push(json!({"pin": pin, "analog": !cdef["adc"][&pin].is_null()}));
                }
            }
            pins.push(json!({"board": board, "chip": cid, "family": family, "free": free}));
        }
    }
    json!({"types": types, "connectors": connectors, "pins": pins, "boards": library_boards()})
}

/// The library's boards, for "Swap for another board": each with its connectors (name: type) and its chips' families
fn library_boards() -> Vec<Value> {
    hw::library::list("boards")
        .into_iter()
        .map(|(id, d)| {
            let conn: serde_json::Map<String, Value> =
                d["connectors"].as_object().into_iter().flatten().map(|(n, c)| (n.clone(), c["type"].clone())).collect();
            let families: Vec<Value> = d["chips"].as_array().into_iter().flatten().map(|c| c["family"].clone()).collect();
            json!({"id": id, "name": d["name"], "rev": d["rev"], "host": !d["host"].is_null(), "connectors": conn, "chips": families})
        })
        .collect()
}

/// The printer's hardware for the window's page: {"running", "adopted" (it runs from a hardware
/// file of its own), "hardware_file" (`scribbler hw ID --json`), "choices" (what can be added
/// and where), "template" (the model's, if it has one: `adopt` can be offered), "kept" (a file
/// of its own kept by an earlier version's `unadopt` is beside it: its next start takes it up), "moves" (its moves to a file of its own and back, in
/// words: `adopt::moves_said`), "taken_back" (its user took it back: a start does not move it by itself)}.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_file_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || {
        let m = Machine::open(&id)?;
        let adopted = netlist::adopted(&m.dir);
        let mut out = json!({"running": m.running(), "adopted": adopted,
            "template": m.model()["id"].as_str().and_then(netlist::adopt::template_for).map(|(t, _)| t),
            // ("taken_back": always false now - a printer is given a hardware file at every start; kept for the page that reads it)
            "kept": m.dir.join(netlist::KEPT).is_file(), "moves": netlist::adopt::moves_said(&m), "taken_back": false});
        if adopted {
            out["hardware_file"] = netlist::status(&m).unwrap_or(Value::Null);
            let file = std::fs::read_to_string(m.dir.join(hw::FILE))
                .ok()
                .and_then(|t| netlist::jsonc::parse(&t).ok())
                .map(|d| d.value)
                .unwrap_or_default();
            out["choices"] = choices(&m, &file);
            // OpenAMS's Cortex Bridge and its chain, with what the running bridge says of them (null: none)
            out["openams"] = scribbler_core::openams::page(&m);
        }
        Ok(out)
    })
}

/// One of `scribbler hw ID ...`'s commands on the printer's hardware file: {"op": "set", "part",
/// "values": {key: text}} | "plug" (part, to) | "add" (name, type, on, values) | "remove" (part)
/// | "add-words" (words: `hw ID add`'s, e.g. ["ams-2-pro"]) | "ams-order" (order: the AMS units' names) | "rename" (part, to) | "disable" / "enable" (what: a part, a board, board.chip) | "run"
/// (chip or "all", kind) | "undo" | "history" | "revert" (to: a stamp or "template") | "lint"
/// (read anew) | "ack" / "unack" / "fix" (key; fix without one: all from the config) | "adopt"
/// (dry_run, anyway) | "kits" (adds "kits") | "kit-preview" (kit, values: the add-kit words; adds
/// "preview") | "add-kit" (kit, values, dry_run) | "remove-kit" (kit) | "replace" (part, type, values) | "board"
/// (board, type) | "update" (path: empty - the hardware update applied; a kept change's path, boards.NAME or all) |
/// "update-undo" (the last update put back) | "update-not-now" (the launcher's notice hidden until a newer change) | "update-plan" (adds "plan": what the update would bring in) | "export" (parts: [] for all; adds
/// "text": printer.cfg lines to put in by hand - nothing writes printer.cfg). The answer: {"lines": what the command says}; adopt adds "identical",
/// "switched", "template" and "differences" (in words, one a line), lint "report". A refusal is {"ok": false, "error"}.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_do_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let mut m = Machine::open(&id)?;
        let word = |k: &str| op[k].as_str().unwrap_or("").to_string();
        let pairs = || -> Vec<(String, String)> {
            op["values"]
                .as_object()
                .into_iter()
                .flatten()
                .map(|(k, v)| (k.clone(), v.as_str().map(str::to_string).unwrap_or_else(|| v.to_string())))
                .collect()
        };
        let mut out = json!({});
        let lines = match op["op"].as_str().unwrap_or("") {
            "set" => netlist::edit::set(&m, &word("part"), &pairs())?,
            "plug" => netlist::edit::plug(&m, &word("part"), &word("to"))?,
            "add" => {
                let mut words = vec![word("name"), "=".to_string(), word("type"), "on".to_string(), word("on")];
                words.extend(pairs().into_iter().map(|(k, v)| format!("{k}={v}")));
                netlist::edit::add(&m, &words)?
            }
            // the short forms of `hw ID add` (OpenAMS's: "openams-bridge", "ams-2-pro" ...): {"words": [...]}
            "add-words" => {
                let words: Vec<String> =
                    op["words"].as_array().into_iter().flatten().filter_map(|w| w.as_str().map(str::to_string)).collect();
                netlist::edit::add(&m, &words)?
            }
            // the AMS units of the Cortex Bridge plugged in another order: {"order": ["ams2", "ams1"]}
            "ams-order" => {
                let order: Vec<String> =
                    op["order"].as_array().into_iter().flatten().filter_map(|w| w.as_str().map(str::to_string)).collect();
                netlist::edit::ams_order(&m, &order)?
            }
            // what OpenAMS's oams.cfg calls each AMS on the running printer (adds "units": {uid: {name, idx}})
            "openams-klipper" => {
                out["units"] = scribbler_core::openams::klipper_units(&m);
                Vec::new()
            }
            "remove" => netlist::edit::remove(&m, &word("part"))?,
            "rename" => netlist::edit::rename(&m, &word("part"), &word("to"))?,
            o @ ("disable" | "enable") => netlist::run::enable(&m, &word("what"), o == "enable")?,
            "run" => {
                let kind = netlist::run::kind_of(&op["kind"]).ok_or_else(|| anyhow::anyhow!("a chip runs emulated or simulated"))?;
                let chip = word("chip");
                // ("dict": simulated with the dictionary of that firmware file, `simdict`)
                let dict = op["dict"].as_str().filter(|d| !d.is_empty()).map(std::path::Path::new);
                netlist::run::set(&m, (chip != "all").then_some(chip.as_str()), kind, op["unproven"] == true, dict)?
            }
            "undo" => netlist::edit::undo(&m)?,
            // a Creator 5's tool holder somewhere else now: {"tool": N, "x": X, "y": Y}
            "holder" => netlist::holders::set(
                &m,
                op["tool"].as_u64().unwrap_or(0) as usize,
                op["x"].as_f64().unwrap_or(f64::NAN),
                op["y"].as_f64().unwrap_or(f64::NAN),
            )?,
            "history" => netlist::edit::history(&m)?,
            "revert" => netlist::edit::revert(&m, &word("to"))?,
            "lint" => {
                let report = netlist::lint::of_printer(&m, true)?;
                out["report"] = report.json(&m.id);
                report.lines(&m.name(), &m.id, op["all"] == true)
            }
            "ack" => netlist::lint::ack(&m, &word("key"))?,
            "unack" => netlist::lint::unack(&m, &word("key"))?,
            "fix" => netlist::lint::fix(&m, op["key"].as_str())?,
            "adopt" => {
                // ("anyway": moved even where the template differs - the user saw the differences: "Move to template")
                let done = netlist::adopt::adopt_with(&mut m, op["dry_run"] == true, op["anyway"] == true)?;
                out["identical"] = json!(done.identical);
                out["switched"] = json!(done.switched);
                out["template"] = json!(done.template);
                out["differences"] = json!(done.differences);
                done.lines
            }
            // phases 6 and 7: kits, another type in a part's place, another board, a correction taken, the lines
            "kits" => {
                out["kits"] = json!(netlist::kit::offered(&m));
                Vec::new()
            }
            "kit-preview" => {
                out["preview"] = netlist::kit::preview(&m, &word("kit"), &pairs())?;
                Vec::new()
            }
            "add-kit" => netlist::kit::add_kit(&m, &word("kit"), &pairs(), op["dry_run"] == true)?,
            "remove-kit" => netlist::kit::remove_kit(&m, &word("kit"))?,
            "replace" => netlist::edit::replace(&m, &word("part"), &word("type"), &pairs())?,
            "board" => netlist::edit::board(&m, &word("board"), &word("type"))?,
            // the hardware update: "path" empty - apply it; a path, boards.NAME or all - the new value where the user's was kept
            "update" => match word("path").as_str() {
                "" => netlist::update::apply(&m)?,
                path => netlist::update::update(&m, path)?,
            },
            "update-undo" => netlist::update::undo(&m)?,
            // "Not now": the launcher's notice hidden until a newer change comes
            "update-not-now" => {
                netlist::update::not_now(&m.dir)?;
                Vec::new()
            }
            "update-plan" => {
                out["plan"] = netlist::update::plan(&m.dir).json();
                Vec::new()
            }
            "export" => {
                let only: Vec<String> =
                    op["parts"].as_array().into_iter().flatten().filter_map(|p| p.as_str().map(str::to_string)).collect();
                out["text"] = json!(netlist::export::text(&m, (!only.is_empty()).then_some(&only[..]))?);
                Vec::new()
            }
            other => anyhow::bail!("nvm_hw_do_json: no such op \"{other}\""),
        };
        out["lines"] = json!(lines);
        Ok(out)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_library_boards_carry_their_connectors_and_chip_families() {
        let boards = library_boards();
        let nozzle = boards.iter().find(|b| b["id"] == "creality/k1-nozzle-board").expect("the K1 tool-head board is in the library");
        assert_eq!(nozzle["connectors"]["TH0"], "analog");
        assert_eq!(nozzle["chips"], json!(["gd32f303"]));
        assert_eq!(nozzle["host"], false);
        assert!(boards.iter().any(|b| b["host"] == true), "a printer computer is among them");
    }
}
