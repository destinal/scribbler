//! Kits (hw-netlist-design.md 4.2, phase 6): a few parts designed to work together, with their default
//! wiring and the alternatives allowed, in the library (`parts/kits/<maker>/<kit>.json`). Adding a kit
//! (`scribbler hw ID add-kit KIT`) COPIES its parts into the machine as ordinary parts - each tagged
//! `"kit"` for information only, each then changed or removed like any other. The same parts added one
//! by one make the same machine.
//!
//! The first kit is the K1 Series CFS Upgrade Kit, which before phase 6 was a setting (`cfs_kit=on`)
//! with its figures in `mods.json`. Its parts are lowered after the rest of the machine - a lever
//! the head strikes, its switch, regions of the frame, a USB cable with an RS-485 line and the CFS
//! boxes on it - into what `hardware_mods` wrote for the setting (`description`), so that a printer
//! moves from the setting to the parts byte for byte.

use super::{edit, jsonc, read_text, Defs, Machine};
use crate::hw::library;
use serde_json::{json, Map, Value};
use std::path::Path;

/// The rules of the parts lowered here, after the rest of the machine.
pub(super) const KIT_RULES: &[&str] = &["struck-lever", "region", "usb-adapter", "unit"];

/// What a printer's hardware file fits it with, of what `hardware_mods` and the settings had before.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Fitted {
    /// the K1 CFS kit's description (the shape of a `mods.json` entry), where the file has its lever,
    /// a region of the frame or its cable
    pub kit: Option<Value>,
    /// CFS boxes on the cable's RS-485 line (the settings' `cfs`)
    pub boxes: usize,
    /// how the boxes run: "model" or "firmware" (the settings' `cfs_emulation`)
    pub emulation: &'static str,
}

/// The kit's description of a machine: None where it has none of the kit's parts.
pub fn description(m: &Machine) -> Option<Value> {
    let lever = m.parts.iter().find(|p| p.rule == "struck-lever");
    let regions: Vec<&super::Part> = m.parts.iter().filter(|p| p.rule == "region").collect();
    let cable = m.parts.iter().find(|p| p.rule == "usb-adapter");
    if lever.is_none() && regions.is_empty() && cable.is_none() {
        return None;
    }
    let pin_of = |p: &super::Part, signal: &str| p.signals.get(signal).map(|pin| json!({"chip": m.chips[pin.chip].id, "pin": pin.pin}));
    let mut head = Map::new();
    // the filament switch the boxes' filament arrives at ("feeds_from" the cable or a box on it)
    if let Some(s) = m.parts.iter().find(|p| p.rule == "filament-switch" && p.raw["feeds_from"].is_string()) {
        if let Some(pin) = pin_of(s, "signal") {
            head.insert("sensor".into(), pin);
        }
    }
    let par = |p: &super::Part, k: &str| p.params.get(k).cloned().unwrap_or(Value::Null);
    let mut said = None;
    let mut name = "K1 Series CFS Upgrade Kit".to_string();
    if let Some(l) = lever {
        // struck along +y (the K1 kit's), -y, +x or -x; its window across that axis
        let along = par(l, "struck_along").as_str().unwrap_or("+y").to_string();
        let (dir, axis) = along.split_at(1);
        let window = if axis == "x" { par(l, "y") } else { par(l, "x") };
        let mut c = json!({"axis": axis, "dir": dir, "x": window, "touch": par(l, "touch"), "home": par(l, "home"), "end": par(l, "end")});
        if let Some(sw) = m.parts.iter().find(|p| p.rule == "cut-switch") {
            if let Some(mut pin) = pin_of(sw, "signal") {
                pin["closed_at"] = json!("home");
                pin["level"] = json!(if par(sw, "rest") == "high" { "low" } else { "high" });
                c["switch"] = pin;
            }
        }
        head.insert("cutter".into(), c);
        said = l.raw["note"].as_str().map(str::to_string);
        if let Some(n) = library::device(&l.is).and_then(|t| t["netlist"]["kit_name"].as_str()) {
            name = n.to_string();
        }
    }
    let regions: Vec<Value> = regions
        .iter()
        .map(|r| {
            let mut v = Map::new();
            v.insert("name".into(), par(r, "name").as_str().map(|n| json!(n)).unwrap_or_else(|| json!(r.id.replace('_', " "))));
            v.insert("x".into(), par(r, "x"));
            v.insert("y_from".into(), par(r, "y_from"));
            if par(r, "min_z").as_f64().is_some_and(|z| z != 0.0) {
                v.insert("min_z".into(), par(r, "min_z"));
            }
            if par(r, "enter") == "y" {
                v.insert("enter".into(), json!("y"));
            }
            Value::Object(v)
        })
        .collect();
    if !regions.is_empty() {
        head.insert("regions".into(), Value::Array(regions));
    }
    // a lever of another kit (OpenAMS's), or one alone on a printer with nothing else of the K1 kit: not the K1 kit
    let lever_kit = lever.and_then(|l| l.raw["kit"].as_str()).filter(|k| *k != "creality/k1-cfs-kit");
    let alone = lever.is_some_and(|l| l.raw["kit"].is_null())
        && cable.is_none()
        && !head.contains_key("regions")
        && !m.parts.iter().any(|p| p.rule == "cut-switch");
    let id = match (lever_kit, alone) {
        (Some(other), _) => {
            name = library::get("kits", other).and_then(|k| k["name"].as_str()).unwrap_or(other).to_string();
            other.rsplit('/').next().unwrap_or(other).to_string()
        }
        (None, true) => {
            name = "Cutter lever".to_string();
            "cutter-lever".to_string()
        }
        _ => "k1-cfs-kit".to_string(),
    };
    let mut k = json!({"id": id, "name": name, "head": head});
    if let Some(c) = cable {
        k["devices"] = json!([{"bus": "usb-host", "type": if par(c, "chip") == "ch340" { "ch341" } else { "?" }, "port": c.raw["on"]}]);
        // the boxes' figures: the first box's (a box type's own where none is plugged in)
        let first = m.parts.iter().find(|p| p.rule == "unit" && p.on_part.as_ref().is_some_and(|(o, _)| *o == c.id));
        let decl =
            |k: &str| library::device("unit/creality-cfs").map(|t| t["netlist"]["params"][k]["default"].clone()).unwrap_or(Value::Null);
        let fig = |k: &str| first.map(|u| par(u, k)).unwrap_or_else(|| decl(k));
        k["buses"] = json!([{"id": "cfs", "kind": "rs485", "baud": par(c, "baud"),
                             "units": {"kind": "cfs0", "version": fig("version"), "tube": fig("tube"), "self_start_s": fig("self_start_s")}}]);
    }
    if let Some(s) = said {
        k["said"] = json!(s);
    }
    Some(k)
}

/// What a machine fits: the kit, the boxes on its cable and how they run.
pub fn fitted_in(m: &Machine) -> Fitted {
    let kit = description(m);
    let cable = m.parts.iter().find(|p| p.rule == "usb-adapter");
    let boxes: Vec<&super::Part> =
        m.parts.iter().filter(|p| p.rule == "unit" && p.on_part.as_ref().is_some_and(|(o, _)| cable.is_some_and(|c| c.id == *o))).collect();
    let emulation = if boxes.first().is_some_and(|b| b.raw["run"] == "emulated") { "firmware" } else { "model" };
    Fitted { kit, boxes: boxes.len(), emulation }
}

/// What a printer's hardware file fits it with - None where it is not on its file or has none of the
/// kit's parts (then its settings say, as before). Cheap where the file names none of them.
pub fn of_printer(dir: &Path) -> Option<Fitted> {
    if !super::adopted(dir) {
        return None;
    }
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok()?;
    if !["filament/struck-lever", "frame/region", "adapter/usb-rs485"].iter().any(|t| text.contains(t)) {
        return None;
    }
    let (m, _) = read_text(&text, &super::defs_of(dir)).ok()?;
    let f = fitted_in(&m);
    // (every kit part disabled: as none)
    (f.kit.is_some()
        || m.disabled.values().any(|p| p["is"].as_str().is_some_and(|t| t.contains("struck-lever") || t.contains("usb-rs485"))))
    .then_some(f)
}

/// The settings a printer on its hardware file does not keep: the file's parts say them.
pub const SETTINGS: [&str; 3] = ["cfs_kit", "cfs", "cfs_emulation"];

/// `settings_over` with what a machine fits.
pub fn settings_of(f: &Fitted, s: &mut Value) {
    if !s.is_object() {
        *s = json!({});
    }
    let o = s.as_object_mut().unwrap();
    for k in SETTINGS {
        o.remove(k);
    }
    if f.kit.as_ref().is_some_and(|k| k["id"] == "k1-cfs-kit") {
        o.insert("cfs_kit".into(), json!("on"));
        o.insert("cfs".into(), json!(f.boxes));
        if f.boxes > 0 && f.emulation != "model" {
            o.insert("cfs_emulation".into(), json!(f.emulation));
        }
    }
}

/// A printer's hardware file text with the K1 CFS kit its settings fit (`cfs_kit=on`, `cfs=N`,
/// `cfs_emulation=`) added as parts: None where its settings fit none.
pub fn from_settings(m: &crate::machine::Machine, text: &str) -> anyhow::Result<Option<(String, Vec<String>)>> {
    let s = &m.meta["settings"];
    if crate::hardware_mods::cfs_kit(&m.base_model(), s).is_none() {
        return Ok(None);
    }
    let boxes = crate::cfs::count(&crate::hardware_mods::model_with(m.base_model(), s), s);
    let (mut t, said) = apply(text, "creality/k1-cfs-kit", &Defs::library(), &[("boxes".to_string(), boxes.to_string())])?;
    if s["cfs_emulation"] == "firmware" {
        let doc = jsonc::parse(&t).map_err(|e| anyhow::anyhow!(e.what))?;
        for (id, p) in doc.value["parts"].as_object().into_iter().flatten() {
            if p["is"] == "unit/creality-cfs" {
                t = jsonc::set(&t, &format!("parts.{id}.run"), &json!("emulated")).map_err(|e| anyhow::anyhow!(e))?;
            }
        }
    }
    Ok(Some((t, said)))
}

/// At a start of a printer on its hardware file whose settings still fit the K1 CFS kit (`cfs_kit=on`, from before
/// kits were parts): the kit into the file as parts and the settings out of machine.json - ONLY where the printer.json
/// the start has just written is then made byte for byte the same. Else it stays as it is, and is said.
pub fn move_in(m: &mut crate::machine::Machine) -> Vec<String> {
    let Ok(text) = std::fs::read_to_string(m.dir.join(crate::hw::FILE)) else { return Vec::new() };
    if of_printer(&m.dir).is_some() {
        return Vec::new();
    }
    let with = match from_settings(m, &text) {
        Ok(Some((with, _))) => with,
        Ok(None) => return Vec::new(),
        Err(e) => {
            return vec![format!(
                "hardware: the K1 Series CFS Upgrade Kit stays a setting (cfs_kit=on): it could not be made parts of the file ({e:#})"
            )]
        }
    };
    let now = m.dir.join("cfg-now").join("printer.cfg");
    let has = std::fs::read(m.dir.join("printer.json")).unwrap_or_default();
    let made = match super::adopt::candidate_made(m, with.clone(), super::defs_of(&m.dir), &now) {
        Ok(made) => made,
        Err(e) => return vec![format!("hardware: the K1 Series CFS Upgrade Kit stays a setting (cfs_kit=on): {e:#}")],
    };
    if serde_json::to_vec_pretty(&made).ok().as_deref() != Some(&has[..]) {
        let words =
            serde_json::from_slice::<Value>(&has).map(|h| super::adopt::differences(&h, &made, ("now", "as parts"))).unwrap_or_default();
        return vec![format!(
            "hardware: the K1 Series CFS Upgrade Kit stays a setting (cfs_kit=on): as parts it would differ in {} place(s) ({})",
            words.len(),
            words.first().cloned().unwrap_or_default()
        )];
    }
    if let Err(e) = super::run::save(&m.dir, &with) {
        return vec![format!("hardware: the K1 Series CFS Upgrade Kit stays a setting: the file could not be written ({e})")];
    }
    let was: Vec<String> =
        SETTINGS.iter().filter_map(|k| m.meta["settings"].get(*k).map(|v| format!("{k}={}", jsonc::compact(v)))).collect();
    if let Some(o) = m.meta["settings"].as_object_mut() {
        o.retain(|k, _| !SETTINGS.contains(&k.as_str()));
    }
    let _ = m.save();
    vec![format!("hardware: the K1 Series CFS Upgrade Kit is now parts of {} (it was the settings {}) - the same machine, byte for byte; `scribbler hw {} undo` puts the file back (then `set {} cfs_kit=on`)",
                 crate::hw::FILE, was.join(" "), m.id, m.id)]
}

/// The settings everything reads, with what the hardware file owns of them: the kit (`cfs_kit`), its boxes
/// (`cfs`) and how they run (`cfs_emulation`). Where the file has none of the kit's parts, as they are.
pub fn settings_over(dir: &Path, s: &mut Value) {
    if let Some(f) = of_printer(dir) {
        settings_of(&f, s);
    }
}

/// The kits of the library: (id, file).
pub fn all() -> Vec<(String, &'static Value)> {
    library::list("kits")
}

fn kit(id: &str) -> anyhow::Result<&'static Value> {
    library::get("kits", id).ok_or_else(|| {
        let ids: Vec<String> = all().into_iter().map(|(id, _)| id).collect();
        anyhow::anyhow!("no kit \"{id}\" in the library{} (kits: {})", super::meant(id, ids.iter()), ids.join(", "))
    })
}

/// The models a hardware file is the machine of (its template's "fits"; a file drafted from a printer.cfg: the model
/// it was drafted for).
fn models_of(file: &Value) -> Vec<String> {
    let from = file["from"].as_str().unwrap_or("");
    let mut models: Vec<String> = library::get("printers", from)
        .map(|t| t["fits"].as_array().into_iter().flatten().filter_map(|f| f["model"].as_str().map(str::to_string)).collect())
        .unwrap_or_default();
    if let Some(m) = file["draft"]["model"].as_str().filter(|_| models.is_empty()) {
        models.push(m.to_string());
    }
    models
}

/// A reference of the kit's ("toolhead.FILAMENT", "cfs_cable.RS485") in the machine's words: roles to boards, the
/// kit's part names with the prefix.
fn resolved(text: &str, roles: &Map<String, Value>, names: &Map<String, Value>) -> String {
    let (first, rest) = text.split_once('.').unwrap_or((text, ""));
    let first = roles.get(first).or_else(|| names.get(first)).and_then(Value::as_str).unwrap_or(first);
    if rest.is_empty() {
        first.to_string()
    } else {
        format!("{first}.{rest}")
    }
}

/// The text of a hardware file with a kit's parts added: (the new text, what was done). `args`: ROLE=BOARD (the
/// machine's board for a role the kit needs), as=PREFIX (the kit's part names begin with it), boxes=N, and
/// PART.KEY=VALUE for any of a part's keys or parameters (`PART.on=` chooses among its alternatives).
pub fn apply(text: &str, kit_id: &str, defs: &Defs, args: &[(String, String)]) -> anyhow::Result<(String, Vec<String>)> {
    let k = kit(kit_id)?;
    let doc = jsonc::parse(text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))?;
    let file = &doc.value;
    let mut said = Vec::new();
    // which printers it fits
    let models = models_of(file);
    let fits: Vec<String> = k["fits"].as_array().into_iter().flatten().filter_map(|f| f.as_str().map(str::to_string)).collect();
    if !models.iter().any(|m| fits.contains(m)) {
        anyhow::bail!(
            "the {} fits {} - this printer's hardware is {}",
            k["name"].as_str().unwrap_or(kit_id),
            fits.iter()
                .map(|m| crate::machine::model(m).and_then(|v| v["name"].as_str().map(str::to_string)).unwrap_or(m.clone()))
                .collect::<Vec<_>>()
                .join(", "),
            file["from"].as_str().unwrap_or("not made from a template")
        );
    }
    if let Some(tagged) = file["parts"].as_object().into_iter().flatten().find(|(_, p)| p["kit"] == json!(kit_id)).map(|(id, _)| id) {
        anyhow::bail!(
            "this printer has the {} already (part \"{tagged}\" came with it); `remove-kit {kit_id}` takes its parts out",
            k["name"].as_str().unwrap_or(kit_id)
        );
    }
    let arg = |key: &str| args.iter().find(|(k, _)| k == key).map(|(_, v)| v.clone());
    for (key, _) in args {
        let known = key == "as"
            || key == "boxes"
            || k["params"].get(key).is_some()
            || k["needs"].get(key).is_some()
            || key.split_once('.').is_some_and(|(p, _)| k["parts"].get(p).is_some());
        if !known {
            let parts: Vec<String> = k["parts"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
            anyhow::bail!(
                "\"{key}\": not a word add-kit takes for this kit (as=PREFIX, boxes=N, {}, or PART.KEY=VALUE with PART one of {})",
                k["needs"].as_object().map(|o| o.keys().map(|r| format!("{r}=BOARD")).collect::<Vec<_>>().join(", ")).unwrap_or_default(),
                parts.join(", ")
            );
        }
    }
    // the roles the kit needs: the machine's board of that kind, or the one named
    let mut roles = Map::new();
    for (role, is) in k["needs"].as_object().into_iter().flatten() {
        let board = match arg(role) {
            Some(b) => {
                if file["boards"].get(&b).is_none() {
                    anyhow::bail!("{role}={b}: this printer has no board \"{b}\"");
                }
                b
            }
            None => file["boards"].as_object().into_iter().flatten().find(|(_, b)| b["is"] == *is).map(|(id, _)| id.clone()).ok_or_else(
                || {
                    anyhow::anyhow!(
                        "the kit needs a {} as its {role}; this printer has none ({role}=BOARD names one of its boards)",
                        is.as_str().unwrap_or("?")
                    )
                },
            )?,
        };
        roles.insert(role.clone(), json!(board));
    }
    let prefix = arg("as").unwrap_or_default();
    if !prefix.is_empty() && !super::is_id(&prefix) {
        anyhow::bail!("as={prefix}: a prefix of part names is lower-case letters, digits and _");
    }
    // the parts, the repeated one as often as asked
    let mut list: Vec<(String, String, Value)> = Vec::new(); // (name in the kit, name in the machine, the part)
    for (name, p) in k["parts"].as_object().into_iter().flatten() {
        let repeats = k["params"].as_object().into_iter().flatten().find(|(_, d)| d["repeats"] == json!(name));
        // a chain (OpenAMS's AMS units): one part for each value of the list, each plugged into the one before
        if let Some((param, d)) = k["params"].as_object().into_iter().flatten().find(|(_, d)| d["chain"] == json!(name)) {
            let given = arg(param).unwrap_or_else(|| d["default"].as_str().unwrap_or("").to_string());
            let words: Vec<&str> = given.split(',').map(str::trim).filter(|w| !w.is_empty() && *w != "none").collect();
            let hi = d["range"][1].as_u64().unwrap_or(4) as usize;
            if words.len() > hi {
                anyhow::bail!("Nothing was changed: {param}= takes up to {hi} ({} were asked for)", words.len());
            }
            let stem = name.trim_end_matches(|c: char| c.is_ascii_digit());
            let mut before: Option<String> = None;
            for (i, w) in words.iter().enumerate() {
                let Some(is) = d["types"][*w].as_str() else {
                    let types: Vec<String> = d["types"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
                    anyhow::bail!("{param}=: \"{w}\"? one of {}", types.join(", "));
                };
                let mut q = p.clone();
                q["is"] = json!(is);
                if let (Some(b), Some(port)) = (&before, d["through"].as_str()) {
                    q["on"] = json!(format!("{b}.{port}"));
                }
                let made = format!("{prefix}{stem}{}", i + 1);
                before = Some(made.clone());
                list.push((name.clone(), made, q));
            }
            continue;
        }
        match repeats {
            Some((param, d)) => {
                let n: i64 = arg(param)
                    .map(|v| v.parse().map_err(|_| anyhow::anyhow!("{param}={v}: a whole number")))
                    .transpose()?
                    .unwrap_or(d["default"].as_i64().unwrap_or(1));
                let (lo, hi) = (d["range"][0].as_i64().unwrap_or(0), d["range"][1].as_i64().unwrap_or(1));
                if n < lo || n > hi {
                    anyhow::bail!("{param}={n}: {} is {lo} to {hi}", d["about"].as_str().unwrap_or(param));
                }
                let stem = name.trim_end_matches(|c: char| c.is_ascii_digit());
                for i in 1..=n {
                    let mut q = p.clone();
                    if n > 1 {
                        if let Some(l) = q["label"].as_str() {
                            q["label"] = json!(format!("{l} {i}"));
                        }
                    }
                    list.push((name.clone(), format!("{prefix}{stem}{i}"), q));
                }
            }
            None => list.push((name.clone(), format!("{prefix}{name}"), p.clone())),
        }
    }
    let names: Map<String, Value> =
        k["parts"].as_object().into_iter().flatten().map(|(n, _)| (n.clone(), json!(format!("{prefix}{n}")))).collect();
    let from = file["from"].as_str().unwrap_or("");
    let variant = &k["variants"][from];
    let mark = &k["marks"][from];
    let mut new_text = text.to_string();
    for (kname, name, mut p) in list {
        let is = p["is"].as_str().unwrap_or("").to_string();
        let takes = p.as_object_mut().and_then(|o| o.remove("takes")).is_some();
        // where it goes: roles to boards; an alternative chosen
        let mut alternatives: Vec<String> = Vec::new();
        let on = match p["on"].take() {
            Value::String(s) => Value::String(resolved(&s, &roles, &names)),
            Value::Object(o) => {
                let mut out = Map::new();
                for (signal, t) in o {
                    let chosen = match t {
                        Value::String(s) => resolved(&s, &roles, &names),
                        Value::Object(c) => {
                            alternatives = c
                                .get("or")
                                .and_then(Value::as_array)
                                .into_iter()
                                .flatten()
                                .filter_map(Value::as_str)
                                .map(|a| resolved(a, &roles, &names))
                                .collect();
                            resolved(c.get("default").and_then(Value::as_str).unwrap_or(""), &roles, &names)
                        }
                        _ => String::new(),
                    };
                    out.insert(signal, json!(chosen));
                }
                // one signal: written as the one pin, as `add` writes it
                if out.len() == 1 {
                    out.into_iter().next().map(|(_, v)| v).unwrap_or(Value::Null)
                } else {
                    Value::Object(out)
                }
            }
            other => other,
        };
        if !on.is_null() {
            p["on"] = on;
        } else if let Some(o) = p.as_object_mut() {
            o.remove("on");
        }
        if let Some(f) = p["feeds_from"].as_str().map(|f| resolved(f, &roles, &names)) {
            p["feeds_from"] = json!(f);
        }
        // the printer model's own figures, and what is known of them
        for (key, v) in variant[&kname].as_object().into_iter().flatten() {
            p["set"][key] = v.clone();
        }
        if mark["part"] == json!(kname) {
            if let Some(n) = mark["note"].as_str() {
                p["note"] = json!(n);
            }
            for g in mark["guessed"].as_array().into_iter().flatten().filter_map(Value::as_str) {
                p["marks"][g] = json!("guessed");
            }
        }
        // the values given
        for (key, v) in args.iter().filter_map(|(k, v)| k.strip_prefix(&format!("{kname}.")).map(|k| (k, v))) {
            if key == "on" && !alternatives.is_empty() && !alternatives.contains(v) && p["on"] != json!(v) {
                said.push(format!(
                    "{name}: on={v} is not one of the kit's choices ({}, {}): taken as given",
                    p["on"].as_str().unwrap_or("?"),
                    alternatives.join(", ")
                ));
            }
            let (sub, value) = edit::placed(defs, &is, key, v)?;
            match sub.split_once('.') {
                Some((group, key)) => p[group][key] = value,
                None => p[&sub] = value,
            }
        }
        // the part of the same type the machine has there already: the kit's, kept under its own name
        if takes {
            let doc = jsonc::parse(&new_text).map_err(|e| anyhow::anyhow!("{}", e.what))?;
            if let Some((have, h)) = doc.value["parts"]
                .as_object()
                .into_iter()
                .flatten()
                .find(|(_, h)| h["is"] == json!(is) && h["on"] == p["on"])
                .map(|(a, b)| (a.clone(), b.clone()))
            {
                let mut keys = Vec::new();
                for key in ["feeds_from"] {
                    if h[key].is_null() && !p[key].is_null() {
                        new_text = jsonc::set(&new_text, &format!("parts.{have}.{key}"), &p[key]).map_err(|e| anyhow::anyhow!(e))?;
                        keys.push(format!("{key}={}", jsonc::compact(&p[key])));
                    }
                }
                said.push(format!(
                    "{name}: the printer's own {have} ({is} on {}) is the kit's{}",
                    jsonc::compact(&p["on"]),
                    if keys.is_empty() { String::new() } else { format!(" - given {}", keys.join(", ")) }
                ));
                continue;
            }
        }
        if doc.value["parts"].get(&name).is_some() {
            anyhow::bail!("this printer has a part \"{name}\" already: as=PREFIX gives the kit's parts other names");
        }
        p["kit"] = json!(kit_id);
        // (the part's keys in the order a person writes them)
        let order = ["is", "on", "drives", "senses", "feeds_from", "mount", "run", "cfg", "label", "kit", "set", "marks", "note"];
        let mut o: Vec<(String, Value)> = p.as_object().cloned().unwrap_or_default().into_iter().collect();
        o.sort_by_key(|(k, _)| order.iter().position(|x| x == k).unwrap_or(order.len()));
        let part = Value::Object(o.into_iter().collect());
        new_text = jsonc::add_member(&new_text, &format!("parts.{name}"), &part).map_err(|e| anyhow::anyhow!(e))?;
        let alt = if alternatives.is_empty() { String::new() } else { format!("   (or {})", alternatives.join(", ")) };
        said.push(format!("added: {name} = {is}{}{alt}", part["on"].as_str().map(|o| format!(" on {o}")).unwrap_or_default()));
    }
    // a pin the kit wants that a part of the machine has: said with the alternatives
    if let Err(e) = read_text(&new_text, defs) {
        let e = format!("{e:#}");
        if let Some(line) = e.lines().find(|l| l.contains("is already used by part")) {
            let choices: Vec<String> = k["parts"]
                .as_object()
                .into_iter()
                .flatten()
                .filter_map(|(n, p)| {
                    p["on"].as_object()?.values().find_map(|t| t["or"].as_array()).map(|a| {
                        format!(
                            "{prefix}{n}.on={}",
                            a.iter().filter_map(Value::as_str).map(|x| resolved(x, &roles, &names)).collect::<Vec<_>>().join("|")
                        )
                    })
                })
                .collect();
            anyhow::bail!(
                "NOT added - {}{}",
                line.trim(),
                if choices.is_empty() {
                    String::new()
                } else {
                    format!(". Choose another pin ({}), or remove that part first", choices.join(", "))
                }
            );
        }
    }
    Ok((new_text, said))
}

/// `hw ID add-kit KIT [ROLE=BOARD] [as=PREFIX] [boxes=N] [PART.KEY=VALUE ...] [--dry-run]`.
pub fn add_kit(m: &crate::machine::Machine, kit_id: &str, args: &[(String, String)], dry_run: bool) -> anyhow::Result<Vec<String>> {
    let old = edit::file(m)?;
    let mut said = Vec::new();
    // a board the kit plugs into whose correction (a connector the kit needs) the printer has not taken yet
    for (name, _, from, to) in super::update::pending_boards(&m.dir) {
        if kit(kit_id)?["needs"]
            .as_object()
            .into_iter()
            .flatten()
            .any(|(_, is)| jsonc::parse(&old).ok().is_some_and(|d| d.value["boards"][&name]["is"] == *is))
        {
            if dry_run {
                said.push(format!("(would first take the library's correction of board {name}, rev {from} -> {to})"));
            } else {
                said.push(super::update::take_now(&m.dir, &name)?);
            }
        }
    }
    // OpenAMS's: only on a printer it can go on, one bridge, up to four AMS
    if kit_id == crate::openams::KIT {
        crate::openams::before_kit(m, args)?;
    }
    let base = if dry_run { old.clone() } else { edit::file(m)? };
    let defs = super::defs_of(&m.dir);
    let (text, mut lines) = apply(&base, kit_id, &defs, args)?;
    // (each AMS its serial number, from the printer and its name)
    let text = crate::openams::with_serials(&m.id, &text, &defs)?;
    said.append(&mut lines);
    if dry_run {
        super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &text).map_err(|e| anyhow::anyhow!("would NOT be added - {e:#}"))?;
        said.push("dry run: nothing written".to_string());
        return Ok(said);
    }
    let mut said = edit::write(m, &base, &text, said)?;
    if kit_id == crate::openams::KIT {
        said.extend(crate::openams::after_add(m, true));
    }
    Ok(said)
}

/// The kits a printer on its hardware file can take, for the Hardware page's Add: [{id, name, about, fits (this
/// printer's model is one of them), fitted (its parts are in the file), params}].
pub fn offered(m: &crate::machine::Machine) -> Vec<Value> {
    let text = edit::file(m).unwrap_or_default();
    let doc = jsonc::parse(&text).map(|d| d.value).unwrap_or(Value::Null);
    let models = models_of(&doc);
    all()
        .into_iter()
        .map(|(id, k)| {
            let fits = k["fits"].as_array().into_iter().flatten().filter_map(Value::as_str).any(|f| models.iter().any(|m| m == f));
            let fitted = doc["parts"].as_object().into_iter().flatten().any(|(_, p)| p["kit"] == id.as_str());
            json!({"id": id, "name": k["name"], "about": k["about"], "fits": fits, "fitted": fitted, "params": k["params"]})
        })
        .collect()
}

/// What adding a kit would put into the file, without writing it (the Add sheet's last step): {"parts": [{name, is,
/// type_name, label, on (where it goes, as the file would say), choices (the places the kit offers for it: the
/// first is its default), set, run, takes (a part of the printer's own the kit uses), guessed (values only assumed
/// for this model)}], "note" (the kit's word for this model), "lines" (what adding says)}; a refusal is the error.
pub fn preview(m: &crate::machine::Machine, kit_id: &str, args: &[(String, String)]) -> anyhow::Result<Value> {
    let k = kit(kit_id)?;
    let old = edit::file(m)?;
    let defs = super::defs_of(&m.dir);
    let (text, lines) = apply(&old, kit_id, &defs, args)?;
    super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &text).map_err(|e| anyhow::anyhow!("{e:#}"))?;
    let before = jsonc::parse(&old).map_err(|e| anyhow::anyhow!(e.what))?.value;
    let after = jsonc::parse(&text).map_err(|e| anyhow::anyhow!(e.what))?.value;
    let from = before["from"].as_str().unwrap_or("");
    let mark = &k["marks"][from];
    // the kit's words in the machine's: roles to its boards (ROLE= given, else the board of the type), part names
    let mut roles = Map::new();
    for (role, is) in k["needs"].as_object().into_iter().flatten() {
        let given = args.iter().find(|(a, _)| a == role).map(|(_, b)| b.clone());
        let found = after["boards"].as_object().into_iter().flatten().find(|(_, b)| b["is"] == *is).map(|(n, _)| n.clone());
        if let Some(b) = given.or(found) {
            roles.insert(role.clone(), json!(b));
        }
    }
    let prefix = args.iter().find(|(a, _)| a == "as").map(|(_, p)| p.clone()).unwrap_or_default();
    let names: Map<String, Value> =
        k["parts"].as_object().into_iter().flatten().map(|(n, _)| (n.clone(), json!(format!("{prefix}{n}")))).collect();
    let mut parts = Vec::new();
    for (name, p) in after["parts"].as_object().into_iter().flatten() {
        let was = &before["parts"][name];
        // (the kit's parts, and a part of the printer's own that the kit takes)
        if *was == *p || (p["kit"] != kit_id && was.is_null()) {
            continue;
        }
        // the kit's own entry for it (a prefix aside): its choices of place
        let own =
            k["parts"].as_object().into_iter().flatten().find(|(kn, _)| name.ends_with(kn.as_str())).map(|(kn, v)| (kn.clone(), v.clone()));
        let choices: Vec<Value> = own
            .as_ref()
            .and_then(|(_, v)| v["on"]["signal"].as_object().cloned())
            .map(|o| {
                std::iter::once(o["default"].clone())
                    .chain(o["or"].as_array().cloned().unwrap_or_default())
                    .map(|c| json!(resolved(c.as_str().unwrap_or(""), &roles, &names)))
                    .collect()
            })
            .unwrap_or_default();
        let is = p["is"].as_str().unwrap_or("");
        let guessed = if own.as_ref().is_some_and(|(kn, _)| mark["part"] == kn.as_str()) { mark["guessed"].clone() } else { json!([]) };
        parts.push(json!({"name": name, "is": is, "type_name": defs.get("devices", is).map(|t| t["name"].clone()).unwrap_or(Value::Null),
                          "label": p["label"], "on": p["on"], "choices": choices, "set": p["set"], "run": p["run"],
                          "takes": !was.is_null(), "guessed": guessed}));
    }
    let mut out = json!({"kit": kit_id, "name": k["name"], "parts": parts, "note": mark["note"], "lines": lines, "params": k["params"]});
    // OpenAMS's: the bridge's serial number, and what each model's bays start with
    if kit_id == crate::openams::KIT {
        out["bridge_serial"] = json!(crate::openams::bridge_serial(&m.id));
        out["spools"] = json!({"ams1": crate::openams::kit_spools("ams1"), "ams2": crate::openams::kit_spools("ams2"),
                               "ams_ht": crate::openams::kit_spools("ams_ht")});
    }
    Ok(out)
}

/// `hw ID remove-kit KIT`: the parts that came with a kit out of the file (a part of the printer's own that the
/// kit used keeps its place; what the kit gave it is taken back).
pub fn remove_kit(m: &crate::machine::Machine, kit_id: &str) -> anyhow::Result<Vec<String>> {
    let old = edit::file(m)?;
    let doc = jsonc::parse(&old).map_err(|e| anyhow::anyhow!("{}", e.what))?;
    let mut text = old.clone();
    let mut said = Vec::new();
    let tagged: Vec<String> =
        doc.value["parts"].as_object().into_iter().flatten().filter(|(_, p)| p["kit"] == json!(kit_id)).map(|(id, _)| id.clone()).collect();
    if tagged.is_empty() {
        anyhow::bail!("no part of this printer came with {kit_id}");
    }
    // (what is plugged into one of them first: the boxes on the cable)
    let mut order = tagged.clone();
    order.sort_by_key(|id| doc.value["parts"][id]["on"].as_str().is_none_or(|on| !tagged.iter().any(|t| on.starts_with(&format!("{t}.")))));
    for id in &order {
        text = jsonc::remove_member(&text, &format!("parts.{id}")).map_err(|e| anyhow::anyhow!(e))?;
        said.push(format!("removed: {id} = {}", doc.value["parts"][id]["is"].as_str().unwrap_or("?")));
    }
    for (id, p) in doc.value["parts"].as_object().into_iter().flatten() {
        if p["feeds_from"].as_str().is_some_and(|f| tagged.iter().any(|t| t == f)) && !tagged.contains(id) {
            text = jsonc::remove_member(&text, &format!("parts.{id}.feeds_from")).map_err(|e| anyhow::anyhow!(e))?;
            said.push(format!("{id}: feeds_from taken out (it named a part of the kit)"));
        }
    }
    edit::write(m, &old, &text, said)
}

/// The settings that are the hardware file's on a printer that runs from one: `cfs_kit=on|off` adds or removes
/// the K1 CFS kit, `cfs=N` (with the kit's cable in the file) the boxes on it, `cfs_emulation=model|firmware` how
/// they run - each a change of the file, in place, with a save in the history; machine.json keeps none of them.
/// None: not this printer's file's to say (a printer that follows its printer.cfg, another key, or boxes with no
/// cable in the file: the settings as before).
pub fn setting(m: &crate::machine::Machine, key: &str, value: &Value) -> Option<anyhow::Result<Vec<String>>> {
    if !super::adopted(&m.dir) || !["cfs_kit", "cfs", "cfs_emulation"].contains(&key) {
        return None;
    }
    let on = |v: &Value| matches!(v, Value::Bool(true)) || matches!(v.as_str(), Some("on" | "true" | "yes" | "1"));
    const ID: &str = "creality/k1-cfs-kit";
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).ok()?;
    let has_kit = text.contains(&format!("\"kit\": \"{ID}\""));
    let fitted = of_printer(&m.dir);
    if key == "cfs_kit" {
        if !crate::hardware_mods::applies_to(&m.base_model()) {
            return None;
        }
        return Some(match (on(value), has_kit) {
            (true, true) => Ok(vec!["the K1 Series CFS Upgrade Kit is in the hardware file already".to_string()]),
            (true, false) => {
                let boxes = m.meta["settings"]["cfs"].as_u64().or_else(|| m.meta["settings"]["cfs"].as_str()?.parse().ok());
                let args: Vec<(String, String)> = boxes.map(|n| vec![("boxes".to_string(), n.min(4).to_string())]).unwrap_or_default();
                add_kit(m, ID, &args, false)
            }
            (false, true) => remove_kit(m, ID),
            (false, false) => Ok(vec!["the hardware file has no K1 Series CFS Upgrade Kit".to_string()]),
        });
    }
    // the boxes: only where the file has the kit's cable
    let f = fitted?;
    let old = text.clone();
    let doc = jsonc::parse(&old).ok()?;
    let parts = doc.value["parts"].as_object().cloned().unwrap_or_default();
    let cable = parts.iter().find(|(_, p)| p["is"] == "adapter/usb-rs485").map(|(id, _)| id.clone())?;
    let boxes: Vec<String> = parts
        .iter()
        .filter(|(_, p)| p["is"] == "unit/creality-cfs" && p["on"] == json!(format!("{cable}.RS485")))
        .map(|(id, _)| id.clone())
        .collect();
    let mut t = old.clone();
    let mut said = Vec::new();
    let r: anyhow::Result<()> = (|| {
        if key == "cfs" {
            let n = match value {
                Value::Null => 0,
                Value::Bool(b) => usize::from(*b),
                v if on(v) => 1,
                v => v
                    .as_u64()
                    .map(|n| n as usize)
                    .or_else(|| v.as_str()?.parse().ok())
                    .filter(|n| *n <= 4)
                    .ok_or_else(|| anyhow::anyhow!("cfs: 0 to 4 boxes"))?,
            };
            let run = if f.emulation == "firmware" { "emulated" } else { "model" };
            for i in boxes.len()..n {
                let mut name = format!("cfs{}", i + 1);
                let mut k = i + 1;
                while parts.contains_key(&name) {
                    k += 1;
                    name = format!("cfs{k}");
                }
                let part = json!({"is": "unit/creality-cfs", "on": format!("{cable}.RS485"), "run": run, "label": format!("CFS box {}", i + 1), "kit": ID});
                t = jsonc::add_member(&t, &format!("parts.{name}"), &part).map_err(|e| anyhow::anyhow!(e))?;
                said.push(format!("added: {name} = unit/creality-cfs on {cable}.RS485"));
            }
            for name in boxes.iter().skip(n).rev() {
                t = jsonc::remove_member(&t, &format!("parts.{name}")).map_err(|e| anyhow::anyhow!(e))?;
                said.push(format!("removed: {name}"));
            }
        } else {
            let run = match value.as_str() {
                Some("firmware" | "emulated") => "emulated",
                Some("model") | None => "model",
                Some(other) => anyhow::bail!("cfs_emulation: model or firmware, not {other}"),
            };
            for name in &boxes {
                t = jsonc::set(&t, &format!("parts.{name}.run"), &json!(run)).map_err(|e| anyhow::anyhow!(e))?;
            }
            said.push(format!(
                "the boxes on {cable} run as {}",
                if run == "model" { "our model" } else { "their own program in an emulated chip" }
            ));
        }
        Ok(())
    })();
    Some(r.and_then(|_| edit::write(m, &old, &t, said)))
}

/// `hw ID kits`: the library's kits, each with whether it fits this printer.
pub fn list(m: &crate::machine::Machine) -> Vec<String> {
    let file =
        std::fs::read_to_string(m.dir.join(crate::hw::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()).map(|d| d.value).unwrap_or_default();
    let models = models_of(&file);
    all()
        .into_iter()
        .map(|(id, k)| {
            let fits = k["fits"].as_array().into_iter().flatten().any(|f| models.iter().any(|m| *f == json!(m)));
            let has = file["parts"].as_object().into_iter().flatten().any(|(_, p)| p["kit"] == json!(id));
            format!(
                "{id}  {}  ({} parts){}",
                k["name"].as_str().unwrap_or(""),
                k["parts"].as_object().map(|o| o.len()).unwrap_or(0),
                if has {
                    " - added"
                } else if fits {
                    ""
                } else {
                    " - does not fit this printer"
                }
            )
        })
        .collect()
}

#[cfg(test)]
mod tests;
