//! `hw ID export-config [PART ...|--whole]` for a printer on its hardware file: the printer.cfg lines its parts
//! want, made from the config check's table (`lint-klipper.json`: for each kind of section, which pin key wants
//! which signal of which kind of part, and which way round). Nothing writes printer.cfg: the lines are printed
//! for the user to put in by hand; once they are in, the config check finds the part where it is.
//!
//! What is made: each part's pins in the sections its "cfg" names (and its driver's section: "tmc2209
//! stepper_x"), with "!" where the part is the other way round; a thermistor's sensor_type; a strip of
//! lights' chain_count and color_order. What is not: the [mcu] sections (the chips' lines are the
//! firmware's), and what a section holds besides its hardware (speeds, positions, macros).

use super::{lint, Machine, Part};
use indexmap::IndexMap;
use serde_json::Value;

/// One section's lines: its name, its keys in order (key, value), the parts they come from.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Section {
    pub name: String,
    pub keys: Vec<(String, String)>,
    pub parts: Vec<String>,
}

impl Section {
    pub fn text(&self) -> String {
        let mut t = format!("[{}]\n", self.name);
        for (k, v) in &self.keys {
            t += &format!("{k}: {v}\n");
        }
        t
    }
}

/// Klipper's name of each chip of the machine as the configuration calls it ("mcu", "nozzle_mcu"): from its
/// [mcu NAME] sections where there are some, else the chip's own id.
pub fn mcu_names(m: &Machine, cfg: Option<&lint::Cfg>) -> Vec<String> {
    let mut names: Vec<String> = m.chips.iter().map(|c| c.id.clone()).collect();
    for section in cfg.into_iter().flat_map(|c| c.sections.keys()) {
        let name = match section.split_once(' ') {
            Some(("mcu", n)) => n.trim(),
            None if section == "mcu" => "mcu",
            _ => continue,
        };
        if let Some(i) = lint::chip_named(m, name) {
            names[i] = name.to_string();
        }
    }
    names
}

fn pin_text(m: &Machine, names: &[String], p: &Part, signal: &str, inverted: bool) -> Option<String> {
    let pin = p.signals.get(signal)?;
    let chip = &names[pin.chip];
    let _ = m;
    Some(format!("{}{}{}", if inverted { "!" } else { "" }, if chip == "mcu" { String::new() } else { format!("{chip}:") }, pin.pin))
}

/// Is the part the other way round from what the section's key takes as plain (the table's "inverted")?
fn inverted(p: &Part, spec: &Value) -> bool {
    let inv = &spec["inverted"];
    if inv.is_null() {
        return false;
    }
    let is = &inv["is"];
    if let Some(param) = inv["param"].as_str() {
        let v = p.params.get(param).unwrap_or(&Value::Null);
        // (a number param: -1 and -1.0 are the same)
        return v == is || (v.as_f64().is_some() && v.as_f64() == is.as_f64());
    }
    if let Some(key) = inv["connector"].as_str() {
        return &p.connector[key] == is;
    }
    false
}

/// The sections a part's lines go in, with its keys there.
fn of_part(m: &Machine, names: &[String], p: &Part) -> Vec<Section> {
    let mut out = Vec::new();
    if p.cfg.is_empty() {
        return out;
    }
    let mut sections = vec![p.cfg.clone()];
    if let Some(d) = &p.driver {
        // (the driver's own section: "tmc2209 stepper_x")
        sections.push(format!("{} {}", d.is.rsplit('/').next().unwrap_or(""), p.cfg));
    }
    for name in sections {
        let mut s = Section { name: name.clone(), parts: vec![p.id.clone()], ..Default::default() };
        if let Some(spec) = lint::spec_for(&name) {
            let mut done: Vec<&str> = Vec::new();
            for (key, want) in spec["keys"].as_object().into_iter().flatten() {
                let rule_fits =
                    want["rule"] == p.rule.as_str() || want["also"].as_array().is_some_and(|a| a.iter().any(|r| r == p.rule.as_str()));
                let Some(signal) = want["signal"].as_str().filter(|_| rule_fits) else { continue };
                // (several keys for the same signal - pres0_clk_pins, pres1_clk_pins...: the part's is one of them)
                if done.contains(&signal) {
                    continue;
                }
                if let Some(text) = pin_text(m, names, p, signal, inverted(p, want)) {
                    s.keys.push((key.clone(), text));
                    done.push(signal);
                }
            }
            if p.rule == "thermistor" && spec["checks"].as_array().is_some_and(|c| c.iter().any(|x| x == "sensor_type")) {
                if let Some(t) = lint::table()["sensor_types"][&p.is].as_array().and_then(|a| a.first()).and_then(Value::as_str) {
                    s.keys.push(("sensor_type".into(), t.to_string()));
                }
            }
        }
        // what the config check's table has not (it checks pins of sections it knows): a strip of lights
        if p.rule == "led" && name.starts_with("neopixel") {
            if let Some(text) = pin_text(m, names, p, "signal", false) {
                s.keys.push(("pin".into(), text));
            }
            if let Some(n) = p.params.get("count") {
                s.keys.push(("chain_count".into(), super::jsonc::compact(n)));
            }
            if let Some(o) = p.params.get("order").and_then(Value::as_str) {
                s.keys.push(("color_order".into(), o.to_string()));
            }
        }
        if !s.keys.is_empty() {
            out.push(s);
        }
    }
    out
}

/// The lines of the parts named (all of them: `None`), a section once with the keys of each part in it.
pub fn sections(m: &Machine, cfg: Option<&lint::Cfg>, only: Option<&[String]>) -> anyhow::Result<Vec<Section>> {
    let names = mcu_names(m, cfg);
    if let Some(only) = only {
        for id in only {
            if m.part(id).is_none() {
                let ids: Vec<String> = m.parts.iter().map(|p| p.id.clone()).collect();
                anyhow::bail!("no part \"{id}\" in the hardware file{}", super::meant(id, ids.iter()));
            }
        }
    }
    // (what the table does not judge - a pull-up, an enable pin's polarity - as the configuration has it now)
    let keep = |section: &str, key: &str, text: String| -> String {
        let Some(now) = cfg.and_then(|c| c.get(section, key)) else { return text };
        let now = now.text.trim();
        let marks: String = now.chars().take_while(|c| matches!(c, '^' | '~' | '!')).collect();
        let judged = lint::spec_for(section).is_some_and(|s| !s["keys"][key]["inverted"].is_null());
        let bare = text.trim_start_matches('!');
        let inv = if judged { text.starts_with('!') } else { marks.contains('!') };
        format!("{}{}{bare}", marks.replace('!', ""), if inv { "!" } else { "" })
    };
    let mut by: IndexMap<String, Section> = IndexMap::new();
    for p in m.parts.iter().filter(|p| only.is_none_or(|o| o.contains(&p.id))) {
        for mut s in of_part(m, &names, p) {
            // of keys that differ only in their number (pres0_clk_pins, pres1_clk_pins), the one the configuration
            // has this pin in, else the first one no other part has
            if let (Some(c), Some(spec)) = (cfg, lint::spec_for(&s.name)) {
                for (k, v) in s.keys.iter_mut() {
                    let pin = v.trim_start_matches(['!', '^', '~']).to_string();
                    let stem = |x: &str| x.chars().filter(|ch| !ch.is_ascii_digit()).collect::<String>();
                    let same: Vec<&String> = spec["keys"]
                        .as_object()
                        .into_iter()
                        .flatten()
                        .map(|(x, _)| x)
                        .filter(|x| stem(x) == stem(k) && spec["keys"][x.as_str()]["signal"] == spec["keys"][k.as_str()]["signal"])
                        .collect();
                    if same.len() < 2 {
                        continue;
                    }
                    let has =
                        |x: &str| c.get(&s.name, x).is_some_and(|val| val.text.replace(' ', "").trim_start_matches(['!', '^', '~']) == pin);
                    let taken = |x: &str| by.get(&s.name).is_some_and(|e| e.keys.iter().any(|(had, _)| had == x));
                    if let Some(x) = same.iter().find(|x| has(x)).or_else(|| same.iter().find(|x| !taken(x))) {
                        *k = (*x).clone();
                    }
                }
            }
            let e = by.entry(s.name.clone()).or_insert_with(|| Section { name: s.name.clone(), ..Default::default() });
            for (k, v) in s.keys {
                if !e.keys.iter().any(|(had, _)| *had == k) {
                    let v = if ["sensor_type", "chain_count", "color_order"].contains(&k.as_str()) { v } else { keep(&s.name, &k, v) };
                    e.keys.push((k, v));
                }
            }
            e.parts.extend(s.parts);
        }
    }
    Ok(by.into_values().collect())
}

/// The lines as text, with what they are and that nothing was written.
pub fn text(m: &crate::machine::Machine, only: Option<&[String]>) -> anyhow::Result<String> {
    let hw = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let defs = super::defs_of(&m.dir);
    let (machine, _) = super::read_text(&hw, &defs)?;
    let files = m.config_last_seen();
    let cfg = (!files.is_empty()).then(|| lint::Cfg::read(&files));
    let s = sections(&machine, cfg.as_ref(), only)?;
    let mut t = format!(
        "# printer.cfg lines for {} ({}), from its hardware file. scribbler writes nothing into printer.cfg:\n\
         # put these in yourself, over the keys of the same name. Only the hardware's keys are here - not the\n\
         # [mcu] sections, speeds, positions or macros. `scribbler hw {} lint` then checks the two agree.\n",
        m.name(),
        match only {
            Some(o) => format!("the part{} {}", if o.len() == 1 { "" } else { "s" }, o.join(", ")),
            None => "every part".to_string(),
        },
        m.id
    );
    if s.is_empty() {
        t += "# (none of these parts has lines: no \"cfg\" section named, or a kind of part the table does not know yet)\n";
    }
    for sec in &s {
        t += &format!("\n# {}\n{}", sec.parts.join(", "), sec.text());
    }
    Ok(t)
}

// (its tests are the config check's: lint/tests.rs, "phase 7")
