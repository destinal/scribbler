//! The machine's coupling to filament boxes: the file's `"boxes"`.
//!
//! A printer made for filament boxes (a CFS on the RS-485 line, a feed unit) shares two things with them, and both
//! are wiring: the filament switch the boxes' filament arrives at, and the switch at the cutter. The file says them
//! in one key,
//!
//! ```jsonc
//! "boxes": {"feeds": "filament_sensor", "cutter_switch": "head.nozzle.PB1"}
//! ```
//!
//! `feeds` names a `filament/switch` part; `cutter_switch` is where the cutter's switch is wired - a raw pin, one
//! signal of a connector, or the name of a `filament/cutter-switch` part where the machine has one (the Ender-3
//! V4). The key changes nothing in a machine without boxes: it is read when boxes or a feed unit are fitted
//! (`Machine::box_member`), and gives the description's "box". (The K1 CFS kit's coupling is the kit's own parts:
//! `super::kit`.)
//!
//! Until 2026-12-09 a start read this from [box] / [cut] of printer.cfg (`cfg::box_coupling`). Now printer.cfg is
//! read for it only by the import (`from_config`: `hw import`, and once at a start for a file that came from a
//! printer.cfg before the key existed) and by the config check, which reports a printer.cfg that disagrees.

use super::{jsonc, Level, Machine, Pin, Reading};
use serde_json::{json, Map, Value};
use std::path::Path;

/// The file's `"boxes"`, resolved.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Boxes {
    /// the filament switch part the boxes' filament arrives at
    pub feeds: Option<String>,
    /// the pin of the switch at the cutter
    pub cutter_switch: Option<Pin>,
}

fn rule_of(defs: &super::Defs, part: &Value) -> String {
    part["is"].as_str().and_then(|is| defs.get("devices", is)).and_then(|t| t["netlist"]["rule"].as_str()).unwrap_or("").to_string()
}

/// Reads `"boxes"` of the file `v` (the parts are read already: `signals` gives a fitted part's pin).
pub(super) fn read(
    r: &mut Reading<'_>,
    v: &Value,
    defs: &super::Defs,
    signals: &dyn Fn(&str) -> Option<Pin>,
    taken: &indexmap::IndexMap<(usize, String), (String, bool, bool, String)>,
) -> Option<Boxes> {
    let b = v["boxes"].as_object()?;
    let parts = v["parts"].as_object().cloned().unwrap_or_default();
    let named = |rule: &str| -> Vec<String> { parts.iter().filter(|(_, p)| rule_of(defs, p) == rule).map(|(id, _)| id.clone()).collect() };
    let mut out = Boxes::default();
    if let Some(name) = b.get("feeds").and_then(Value::as_str) {
        if parts.get(name).is_some_and(|p| rule_of(defs, p) == "filament-switch") {
            out.feeds = Some(name.to_string());
        } else {
            let switches = named("filament-switch");
            r.error(
                "boxes.feeds",
                format!(
                    "\"{name}\" is not a filament switch of this machine: \"feeds\" names the filament/switch part the boxes' filament arrives at{}",
                    if switches.is_empty() { String::new() } else { format!(" ({})", switches.join(", ")) }
                ),
            );
        }
    }
    if let Some(text) = b.get("cutter_switch").and_then(Value::as_str) {
        let path = "boxes.cutter_switch";
        let words: Vec<&str> = text.split('.').collect();
        let before = r.issues.len();
        let pin = match words[..] {
            // a part: the machine's own switch at the cutter
            [name] => {
                if parts.get(name).is_some_and(|p| rule_of(defs, p) == "cut-switch") {
                    signals(name)
                } else {
                    let switches = named("cut-switch");
                    r.error(
                        path,
                        format!(
                            "\"{name}\" is not a cutter switch of this machine: write where the switch is wired (\"head.nozzle.PB1\", \"head.CUT_SWITCH.signal\"){}",
                            if switches.is_empty() {
                                String::new()
                            } else {
                                format!(", or the name of its filament/cutter-switch part ({})", switches.join(", "))
                            }
                        ),
                    );
                    None
                }
            }
            [board, second, third] => {
                let Some(bdef) = r.boards.get(board).map(|(_, def)| *def) else {
                    let names: Vec<String> = r.boards.keys().cloned().collect();
                    r.error(path, format!("the machine has no board \"{board}\"{}", super::meant(board, names.iter())));
                    return Some(out);
                };
                let pin = if r.chip_index(board, second).is_some() {
                    r.raw_pin(path, text)
                } else {
                    bdef["connectors"][second]["signals"][third].as_str().and_then(|t| r.board_pin(board, t))
                };
                if pin.is_none() && r.issues.len() == before {
                    r.error(path, format!("\"{text}\" is not a pin of this machine: a raw pin is board.chip.PIN, one signal of a connector board.CONNECTOR.signal"));
                }
                // (the pin of a part: the machine's own cutter switch may be named either way; anything else is two users)
                if let Some((other, _, _, _)) = pin.as_ref().and_then(|p| taken.get(&(p.chip, p.pin.clone()))) {
                    let own = other.strip_prefix("part \"").and_then(|o| o.strip_suffix('"')).and_then(|id| parts.get(id));
                    if own.is_none_or(|p| rule_of(defs, p) != "cut-switch") {
                        r.strict(path, format!("{text} is already used by {other}: the cutter's switch has a pin of its own"));
                    }
                }
                pin
            }
            _ => {
                r.error(path, format!("\"{text}\": where the cutter's switch is wired - a raw pin (board.chip.PIN), one signal of a connector (board.CONNECTOR.signal), or the name of a filament/cutter-switch part"));
                None
            }
        };
        out.cutter_switch = pin;
    }
    Some(out)
}

/// After chips that are not fitted left the machine (`super::read`): the cutter switch's pin on a chip that is gone
/// goes with it, the others are renumbered.
pub(super) fn without_chips(b: &mut Option<Boxes>, gone: &[usize]) {
    let Some(b) = b else { return };
    if b.cutter_switch.as_ref().is_some_and(|p| gone.contains(&p.chip)) {
        b.cutter_switch = None;
    }
    if let Some(p) = &mut b.cutter_switch {
        p.chip -= gone.iter().filter(|g| **g < p.chip).count();
    }
}

/// The description's "box" for a machine with boxes or a feed unit fitted: which of the description's "held_low"
/// switches the boxes' filament arrives in (the first where the file names none, or one that is not fitted), and
/// the pin of the switch at the cutter. `d` is the machine's description (`bridge::lower`).
pub fn coupling(m: &Machine, d: &Value) -> Value {
    let b = m.boxes.clone().unwrap_or_default();
    let fed = b.feeds.as_deref().and_then(|f| m.part(f)).and_then(|p| p.signals.get("signal")).map(Pin::text);
    let index = fed
        .and_then(|pin| {
            d["held_low"].as_object()?.iter().find(|(_, v)| v.as_str() == Some(pin.as_str())).and_then(|(i, _)| i.parse::<u64>().ok())
        })
        .unwrap_or(0);
    json!({"filament": index, "cut_switch": b.cutter_switch.map(|p| Value::String(p.text())).unwrap_or(Value::Null)})
}

/// `coupling` of the printer in `dir`, from its hardware file as it is now.
pub fn coupling_of(dir: &Path, d: &Value) -> Value {
    let read = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok().and_then(|t| super::read_text(&t, &super::defs_of(dir)).ok());
    match read {
        Some((m, _)) => coupling(&m, d),
        None => json!({"filament": 0, "cut_switch": null}),
    }
}

/// How the file writes a chip's pin as the cutter switch: the machine's cutter switch part where one is on it, else
/// the raw pin.
pub(super) fn pin_written(m: &Machine, pin: &Pin) -> String {
    if let Some(p) = m.parts.iter().find(|p| p.rule == "cut-switch" && p.signals.get("signal") == Some(pin)) {
        return p.id.clone();
    }
    let c = &m.chips[pin.chip];
    format!("{}.{}.{}", c.board, c.def, pin.pin)
}

/// The `"boxes"` key a configuration's [box] / [cut] give for the machine `m` (the import's reading): None where
/// the configuration says nothing of it that the machine has. `sensor`: the [filament_switch_sensor] section that
/// [box] filament_sensor names; `cut`: the cutter switch's chip (Klipper's name) and pin.
pub fn key_from(m: &Machine, sensor: Option<&str>, cut: Option<(&str, &str)>) -> Option<Value> {
    let mut key = Map::new();
    if let Some(p) = sensor.and_then(|s| m.parts.iter().find(|p| p.rule == "filament-switch" && p.cfg == s)) {
        key.insert("feeds".into(), json!(p.id));
    }
    if let Some((chip, pin)) = cut {
        if let Some(i) = super::lint::chip_named(m, chip) {
            key.insert("cutter_switch".into(), json!(pin_written(m, &Pin { chip: i, pin: pin.to_string() })));
        }
    }
    (!key.is_empty()).then_some(Value::Object(key))
}

/// `key_from` with a configuration read by cfg.rs.
pub fn key_from_config(m: &Machine, cfg: &crate::cfg::Config) -> Option<Value> {
    let w = crate::cfg::box_wiring(cfg);
    key_from(m, w.sensor.as_deref(), w.cut_switch.as_ref().map(|(c, p)| (c.as_str(), p.as_str())))
}

/// The key as a person reads it: "the boxes feed filament_sensor; the cutter's switch is on head.nozzle.PB1".
pub fn said(key: &Value) -> String {
    let mut parts = Vec::new();
    if let Some(f) = key["feeds"].as_str() {
        parts.push(format!("the boxes feed {f}"));
    }
    if let Some(c) = key["cutter_switch"].as_str() {
        parts.push(format!("the cutter's switch is {}", if c.contains('.') { format!("on {c}") } else { format!("the part {c}") }));
    }
    parts.join("; ")
}

/// At a start, before the file is compiled: a file that has no `"boxes"` and did not come from a template that
/// could give it one (a draft from the printer's own printer.cfg, made before the key existed) takes the key from
/// printer.cfg, once - what the import does now. The previous file goes to the history (`hw ID undo`). Returns what
/// to say. A file made from a template gets the key as a correction of its template (`update`), not here.
pub fn at_start(dir: &Path, config: &Path) -> Option<String> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok()?;
    let doc = jsonc::parse(&text).ok()?;
    if !doc.value["boxes"].is_null() || doc.value["from"].is_string() {
        return None;
    }
    let file = config.join("printer.cfg");
    let cfg = file.is_file().then(|| crate::cfg::read(&file)).filter(|c| c.contains_key("box") || c.contains_key("cut"))?;
    let (m, _) = super::read_text(&text, &super::defs_of(dir)).ok()?;
    let key = key_from_config(&m, &cfg)?;
    let new = jsonc::set(&text, "boxes", &key).ok()?;
    // (the file must still read with it)
    let (_, issues) = super::read_text(&new, &super::defs_of(dir)).ok()?;
    if issues.iter().any(|i| i.level == Level::Error && i.path.starts_with("boxes")) {
        return None;
    }
    super::run::save(dir, &new).ok()?;
    Some(format!(
        "{}: the coupling to filament boxes is now part of the hardware file and was taken from printer.cfg, once: \"boxes\": {} ({}). From now on the file says it, and printer.cfg is only compared with it (`scribbler hw ID lint`)",
        crate::hw::FILE,
        jsonc::compact(&key),
        said(&key)
    ))
}
