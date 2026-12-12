//! Hardware fitted to a printer that its stock firmware does not know, as data
//! (mods.json, the seed of the printer-mods framework of ~/scribbler-work/src/k1-cfs-kit-simpleaf.md
//! 7.2 - same file name and fields; the existing pin mods of mods.rs are to move into it): what the simulated machine gets (a tool head's sensors, a cutter lever,
//! regions of the frame), which devices the board's emulator gets (a USB serial adapter with an
//! RS-485 line behind it), and the filament boxes on that line. The principle: the machine is
//! what was fitted, not what printer.cfg says - SimpleAF and AFC write their own configuration.
//!
//! So far one: the K1 Series CFS Upgrade Kit (`k1-cfs-kit`), fitted by the setting `cfs_kit=on`
//! on the K1 family. With it the printer can have boxes (`cfs=1..4`, `cfs_slots`,
//! `cfs_emulation=model|firmware`), as the Hi and the K2 do, on the kit's CH340 cable.
//! The shape is that of the printer-mods design (~/scribbler-work/src/k1-cfs-kit-simpleaf.md 7.2),
//! so that the future mods framework can take this file over.

use serde_json::{json, Value};

pub fn all() -> Value {
    serde_json::from_str(include_str!("mods.json")).expect("mods.json")
}

fn by_setting(key: &str) -> Option<Value> {
    all().as_array()?.iter().find(|m| m["fit_setting"] == key).cloned()
}

/// A setting that fits one of these mods ("cfs_kit").
pub fn is_setting(key: &str) -> bool {
    by_setting(key).is_some()
}

fn applies(m: &Value, model: &Value) -> bool {
    m["applies"]["models"].as_array().is_some_and(|l| l.iter().any(|id| *id == model["id"]))
}

fn on(v: &Value) -> bool {
    matches!(v, Value::Bool(true)) || matches!(v.as_str(), Some("on" | "true" | "yes" | "1"))
}

/// The K1 CFS kit is for this model (the K1 family).
pub fn applies_to(model: &Value) -> bool {
    all().as_array().into_iter().flatten().any(|m| m["fit_setting"] == "cfs_kit" && applies(m, model))
}

/// Whether a setting of this module's may be given this value: an error says what it wants.
pub fn check_setting(model: &Value, key: &str, value: &Value) -> Result<(), String> {
    let m = by_setting(key).ok_or_else(|| format!("{key}: not a fitted part"))?;
    if !applies(&m, model) {
        return Err(format!(
            "{key}: the {} fits only {}",
            m["name"].as_str().unwrap_or(""),
            m["applies"]["models"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join(", ")
        ));
    }
    if model["cfs"].is_object() {
        return Err(format!("{key}: this printer's firmware has boxes of its own"));
    }
    if matches!(value, Value::Bool(_)) || matches!(value.as_str(), Some("on" | "off" | "true" | "false" | "yes" | "no")) {
        Ok(())
    } else {
        Err(format!("{key}: on or off"))
    }
}

/// The mods the printer's settings fit, each with its per-model values merged in.
pub fn fitted(model: &Value, settings: &Value) -> Vec<Value> {
    let mut out = Vec::new();
    for m in all().as_array().into_iter().flatten() {
        let key = m["fit_setting"].as_str().unwrap_or("");
        // (a model whose firmware has boxes of its own takes no kit; one the kit gave "cfs" to is still this kit's)
        if !applies(m, model) || !on(&settings[key]) || (model["cfs"].is_object() && model["cfs"]["fitted"].is_null()) {
            continue;
        }
        let mut m = m.clone();
        if let Some(over) = m["per_model"][model["id"].as_str().unwrap_or("")].as_object().cloned() {
            for (k, v) in over {
                if let (Some(base), Some(v)) = (m[&k].as_object_mut(), v.as_object()) {
                    for (k2, v2) in v {
                        base.insert(k2.clone(), v2.clone());
                    }
                } else {
                    m[&k] = v;
                }
            }
        }
        out.push(m);
    }
    out
}

/// The K1 CFS kit, if the settings fit it (`cfs_kit=on`), with what is known of its figures on this model ("said").
pub fn cfs_kit(model: &Value, settings: &Value) -> Option<Value> {
    let mut k = fitted(model, settings).into_iter().find(|m| m["id"] == "k1-cfs-kit")?;
    if let Some(v) = k["values"][model["id"].as_str().unwrap_or("")].as_str().map(str::to_string) {
        k["said"] = json!(v);
    }
    Some(k)
}

/// The K1 CFS kit as fitted to a printer: the parts of its hardware file where it has them (a printer on its
/// file, phase 6: `hw ID add-kit`), else its settings (`cfs_kit=on`, as before).
pub fn kit_of(m: &crate::machine::Machine) -> Option<Value> {
    match crate::hw::netlist::kit::of_printer(&m.dir) {
        Some(f) => f.kit,
        None => cfs_kit(&m.base_model(), &m.meta["settings"]),
    }
}

/// The printer's model as the fitted mods make it: with the kit, a model that can have boxes
/// ("cfs", as the Hi's and the K2's models have it) - so cfs.rs and units.rs serve it as they
/// serve those.
pub fn model_with(model: Value, settings: &Value) -> Value {
    let k = cfs_kit(&model, settings);
    model_with_kit(model, k.as_ref())
}

/// `model_with`, the kit given.
pub fn model_with_kit(mut model: Value, kit: Option<&Value>) -> Value {
    if let Some(k) = kit {
        // (the boxes of its RS-485 bus: the units' kind, version, tube, self-start)
        if let Some(u) =
            k["buses"].as_array().into_iter().flatten().find(|b| b["kind"] == "rs485" && b["units"]["kind"] == "cfs0").map(|b| &b["units"])
        {
            model["cfs"] = json!({"version": u["version"], "tube": u["tube"], "self_start_s": u["self_start_s"], "fitted": k["id"]});
        }
    }
    model
}

/// A pin of a chip in the description's form ("1:PA10"), by the chip's name in its "mcus".
fn pin(d: &Value, chip: &str, pin: &str) -> Option<String> {
    let mcus = d["mcus"].as_array()?;
    let n = mcus.iter().position(|m| m["name"] == chip || m["name"].as_str().map(|n| format!("{n}_mcu")) == Some(chip.to_string()))?;
    Some(format!("{n}:{pin}"))
}

/// The simulated machine's description with the fitted mods' parts: the kit's head sensor among
/// the switches that hold their pin low with filament ("held_low"), the cutter's switch, the lever
/// and the regions ("kit": printer_boards.c kit_update()). Returns what was not established, for
/// the guesses.
pub fn describe(d: &mut Value, model: &Value, settings: &Value) -> Vec<String> {
    cfs_kit(model, settings).map(|k| describe_kit(d, &k)).unwrap_or_default()
}

/// `describe`, the kit given.
pub fn describe_kit(d: &mut Value, k: &Value) -> Vec<String> {
    let mut guesses = Vec::new();
    let head = &k["head"];
    if let Some(p) = pin(d, head["sensor"]["chip"].as_str().unwrap_or(""), head["sensor"]["pin"].as_str().unwrap_or("")) {
        if !d["held_low"].is_object() {
            d["held_low"] = json!({});
        }
        let low = d["held_low"].as_object_mut().unwrap();
        if !low.values().any(|v| *v == p) {
            let free = (0..4).find(|i| !low.contains_key(&i.to_string()));
            if let Some(i) = free {
                low.insert(i.to_string(), json!(p));
            }
        }
    }
    let c = &head["cutter"];
    if let Some(p) = pin(d, c["switch"]["chip"].as_str().unwrap_or(""), c["switch"]["pin"].as_str().unwrap_or("")) {
        d["cut_switch"] = json!(p);
        // (high while closed: low at rest)
        d["cut_switch_high"] = json!(c["switch"]["level"] == "low");
    }
    let regions: Vec<Value> = head["regions"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|r| {
            json!({
        "name": r["name"], "x0": r["x"][0], "x1": r["x"][1], "y_from": r["y_from"],
        "min_z": r["min_z"].as_f64().unwrap_or(0.0), "side": r["enter"] == "y"})
        })
        .collect();
    if c.is_object() || !regions.is_empty() {
        let lever = if c.is_object() {
            let mut l = json!({"x0": c["x"][0], "x1": c["x"][1], "touch": c["touch"], "home": c["home"], "end": c["end"]});
            // (struck along another way than the K1 kit's +Y: x0 and x1 are its window across that axis)
            let along = format!("{}{}", c["dir"].as_str().unwrap_or("+"), c["axis"].as_str().unwrap_or("y"));
            if along != "+y" {
                l["along"] = json!(along);
            }
            l
        } else {
            // (no lever: none the head can strike)
            json!({"x0": 0, "x1": 0, "touch": 1e9, "home": 1e9, "end": 0})
        };
        d["kit"] = json!({"id": k["id"], "lever": lever, "regions": regions});
    }
    if let Some(v) = k["said"].as_str() {
        guesses.push(format!("the {}'s lever, switch, chute and wiper: {v}", k["name"].as_str().unwrap_or("")));
    }
    guesses
}

/// What the machine shares with the boxes (the description's "box", as cfg::box_coupling makes it
/// from Creality's [box]): which of "held_low" the boxes' filament arrives in - the kit's head
/// sensor - and the cutter's switch.
pub fn box_coupling(d: &Value, model: &Value, settings: &Value) -> Option<Value> {
    box_coupling_kit(d, &cfs_kit(model, settings)?)
}

/// `box_coupling`, the kit given.
pub fn box_coupling_kit(d: &Value, k: &Value) -> Option<Value> {
    let head = &k["head"];
    let sensor = pin(d, head["sensor"]["chip"].as_str()?, head["sensor"]["pin"].as_str()?)?;
    let index = d["held_low"].as_object()?.iter().find(|(_, v)| **v == sensor).and_then(|(i, _)| i.parse::<u64>().ok())?;
    let switch = pin(d, head["cutter"]["switch"]["chip"].as_str()?, head["cutter"]["switch"]["pin"].as_str()?);
    Some(json!({"filament": index, "cut_switch": switch}))
}

/// A firmware package unpacked in the cache whose usr/share/klipper/fw/`dir` has a program for
/// `hardware` (the kit's boxes run the box program of a Hi's or a K2's package - the K1's has
/// none): its root. The Hi's and the K2's packages first, then any other.
pub fn program_root(dir: &str, hardware: &str) -> Option<std::path::PathBuf> {
    let mut roots: Vec<std::path::PathBuf> = std::fs::read_dir(crate::paths::cache())
        .ok()?
        .filter_map(|e| e.ok().map(|e| e.path().join("root")))
        .filter(|r| crate::units::program_in(&r.join("usr/share/klipper/fw").join(dir), hardware).is_some())
        .collect();
    let rank = |r: &std::path::PathBuf| {
        let n = r.to_string_lossy();
        if n.contains("CR4NU200360C20") {
            0
        } else if n.contains("F021") {
            1
        } else {
            2
        }
    };
    roots.sort_by_key(|r| (rank(r), r.clone()));
    roots.into_iter().next()
}

/// The board's machine options for the fitted devices: the kit's CH340 on the X2000E's USB.
pub fn machine_options(model: &Value, settings: &Value) -> String {
    cfs_kit(model, settings).map(|k| machine_options_kit(&k)).unwrap_or_default()
}

/// `machine_options`, the kit given.
pub fn machine_options_kit(k: &Value) -> String {
    if k["devices"].as_array().into_iter().flatten().any(|d| d["bus"] == "usb-host" && d["type"] == "ch341") {
        ",cfs-usb=ch341".into()
    } else {
        String::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn desc() -> Value {
        json!({"mcus": [{"name": "mcu"}, {"name": "nozzle"}, {"name": "bed"}], "held_low": {"0": "0:PC15"}})
    }

    #[test]
    fn the_k1_kit() {
        let k1c = json!({"id": "k1c"});
        let k1max = json!({"id": "k1-max"});
        let on = json!({"cfs_kit": "on"});
        assert!(check_setting(&k1c, "cfs_kit", &json!("on")).is_ok());
        assert!(check_setting(&json!({"id": "hi"}), "cfs_kit", &json!("on")).is_err());
        assert!(check_setting(&json!({"id": "k1", "cfs": {"version": "x"}}), "cfs_kit", &json!("on")).is_err());
        assert!(cfs_kit(&k1c, &json!({})).is_none());
        assert_eq!(model_with(k1c.clone(), &on)["cfs"]["version"], "cfs0_050_G30-cfs0_000_152");
        assert!(crate::cfs::supported(&model_with(k1c.clone(), &on)));
        assert!(!crate::cfs::kit(&model_with(k1c.clone(), &on)));
        let boxes = crate::cfs::description(&model_with(k1c.clone(), &on), &json!({"cfs_kit": "on", "cfs": 1})).unwrap();
        assert!(boxes.contains("\nselfstart 5\n") && boxes.contains("\ntube 1500\n"));

        let mut d = desc();
        let g = describe(&mut d, &k1c, &on);
        assert_eq!(d["held_low"], json!({"0": "0:PC15", "1": "1:PA10"}));
        assert_eq!(d["cut_switch"], "1:PA8");
        assert_eq!(d["kit"]["lever"], json!({"x0": 36, "x1": 48, "touch": 218.5, "home": 224.0, "end": 225.6}));
        assert_eq!(d["kit"]["regions"][1]["name"], "chute");
        assert!(g[0].contains("ASSUMED"));
        assert_eq!(box_coupling(&d, &k1c, &on), Some(json!({"filament": 1, "cut_switch": "1:PA8"})));
        // the sensor already there (the stock K1C's filament_sensor_2): not twice
        let mut d2 = json!({"mcus": [{"name": "mcu"}, {"name": "nozzle"}], "held_low": {"0": "0:PC15", "1": "1:PA10"}});
        describe(&mut d2, &k1c, &on);
        assert_eq!(d2["held_low"].as_object().unwrap().len(), 2);

        // with the model as the kit makes it (Machine::model()), still fitted
        assert!(cfs_kit(&model_with(k1c.clone(), &on), &on).is_some());
        let mut d = desc();
        describe(&mut d, &k1max, &on);
        assert_eq!(d["kit"]["lever"]["home"], 306);
        assert_eq!(d["kit"]["regions"][1]["x0"], 179);
        assert_eq!(machine_options(&k1max, &on), ",cfs-usb=ch341");
        assert_eq!(machine_options(&k1max, &json!({})), "");
    }
}
