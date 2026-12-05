//! `scribbler hw ID adopt`: moves one existing printer from "follows its printer.cfg" to its
//! model's template - a format 3 hardware.json of its own - and only when the bridge then makes
//! byte for byte the printer.json the printer has now. Otherwise nothing is changed and what
//! differs is said. Never done behind the user's back.

use super::{bridge, jsonc, Defs, BEFORE, FORMAT, LOCK};
use crate::hw::library;
use serde_json::{json, Map, Value};

/// The template of a model ("fits": [{"model": "ender3-v3-ke"}]): (its id, the file).
pub fn template_for(model: &str) -> Option<(String, &'static Value)> {
    library::list("printers").into_iter().find(|(_, t)| t["fits"].as_array().into_iter().flatten().any(|f| f["model"] == model))
}

/// A machine made from a template: a copy of its parts, boards and mechanics, the printer's own
/// from then on. `title`: the printer's, where it has one already.
pub fn machine_from(id: &str, template: &Value, title: Option<&str>) -> Value {
    let mut m = Map::new();
    let t = &template["machine"];
    m.insert("format".into(), json!(FORMAT));
    m.insert("title".into(), json!(title.or(t["title"].as_str()).unwrap_or("")));
    m.insert("from".into(), json!(id));
    for (k, v) in t.as_object().into_iter().flatten() {
        if !m.contains_key(k) {
            m.insert(k.clone(), v.clone());
        }
    }
    Value::Object(m)
}

/// One value on one line: `{"is": "motor/stepper", "on": "main.X_MOTOR"}`.
fn compact(v: &Value) -> String {
    match v {
        Value::Array(a) => format!("[{}]", a.iter().map(compact).collect::<Vec<_>>().join(", ")),
        Value::Object(o) => format!("{{{}}}", o.iter().map(|(k, x)| format!("{}: {}", Value::String(k.clone()), compact(x))).collect::<Vec<_>>().join(", ")),
        other => other.to_string(),
    }
}

/// The sections of a machine file that are written one entry a line.
const OPEN: &[&str] = &["boards", "parts", "mechanics", "joints"];

fn entries(o: &Map<String, Value>, level: usize, out: &mut String) {
    let pad = "  ".repeat(level);
    for (i, (k, v)) in o.iter().enumerate() {
        out.push_str(&format!("{pad}{}: ", Value::String(k.clone())));
        match v {
            Value::Object(inner) if OPEN.contains(&k.as_str()) && !inner.is_empty() => {
                out.push_str("{\n");
                entries(inner, level + 1, out);
                out.push_str(&format!("{pad}}}"));
            }
            other => out.push_str(&compact(other)),
        }
        out.push_str(if i + 1 < o.len() { ",\n" } else { "\n" });
    }
}

/// A machine as the text of a new hardware.json: comment lines first, then one board, part and
/// joint a line, so that it reads and edits well by hand.
pub fn text_of(machine: &Value, comments: &[String]) -> String {
    let mut out = String::new();
    for c in comments {
        out.push_str(&format!("// {c}\n"));
    }
    out.push_str("{\n");
    if let Some(o) = machine.as_object() {
        entries(o, 1, &mut out);
    }
    out.push_str("}\n");
    out
}

fn short(v: &Value) -> String {
    let s = compact(v);
    if s.chars().count() > 100 {
        format!("{}...", s.chars().take(100).collect::<String>())
    } else {
        s
    }
}

/// What differs between the printer.json a printer has and the one its hardware file gives, a
/// line a key (inside "axes" and the like: an item).
pub fn differences(has: &Value, made: &Value) -> Vec<String> {
    let mut out = Vec::new();
    let (h, m) = (has.as_object().cloned().unwrap_or_default(), made.as_object().cloned().unwrap_or_default());
    for (k, a) in &h {
        match m.get(k) {
            None => out.push(format!("{k}: the printer has {}; the hardware file gives nothing", short(a))),
            Some(b) if a == b => {}
            Some(b) => match (a.as_array(), b.as_array()) {
                (Some(x), Some(y)) if x.len() == y.len() && !x.is_empty() => {
                    for (i, (xa, yb)) in x.iter().zip(y).enumerate().filter(|(_, (xa, yb))| xa != yb) {
                        out.push(format!("{k}[{i}]: the printer has {}; the hardware file gives {}", short(xa), short(yb)));
                    }
                }
                _ => out.push(format!("{k}: the printer has {}; the hardware file gives {}", short(a), short(b))),
            },
        }
    }
    for (k, b) in &m {
        if !h.contains_key(k) {
            out.push(format!("{k}: the printer has nothing; the hardware file gives {}", short(b)));
        }
    }
    if out.is_empty() && has != made {
        out.push("the same values in another order of keys".into());
    }
    out
}

/// What `adopt` did or would do.
pub struct Outcome {
    /// the bridge reproduces the printer's printer.json byte for byte
    pub identical: bool,
    /// the printer was switched to its hardware file (never when not identical, never in a dry run)
    pub switched: bool,
    pub lines: Vec<String>,
}

/// Moves a printer to its model's template, if the bridge then reproduces its printer.json.
pub fn adopt(m: &crate::machine::Machine, dry_run: bool) -> anyhow::Result<Outcome> {
    if super::adopted(&m.dir) {
        anyhow::bail!("this printer runs from its {} already", crate::hw::FILE);
    }
    let model = m.meta["model"].as_str().unwrap_or("");
    let Some((id, template)) = template_for(model) else {
        anyhow::bail!("there is no template for the model \"{model}\" yet: the printer stays as it is (Legacy: it follows its printer.cfg)");
    };
    let Ok(has) = std::fs::read(m.dir.join("printer.json")) else {
        anyhow::bail!("this printer has no printer.json yet to compare with: start it once, then adopt it");
    };
    let has_value: Value = serde_json::from_slice(&has)?;
    let mut lines = Vec::new();
    // (today's description is titled by the configuration's path; the title is the printer's to change afterwards)
    let title = has_value["name"].as_str();
    let machine = machine_from(&id, template, title);
    let text = text_of(&machine, &[
        format!("The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {FORMAT})."),
        format!("Made from the template {id} by `scribbler hw {} adopt`. Edit it by hand: it is checked at every start,", m.id),
        "and what is wrong is said with its line. The printer's printer.cfg is not read to build the machine and".into(),
        "nothing writes it. (\"title\" is printer.json's name: change it freely.)".into(),
    ]);
    // through the text, as a start will read it
    let defs = Defs::library();
    let (read, issues) = super::read_text(&text, &defs)?;
    let now = m.dir.join("cfg-now").join("printer.cfg");
    let cfg = now.is_file().then(|| crate::cfg::read(&now)).filter(|c| !c.is_empty());
    let out = bridge::lower(&read, &defs, Some(&m.dir.join("fw")), cfg.as_ref())
        .map_err(|refused| anyhow::anyhow!("today's runtime cannot run the template's machine:\n{}", refused.join("\n")))?;
    let (mut d, mut guesses) = (out.description.clone(), out.guesses.clone());
    m.describe_rest(&mut d, &mut guesses);
    let made = serde_json::to_vec_pretty(&d)?;
    let identical = made == has;
    for i in &issues {
        lines.push(format!("note: {}", i.say()));
    }
    for f in &out.from_firmware {
        lines.push(format!("from the firmware: {f}"));
    }
    for r in &out.report {
        lines.push(format!("not carried (as today): {r}"));
    }
    if !identical {
        lines.push(format!("NOT adopted: the template {id} does not give this printer's printer.json. Nothing was changed. What differs:"));
        for l in differences(&has_value, &d) {
            lines.push(format!("  {l}"));
        }
        if !m.meta["attachments"]["probes"].as_array().is_none_or(Vec::is_empty) || !has_value["probes"].is_null() {
            lines.push("  (attached probes are added while the printer runs; parts for them come in a later version)".into());
        }
        if has_value["heat"] != d["heat"] {
            lines.push("  (\"heat\" comes from the settings fast_heat and heat_scale: they were changed since the printer's last start. Start it once, then adopt it)".into());
        }
        lines.push("The printer stays as it is (Legacy: it follows its printer.cfg).".into());
        return Ok(Outcome { identical, switched: false, lines });
    }
    lines.push(format!("the template {id} gives this printer's printer.json byte for byte ({} bytes)", has.len()));
    if dry_run {
        lines.push("dry run: nothing was changed".into());
        return Ok(Outcome { identical, switched: false, lines });
    }
    let file = m.dir.join(crate::hw::FILE);
    if file.is_file() {
        std::fs::rename(&file, m.dir.join(BEFORE))?;
        lines.push(format!("the earlier {} (format 1, never what ran) is kept as {BEFORE}", crate::hw::FILE));
    }
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&defs.lock(&read.uses)))?;
    let tmp = m.dir.join(format!("{}.new", crate::hw::FILE));
    std::fs::write(&tmp, &text)?;
    std::fs::rename(&tmp, &file)?;
    // (the file just written reads back as the machine compared above)
    debug_assert!(jsonc::parse(&text).is_ok());
    lines.push(format!("adopted: from its next start the printer runs from {} ({} parts on {} board(s)); its printer.cfg is no longer what builds the machine",
                       file.display(), read.parts.len(), machine["boards"].as_object().map_or(0, Map::len)));
    Ok(Outcome { identical, switched: true, lines })
}
