//! The Creator 5's tool holders: where each IS (the hardware file's `mechanics.changer.docks[].at`, hardware since
//! the templates' rev 3) beside where its firmware believes it is (`[creator5_toolchanger] tN_dock_x/y`, its saved
//! calibration over them: `cfg::read`), for `hw ID` and the Hardware page's "Tool holders" table; and a holder
//! moved by hand (`hw ID holder N X Y`: a bracket replaced or bumped), in place, kept in the history.
//!
//! What a difference does on the simulated printer is the emulator's (qemu/hw/arm/holders.c.inc); the figures here
//! are its, to say it before a start: the empty carriage's face meets the head at the holder's X and the belt gives
//! about `GIVE_MM` more before the motor loses steps; the grab switch closes within `TOUCH_MM`; the lock takes the
//! head within `ALIGN_MM` of the holder's line.

use super::{adopted, edit, jsonc};
use crate::machine::Machine;
use serde_json::{json, Value};

const SECTION: &str = "creator5_toolchanger";
/// the emulator's HOLDER_TOUCH_MM, HOLDER_ALIGN_MM; the belt's give in X (the template's frame_give)
const TOUCH_MM: f64 = 0.3;
const ALIGN_MM: f64 = 1.0;
const GIVE_MM: f64 = 0.5;

fn round(v: f64) -> f64 {
    (v * 1000.0).round() / 1000.0
}

/// What a holder the firmware believes `dx`, `dy` off (its figure less where the holder is) does at a pickup;
/// empty: nothing.
pub fn verdict(dx: f64, dy: f64) -> String {
    let mut out = Vec::new();
    if dx > GIVE_MM {
        out.push("too far in X: the carriage hits the tool early, the belt stretches, then the motor skips steps");
    } else if dx < -TOUCH_MM {
        out.push("short in X: the grab switch won't close");
    }
    if dy.abs() > ALIGN_MM {
        out.push("off in Y: the lock misses the tool");
    }
    out.join("; ")
}

/// Each holder: {"tool", "at": [x, y] (hardware), "line" (of the file), "believed": [x, y] or null, "from" (where the
/// firmware's figure is: "printer.cfg", "the printer's saved calibration", or why there is none), "off": [dx, dy],
/// "will": what a pickup does (empty: nothing)}. None: not a printer with the Creator 5's holders.
pub fn table(m: &Machine) -> Option<Value> {
    if !adopted(&m.dir) {
        return None;
    }
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).ok()?;
    let doc = jsonc::parse(&text).ok()?;
    let changer = &doc.value["mechanics"]["changer"];
    if changer["model"] != "carriage-lock" {
        return None;
    }
    let file = m.dir.join("cfg-now").join("printer.cfg");
    let cfg = file.is_file().then(|| crate::cfg::read(&file));
    let section = cfg.as_ref().and_then(|c| c.get(SECTION));
    let saved = cfg.as_ref().and_then(|c| c.get(crate::cfg::CALIBRATION_FROM));
    let rows: Vec<Value> = changer["docks"]
        .as_array()
        .into_iter()
        .flatten()
        .enumerate()
        .map(|(i, d)| {
            let tool = d["tool"].as_u64().unwrap_or(i as u64);
            let at = [d["at"][0].as_f64().unwrap_or(0.0), d["at"][1].as_f64().unwrap_or(0.0)];
            let keys = [format!("t{tool}_dock_x"), format!("t{tool}_dock_y")];
            let num = |k: &str| section.and_then(|s| s.get(k)).and_then(|v| v.trim().parse::<f64>().ok());
            let mut row = json!({"tool": tool, "at": at, "line": doc.line(&format!("mechanics.changer.docks[{i}].at"))});
            match (num(&keys[0]), num(&keys[1])) {
                (Some(bx), Some(by)) => {
                    let (dx, dy) = (round(bx - at[0]), round(by - at[1]));
                    row["believed"] = json!([round(bx), round(by)]);
                    row["from"] = json!(if keys.iter().any(|k| saved.is_some_and(|s| s.get(k).is_some())) {
                        format!("saved calibration, {}, as of the last start", crate::cfg::CALIBRATION_ON_PRINTER)
                    } else {
                        format!("printer.cfg [{SECTION}]")
                    });
                    row["off"] = json!([dx, dy]);
                    row["will"] = json!(verdict(dx, dy));
                }
                _ => {
                    row["believed"] = Value::Null;
                    row["from"] = json!(match &cfg {
                        None => "unknown: the printer hasn't been started yet".to_string(),
                        Some(_) => format!("unknown: printer.cfg has no [{SECTION}] {}/{}", keys[0], keys[1]),
                    });
                }
            }
            row
        })
        .collect();
    Some(Value::Array(rows))
}

/// `hw ID`'s lines for the holders.
pub fn lines(m: &Machine) -> Vec<String> {
    let Some(rows) = table(m) else { return Vec::new() };
    rows.as_array()
        .into_iter()
        .flatten()
        .map(|r| {
            let at = format!("X {} Y {}", r["at"][0], r["at"][1]);
            match r["believed"].as_array() {
                Some(b) => {
                    let off = &r["off"];
                    let same = off[0].as_f64() == Some(0.0) && off[1].as_f64() == Some(0.0);
                    format!(
                        "holder T{}: at {at}; the firmware thinks X {} Y {} ({}){}",
                        r["tool"],
                        b[0],
                        b[1],
                        r["from"].as_str().unwrap_or(""),
                        if same {
                            String::new()
                        } else {
                            format!(
                                " - off by {} mm in X, {} mm in Y{}",
                                off[0],
                                off[1],
                                r["will"].as_str().filter(|w| !w.is_empty()).map(|w| format!(": {w}")).unwrap_or_default()
                            )
                        }
                    )
                }
                None => format!("holder T{}: at {at}; firmware position {}", r["tool"], r["from"].as_str().unwrap_or("")),
            }
        })
        .collect()
}

/// `hw ID holder N X Y`: holder N is somewhere else now (a bracket replaced or bumped). The firmware is not told:
/// it goes on to where it believes the holder is until its holder calibration finds it.
pub fn set(m: &Machine, n: usize, x: f64, y: f64) -> anyhow::Result<Vec<String>> {
    if !x.is_finite() || !y.is_finite() {
        anyhow::bail!("hw ID holder N X Y: X and Y are numbers, mm");
    }
    let text = edit::file(m)?;
    let doc = jsonc::parse(&text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))?;
    let docks =
        doc.value["mechanics"]["changer"]["docks"].as_array().filter(|_| doc.value["mechanics"]["changer"]["model"] == "carriage-lock");
    let Some(docks) = docks else { anyhow::bail!("this printer has no Creator 5 tool holders (mechanics.changer)") };
    let i = docks
        .iter()
        .enumerate()
        .position(|(i, d)| d["tool"].as_u64().unwrap_or(i as u64) == n as u64)
        .ok_or_else(|| anyhow::anyhow!("no holder T{n}: there are {}", docks.len()))?;
    let path = format!("mechanics.changer.docks[{i}].at");
    let was = jsonc::at(&doc.value, &path).clone();
    let new = json!([round(x), round(y)]);
    let changed = jsonc::set(&text, &path, &new).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
    let said = vec![format!(
        "holder T{n} moved to X {} Y {} (was {}). The firmware isn't told: it keeps using its old position until its holder calibration runs",
        new[0],
        new[1],
        jsonc::compact(&was)
    )];
    edit::write(m, &text, &changed, said)
}

#[cfg(test)]
mod tests {
    #[test]
    fn what_a_holder_believed_elsewhere_does() {
        use super::verdict;
        assert_eq!(verdict(0.0, 0.0), "");
        assert_eq!(verdict(0.4, -0.9), "");
        assert!(verdict(1.5, 0.0).starts_with("too far in X"));
        assert!(verdict(-2.0, 0.0).starts_with("short in X"));
        assert_eq!(verdict(0.0, 1.5), "off in Y: the lock misses the tool");
    }
}
