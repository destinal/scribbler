//! `scribbler hw ID adopt`: moves one existing printer from "follows its printer.cfg" to its
//! model's template - a format 3 hardware.json of its own - and only when the bridge then makes
//! byte for byte the printer.json the printer has now. Otherwise nothing is changed and what
//! differs is said. Never done behind the user's back.

use super::{bridge, Defs, BEFORE, FORMAT, KEPT, KEPT_LOCK, LOCK};
use crate::hw::library;
use serde_json::{json, Map, Value};

/// The template of a model ("fits": [{"model": "ender3-v3-ke"}]): (its id, the file). A variant of a model
/// ("variant_of": the Creator 5 made from an OCFS package) is its base model's hardware: its base's template
/// ("fits" lists real hardware only).
pub fn template_for(model: &str) -> Option<(String, &'static Value)> {
    let fits = |id: &str| {
        library::list("printers").into_iter().find(|(_, t)| t["fits"].as_array().into_iter().flatten().any(|f| f["model"] == id))
    };
    fits(model)
        .or_else(|| crate::machine::model(model).and_then(|m| m["variant_of"].as_str().map(str::to_string)).and_then(|base| fits(&base)))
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

use super::jsonc::compact;

/// The sections of a machine file that are written one entry a line.
const OPEN: &[&str] = &["boards", "parts", "mechanics", "joints", "calibration"];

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

/// printer.json's lists by what one item of them is, for the list of differences ("axes" 2 -> "axis 2").
const ITEM: &[(&str, &str)] = &[
    ("name", "title"),
    ("mcus", "chip"),
    ("axes", "axis"),
    ("drivers", "driver"),
    ("fans", "fan"),
    ("gauges", "gauge"),
    ("leds", "LED"),
    ("thermistors", "thermistor"),
    ("guesses", "assumption"),
    ("probes", "probe"),
    ("heaters", "heater"),
];

fn word(key: &str) -> String {
    ITEM.iter().find(|(k, _)| *k == key).map(|(_, w)| w.to_string()).unwrap_or_else(|| key.to_string())
}

fn said(v: Option<&Value>) -> String {
    match v {
        None | Some(Value::Null) => "none".to_string(),
        Some(v) => short(v),
    }
}

/// One difference a line, gone into objects and lists down to the value that differs: an item of a list by its
/// "name" where every item has one ("chip \"nozzle_mcu\" serial"), else by its number from 1 ("axis 2 steps_per_mm");
/// a list of texts by the items only one side has.
fn walk(at: &str, a: Option<&Value>, b: Option<&Value>, words: (&str, &str), out: &mut Vec<String>) {
    if a == b {
        return;
    }
    let join = |k: &str| if at.is_empty() { word(k) } else { format!("{at} {k}") };
    let line = |at: &str, x: Option<&Value>, y: Option<&Value>| format!("{at}: {} {}, {} {}", said(x), words.0, said(y), words.1);
    match (a, b) {
        (Some(Value::Object(x)), Some(Value::Object(y))) => {
            for (k, v) in x {
                walk(&join(k), Some(v), y.get(k), words, out);
            }
            for (k, w) in y.iter().filter(|(k, _)| !x.contains_key(*k)) {
                walk(&join(k), None, Some(w), words, out);
            }
        }
        (Some(Value::Array(x)), Some(Value::Array(y))) => {
            let named = |v: &Vec<Value>| !v.is_empty() && v.iter().all(|i| i["name"].is_string());
            let plain = |v: &Vec<Value>| v.iter().all(|i| !i.is_object() && !i.is_array());
            if named(x) && named(y) {
                for i in x {
                    walk(&format!("{at} {}", i["name"]), Some(i), y.iter().find(|j| j["name"] == i["name"]), words, out);
                }
                for j in y.iter().filter(|j| !x.iter().any(|i| i["name"] == j["name"])) {
                    walk(&format!("{at} {}", j["name"]), None, Some(j), words, out);
                }
            } else if plain(x) && plain(y) && x.len() != y.len() {
                let before = out.len();
                for i in x.iter().filter(|i| !y.contains(i)) {
                    out.push(format!("{at}: {} {} only", short(i), words.0));
                }
                for j in y.iter().filter(|j| !x.contains(j)) {
                    out.push(format!("{at}: {} {} only", short(j), words.1));
                }
                if out.len() == before {
                    out.push(line(at, a, b));
                }
            } else if plain(x) && plain(y) {
                out.push(line(at, a, b));
            } else if x.len() == y.len() {
                for i in 0..x.len() {
                    walk(&format!("{at} {}", i + 1), x.get(i), y.get(i), words, out);
                }
            } else {
                // one side has items the other has not: the items both have equal are lined up (the longest common
                // run), what lies between is gone into pair by pair, and what is left is said as one side's only -
                // a fan more on one side reads as that fan, not as every fan after it shifted by one
                for step in aligned(x, y) {
                    match step {
                        (Some(i), Some(j)) => walk(&format!("{at} {}", i + 1), x.get(i), y.get(j), words, out),
                        (Some(i), None) => out.push(format!("{at} {}: {} {} only", i + 1, short(&x[i]), words.0)),
                        (None, Some(j)) => out.push(format!("{at} {}: {} {} only", j + 1, short(&y[j]), words.1)),
                        (None, None) => {}
                    }
                }
            }
        }
        _ => out.push(line(at, a, b)),
    }
}

/// Two lists lined up: the longest run of items equal on both sides (in order) is matched; between two matches the
/// items left are paired in order, the rest of the longer side stands alone. Equal pairs are left out: what is
/// returned is what differs - (index in `x`, index in `y`), either None where that side has no such item.
fn aligned(x: &[Value], y: &[Value]) -> Vec<(Option<usize>, Option<usize>)> {
    let (n, m) = (x.len(), y.len());
    // lcs[i][j]: the longest common run of x[i..] and y[j..]
    let mut lcs = vec![vec![0usize; m + 1]; n + 1];
    for i in (0..n).rev() {
        for j in (0..m).rev() {
            lcs[i][j] = if x[i] == y[j] { lcs[i + 1][j + 1] + 1 } else { lcs[i + 1][j].max(lcs[i][j + 1]) };
        }
    }
    let mut out = Vec::new();
    let (mut i, mut j) = (0, 0);
    let (mut gap_x, mut gap_y) = (Vec::new(), Vec::new());
    let flush = |gap_x: &mut Vec<usize>, gap_y: &mut Vec<usize>, out: &mut Vec<(Option<usize>, Option<usize>)>| {
        for k in 0..gap_x.len().max(gap_y.len()) {
            out.push((gap_x.get(k).copied(), gap_y.get(k).copied()));
        }
        gap_x.clear();
        gap_y.clear();
    };
    while i < n || j < m {
        if i < n && j < m && x[i] == y[j] {
            flush(&mut gap_x, &mut gap_y, &mut out);
            i += 1;
            j += 1;
        } else if j >= m || (i < n && lcs[i + 1][j] >= lcs[i][j + 1]) {
            gap_x.push(i);
            i += 1;
        } else {
            gap_y.push(j);
            j += 1;
        }
    }
    flush(&mut gap_x, &mut gap_y, &mut out);
    out
}

/// What differs between the printer.json a printer has (`has`) and another (`made`: the one its template or its
/// hardware file gives), one difference a line in words: "height: 246.0 now, 243.0 on the template". `words`:
/// what follows each side's value ("now", "on the template").
pub fn differences(has: &Value, made: &Value, words: (&str, &str)) -> Vec<String> {
    let mut out = Vec::new();
    walk("", Some(has), Some(made), words, &mut out);
    if out.is_empty() && has != made {
        out.push("the same values in another order of keys".into());
    }
    out
}

/// The words of `differences` for "as the printer is now" against "as its model's template makes it".
pub const NOW_AND_TEMPLATE: (&str, &str) = ("now", "on the template");

/// What `adopt` did or would do.
pub struct Outcome {
    /// the bridge reproduces the printer's printer.json byte for byte
    pub identical: bool,
    /// the printer was switched to its hardware file (never in a dry run; when not identical, only when that was
    /// asked for: `adopt --anyway`)
    pub switched: bool,
    pub lines: Vec<String>,
    /// the template's id
    pub template: String,
    /// what differs, in words (`differences`): empty when identical
    pub differences: Vec<String>,
}

/// Who asks for the printer's own file.
#[derive(Clone, Copy, PartialEq)]
pub(super) enum By {
    /// `scribbler hw ID adopt`: an existing printer; its chips run as its settings say now
    Adopt,
    /// a start of a printer that follows its printer.cfg (`at_start`): compared with the printer.json the start
    /// has just written; its chips run as its settings say
    Start,
    /// `scribbler create`: a new printer; its chips run as `run` says (None: the default for new
    /// printers - simulated wherever that has been seen through a print, else emulated)
    Create(Option<&'static str>),
}

/// One candidate for the printer's file, compiled: the text, the definitions it was read with,
/// the machine, the description with what `prepare` adds, and what there is to say of it.
pub(super) struct Candidate {
    pub(super) text: String,
    pub(super) defs: Defs,
    pub(super) read: super::Machine,
    pub(super) made: Value,
    pub(super) notes: Vec<String>,
}

pub(super) fn candidate_made(m: &crate::machine::Machine, text: String, defs: Defs, now: &std::path::Path) -> anyhow::Result<Value> {
    candidate(m, text, defs, now).map(|c| c.made)
}

pub(super) fn candidate(m: &crate::machine::Machine, text: String, defs: Defs, now: &std::path::Path) -> anyhow::Result<Candidate> {
    // through the text, as a start will read it
    let (read, issues) = super::read_text(&text, &defs)?;
    let cfg = now.is_file().then(|| crate::cfg::read(now)).filter(|c| !c.is_empty());
    let out = bridge::lower(&read, &defs, Some(&m.dir.join("fw")), cfg.as_ref())
        .map_err(|refused| anyhow::anyhow!("today's runtime cannot run the template's machine:\n{}", refused.join("\n")))?;
    let (mut made, mut guesses) = (out.description.clone(), out.guesses.clone());
    // (the K1 CFS kit as the file's parts: lowered from them, the settings as the file makes them)
    let fitted = super::kit::fitted_in(&read);
    if fitted.kit.is_some() {
        let mut settings = m.meta["settings"].clone();
        super::kit::settings_of(&fitted, &mut settings);
        m.describe_rest_with(&mut made, &mut guesses, now, fitted.kit.clone(), &settings);
    } else {
        m.describe_rest_from(&mut made, &mut guesses, now);
    }
    let mut notes: Vec<String> = issues.iter().map(|i| format!("note: {}", i.say())).collect();
    notes.extend(out.from_firmware.iter().map(|f| format!("from the firmware: {f}")));
    notes.extend(bridge::calibration_line(&out.calibration).map(|l| format!("calibration: {l}")));
    notes.extend(out.report.iter().map(|r| format!("not simulated (as today): {r}")));
    Ok(Candidate { text, defs, read, made, notes })
}

/// Moves a printer to its model's template, if the bridge then reproduces its printer.json:
/// the one a start would write now (written anew here, as a start does, while the printer is
/// off; a running printer's is that of its start). Its chips go on running as they do: what the
/// settings `chips=` / `chip.NAME=` say is written into the file, and taken out of machine.json.
pub fn adopt(m: &mut crate::machine::Machine, dry_run: bool) -> anyhow::Result<Outcome> {
    adopt_by(m, dry_run, By::Adopt, false)
}

/// `adopt`, and with `anyway` (`hw ID adopt --anyway`, the Hardware page's "Move to template"): moved even where
/// the template does not give the printer's printer.json - the user has seen what differs and takes the
/// template's machine. Undone by `unadopt`, which brings the printer.json of its printer.cfg back.
pub fn adopt_with(m: &mut crate::machine::Machine, dry_run: bool, anyway: bool) -> anyhow::Result<Outcome> {
    adopt_by(m, dry_run, By::Adopt, anyway)
}

pub(super) fn ms_now() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0)
}

/// The printer's moves between following its printer.cfg and its own hardware file, oldest first (MOVES).
pub fn moves(dir: &std::path::Path) -> Vec<Value> {
    std::fs::read_to_string(dir.join(super::MOVES))
        .ok()
        .and_then(|t| serde_json::from_str::<Value>(&t).ok())
        .and_then(|v| v.as_array().cloned())
        .unwrap_or_default()
}

/// One more move in the printer's record (the newest 20 are kept).
pub(super) fn record(dir: &std::path::Path, entry: Value) -> std::io::Result<()> {
    let mut all = moves(dir);
    all.push(entry);
    let skip = all.len().saturating_sub(20);
    let tmp = dir.join(format!("{}.new", super::MOVES));
    std::fs::write(&tmp, crate::jsonfmt::to_string(&Value::Array(all.split_off(skip))))?;
    std::fs::rename(&tmp, dir.join(super::MOVES))
}

/// Was this printer taken back to its printer.cfg by its user (`unadopt`, "Follow printer.cfg again")? Then it is
/// not moved to its template by itself again: only by hand.
pub fn taken_back(dir: &std::path::Path) -> bool {
    dir.join(KEPT).is_file() || moves(dir).last().is_some_and(|e| e["moved"] == "back")
}

/// The record's moves in words, oldest first, for `hw ID history` and the Hardware page.
pub fn moves_said(m: &crate::machine::Machine) -> Vec<String> {
    let all = moves(&m.dir);
    if all.is_empty() {
        return Vec::new();
    }
    let mut out = vec![format!("moves between printer.cfg (Legacy) and a hardware file of its own, oldest first ({}):", super::MOVES)];
    for e in &all {
        let when = super::edit::when(&e["stamp"].as_u64().unwrap_or(0).to_string());
        let what = if e["moved"] == "back" {
            format!(
                "back to following its printer.cfg (Legacy), {}{}",
                e["how"].as_str().unwrap_or("by hand"),
                match e["same_as_before"].as_bool() {
                    Some(true) => "; printer.json byte for byte the one it had before it moved",
                    Some(false) => "; printer.json differs from the one it had before it moved (printer.cfg or a setting changed since)",
                    None => "",
                }
            )
        } else {
            let n = e["differences"].as_array().map(Vec::len).unwrap_or(0);
            format!(
                "to {} {}, {}{}",
                if e["drafted"] == true { "a hardware file that was" } else { "the template" },
                e["template"].as_str().unwrap_or("?"),
                e["how"].as_str().unwrap_or("by hand"),
                if e["identical"] == true {
                    format!(": the same hardware byte for byte ({} bytes of printer.json)", e["bytes"])
                } else {
                    format!(" ({n} difference(s)):")
                }
            )
        };
        out.push(format!("  {}  {when}  {what}", e["stamp"]));
        for d in e["differences"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            out.push(format!("      {d}"));
        }
    }
    if super::adopted(&m.dir) {
        out.push(format!("back to following its printer.cfg: scribbler hw {} unadopt (while it is off)", m.id));
    }
    out
}

fn adopt_by(m: &mut crate::machine::Machine, dry_run: bool, by: By, anyway: bool) -> anyhow::Result<Outcome> {
    if super::adopted(&m.dir) {
        anyhow::bail!("this printer runs from its {} already", crate::hw::FILE);
    }
    let model = m.meta["model"].as_str().unwrap_or("").to_string();
    // (a printer of the user's own has no template: its file is drafted from its printer.cfg - `own`)
    if template_for(&model).is_none() && super::own::is_own(m) {
        return super::own::convert(m, dry_run, by, anyway);
    }
    let Some((id, template)) = template_for(&model) else {
        anyhow::bail!(
            "there is no template for the model \"{model}\" yet: the printer stays unchanged (Legacy: it follows its printer.cfg)"
        );
    };
    let mut lines = Vec::new();
    if m.running() {
        lines.push(
            "the printer is running: compared with the printer.json of its start (settings changed since then show as differences)".into(),
        );
    }
    // what a start would write now, without starting: settings changed since the last start are in it. A dry run
    // writes NOTHING of the printer's - not its storage, not cfg-now, not printer.json: the description is made
    // beside, in a folder of the system's temporary files that is removed again.
    struct Scratch(std::path::PathBuf);
    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }
    let mut scratch = None;
    let mut now = m.dir.join("cfg-now").join("printer.cfg");
    let mut fresh = None;
    if !m.running() && by == By::Adopt && dry_run {
        let nanos = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0);
        let dir = Scratch(std::env::temp_dir().join(format!("scribbler-dry-{}-{nanos}", std::process::id())));
        fresh = Some(
            m.description_now(&dir.0)
                .map_err(|e| anyhow::anyhow!("the printer's description could not be made as a start would make it: {e:#}"))?,
        );
        now = dir.0.join("cfg-now").join("printer.cfg");
        scratch = Some(dir);
        lines.push("compared with printer.json as a start would write it now (rebuilt from the printer's configuration and settings, beside the printer: nothing of the printer was written)".into());
    } else if !m.running() && by == By::Adopt {
        m.prepare().map_err(|e| anyhow::anyhow!("the printer's description could not be made as a start would make it: {e:#}"))?;
        lines.push("compared with printer.json as a start writes it now (rebuilt from the printer's configuration and settings)".into());
    } else if by == By::Start {
        lines.push("compared with the printer.json this start wrote from the printer's configuration and settings".into());
    }
    let Some(has) = fresh.or_else(|| std::fs::read(m.dir.join("printer.json")).ok()) else {
        anyhow::bail!("this printer has no printer.json to compare with");
    };
    let has_value: Value = serde_json::from_slice(&has)?;
    // (today's description is titled by the configuration's path; the title is the printer's to change afterwards)
    let title = has_value["name"].as_str();
    let how = match by {
        By::Adopt => format!("`scribbler hw {} adopt`", m.id),
        By::Start => "itself at a start: it gave byte for byte the hardware the printer's printer.cfg gave".to_string(),
        By::Create(_) => "`scribbler create`".to_string(),
    };
    let from_template = text_of(
        &machine_from(&id, template, title),
        &[
            format!("The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {FORMAT})."),
            format!("Made from the template {id} by {how}. Edit it by hand: it is checked at every start,"),
            "and each problem is reported with its line. The printer's printer.cfg is not read to build the machine and".into(),
            "nothing writes it. (\"title\" is printer.json's name: change it freely. A chip's \"run\" is how it runs:".into(),
            "\"emulated\" - the device's actual firmware in an emulated processor, the most accurate - or \"simulated\" -".into(),
            "our own translation of the firmware into scribbler's engine, fast and only as accurate as our translation.)".into(),
        ],
    );
    // the K1 CFS kit its settings fit (cfs_kit=on): its parts into the file, the boxes and how they run with them
    let from_template = match super::kit::from_settings(m, &from_template) {
        Ok(Some((with, said))) => {
            lines.push(format!("the K1 Series CFS Upgrade Kit (the setting cfs_kit=on) goes into the file as parts: {}", said.join("; ")));
            with
        }
        Ok(None) => from_template,
        Err(e) => {
            lines.push(format!(
                "the K1 Series CFS Upgrade Kit (cfs_kit=on) could not be made parts of the file ({e:#}): compared without it"
            ));
            from_template
        }
    };
    // the file this printer had before it was taken back to its printer.cfg (`unadopt`), where it still gives the printer; else the template
    let mut candidates = Vec::new();
    if let Ok(kept) = std::fs::read_to_string(m.dir.join(KEPT)) {
        let defs = std::fs::read_to_string(m.dir.join(KEPT_LOCK))
            .ok()
            .and_then(|t| serde_json::from_str::<Value>(&t).ok())
            .map(|l| Defs::from_lock(&l))
            .unwrap_or_default();
        match candidate(m, kept, defs, &now) {
            Ok(c) if serde_json::to_vec_pretty(&c.made)? == has => {
                lines.push(format!("the file this printer had before (kept as {KEPT}) still gives its printer.json: taken up again, with what was written in it"));
                candidates.push(c);
            }
            _ => lines.push(format!(
                "the file this printer had before (kept as {KEPT}) does not give its printer.json any more: the template is taken"
            )),
        }
    }
    if candidates.is_empty() {
        candidates.push(candidate(m, from_template, Defs::library(), &now)?);
    }
    drop(scratch);
    let c = candidates.remove(0);
    let identical = serde_json::to_vec_pretty(&c.made)? == has;
    let differences = if identical { Vec::new() } else { differences(&has_value, &c.made, NOW_AND_TEMPLATE) };
    lines.extend(c.notes.iter().cloned());
    let take_anyway = anyway && by == By::Adopt;
    if !identical {
        lines.push(format!("{}: the template {id} does not give this printer's printer.json. What differs (\"{}\": as the printer is now, from its printer.cfg; \"{}\": as the template makes it):",
                           if take_anyway && !dry_run { "Moved anyway (--anyway)" } else if take_anyway { "Would be moved anyway (--anyway)" } else { "NOT adopted" },
                           NOW_AND_TEMPLATE.0, NOW_AND_TEMPLATE.1));
        for l in &differences {
            lines.push(format!("  {l}"));
        }
        if !m.meta["attachments"]["probes"].as_array().is_none_or(Vec::is_empty) || !has_value["probes"].is_null() {
            lines.push("  (attached probes are added while the printer runs; parts for them come in a later version)".into());
        }
        if m.running() {
            lines.push("  (the printer is running: this is the printer.json of its start. Started by an older version of this program, it can lack what this version describes - a bed's power, say. Stop it, then adopt it: it is then compared with a description made anew)".into());
        }
        if has_value["heat"] != c.made["heat"] {
            lines.push("  (\"heat\" comes from the settings fast_heat and heat_scale: they were changed since the running printer's start. Stop it, then adopt it)".into());
        }
        if !take_anyway {
            lines.push(if by == By::Adopt {
                format!("The printer stays unchanged (Legacy: it follows its printer.cfg). To move it anyway, taking the template's machine with these differences: scribbler hw {} adopt --anyway", m.id)
            } else {
                "The printer stays unchanged (Legacy: it follows its printer.cfg).".into()
            });
            return Ok(Outcome { identical, switched: false, lines, template: id, differences });
        }
    } else {
        lines.push(format!("the template {id} gives this printer's printer.json byte for byte ({} bytes)", has.len()));
    }
    // how each chip runs: into the file
    let proven = crate::simchips::proven(&m.model());
    let mut text = c.text.clone();
    // (a chip with no program of its own, models.json "simulated_only": simulated whatever is asked)
    let mut made = c.made.clone();
    crate::simchips::mark_simulated_only(&mut made, &m.model());
    for chip in c.read.chips.iter().filter(|c| !c.core) {
        let entry = made["mcus"].as_array().into_iter().flatten().find(|e| e["name"] == chip.id.as_str()).cloned().unwrap_or(Value::Null);
        let can = crate::simchips::can_simulate(&entry);
        let only_simulated = crate::simchips::chip_simulated_only(&entry);
        let kind = match by {
            _ if only_simulated => crate::simchips::SIMULATED,
            By::Adopt | By::Start => crate::simchips::kind(&m.meta["settings"], &chip.id),
            By::Create(Some(k)) => k,
            By::Create(None) => {
                if proven && can.is_ok() {
                    crate::simchips::SIMULATED
                } else {
                    crate::simchips::EMULATED
                }
            }
        };
        if kind == crate::simchips::SIMULATED {
            if let Err(why) = &can {
                anyhow::bail!("{why}");
            }
            if !proven && !only_simulated && matches!(by, By::Create(_)) {
                anyhow::bail!("simulated chips have not been seen through a print on this model yet: the printer is made with its chips emulated; `scribbler hw {} run all simulated --unproven` tries them", m.id);
            }
        }
        // (a printer set to simulated by hand on such a model was asked for: the file says so)
        let (new, said) = super::run::set_in_text(&text, std::slice::from_ref(chip), &c.made["mcus"], None, kind, proven, true, "")?;
        text = new;
        // (simulated with the dictionary of a chosen file: the file says it as the setting did - the copy in the printer's folder stays)
        let dict = (matches!(by, By::Adopt | By::Start) && kind == crate::simchips::SIMULATED)
            .then(|| crate::simchips::dict_of(&m.meta["settings"], &chip.id))
            .flatten();
        if let Some(d) = dict {
            text = super::jsonc::set(&text, &format!("{}.dict", chip.path()), &json!(d))
                .map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
        }
        lines.extend(said.iter().map(|_| {
            format!(
                "chip {}: {kind}{}{}",
                chip.id,
                dict.map(|d| format!(" ({})", crate::simdict::said(d))).unwrap_or_default(),
                if matches!(by, By::Adopt | By::Start) { ", as it runs now" } else { "" }
            )
        }));
    }
    if dry_run {
        lines.push("dry run: the printer was not switched".into());
        return Ok(Outcome { identical, switched: false, lines, template: id, differences });
    }
    let (read, _) = super::read_text(&text, &c.defs)?;
    // what the printer was, to go back to byte for byte (`unadopt`): its printer.json, and how its settings said its chips run
    let chip_settings: Map<String, Value> = m.meta["settings"]
        .as_object()
        .into_iter()
        .flatten()
        .filter(|(k, _)| crate::simchips::is_setting(k) || (read_has_kit(&read) && super::kit::SETTINGS.contains(&k.as_str())))
        .map(|(k, v)| (k.clone(), v.clone()))
        .collect();
    std::fs::write(m.dir.join(super::LEGACY_JSON), &has)?;
    let file = m.dir.join(crate::hw::FILE);
    if file.is_file() {
        std::fs::rename(&file, m.dir.join(BEFORE))?;
        lines.push(format!("the earlier {} (format 1, never what ran) is kept as {BEFORE}", crate::hw::FILE));
    }
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&c.defs.lock(&read.uses)))?;
    super::run::save(&m.dir, &text)?;
    let _ = std::fs::remove_file(m.dir.join(KEPT));
    let _ = std::fs::remove_file(m.dir.join(KEPT_LOCK));
    // the file owns the chips' run mode from here: nothing of it stays in machine.json
    if let Some(s) = m.meta["settings"].as_object_mut() {
        s.retain(|k, _| !crate::simchips::is_setting(k));
        // ... nor of the K1 CFS kit and its boxes, where the file has them now
        if read_has_kit(&read) {
            s.retain(|k, _| !super::kit::SETTINGS.contains(&k.as_str()));
        }
    }
    m.save()?;
    let how = match by {
        By::Start => "automatically at its start",
        By::Adopt if !identical => "by hand, with its differences accepted",
        By::Adopt => "by hand",
        By::Create(_) => "when it was made",
    };
    record(
        &m.dir,
        json!({"stamp": ms_now(), "moved": "to the template", "template": id, "how": how, "identical": identical, "bytes": has.len(),
                          "differences": differences, "settings": chip_settings}),
    )?;
    lines.push(format!("adopted: from its next start the printer runs from {} ({} parts on {} board(s)); its printer.cfg is no longer what builds the machine",
                       file.display(), read.parts.len(), read.uses.iter().filter(|u| u.starts_with("boards/")).count()));
    lines.push(format!("back to following its printer.cfg: scribbler hw {} unadopt", m.id));
    Ok(Outcome { identical, switched: true, lines, template: id, differences })
}

fn read_has_kit(read: &super::Machine) -> bool {
    super::kit::fitted_in(read).kit.is_some()
}

/// At a start of a printer that follows its printer.cfg (Legacy), once the start has written its printer.json
/// (`Machine::prepare`): the printer moves to its model's template by itself - ONLY where the template gives byte
/// for byte that printer.json, the hardware its printer.cfg gives. Its chips go on running as they do; the move is
/// in its record (`moves`, `hw ID history`) and `unadopt` takes it back. Not moved: a printer its user took back
/// to its printer.cfg (`taken_back`), one with fitted parts (machine.json "mods": lines only its printer.cfg can
/// carry), a model with no template. What it says goes into the start's note; nothing here stops a start.
pub fn at_start(m: &mut crate::machine::Machine) -> Vec<String> {
    if super::adopted(&m.dir) && !m.running() {
        return super::kit::move_in(m);
    }
    if super::adopted(&m.dir) || m.running() {
        return Vec::new();
    }
    let model = m.meta["model"].as_str().unwrap_or("").to_string();
    let Some((id, _)) = template_for(&model) else { return super::own::at_start(m) };
    if taken_back(&m.dir) || m.model()["controllers"] == "absent" {
        return Vec::new();
    }
    if let Some(mods) = m.meta["mods"].as_object().filter(|o| !o.is_empty()) {
        return vec![format!("hardware: follows its printer.cfg (Legacy) and is not moved to the template {id} automatically: its fitted parts ({}) are lines of its printer.cfg only. \
                             `scribbler hw {} adopt --dry-run` says what moving would change", mods.keys().cloned().collect::<Vec<_>>().join(", "), m.id)];
    }
    match adopt_by(m, false, By::Start, false) {
        Ok(o) if o.switched => {
            let chips = super::run::chips(&m.dir).unwrap_or_default();
            vec![format!("hardware: moved to its model's template {id} at this start - the template gives byte for byte the hardware its printer.cfg gives ({}). \
                          From now on it runs from its own {} (chips: {}); its printer.cfg is read, never written. Back: scribbler hw {} unadopt (the Hardware page: Follow printer.cfg again)",
                         std::fs::metadata(m.dir.join(super::LEGACY_JSON)).map(|f| format!("{} bytes of printer.json", f.len())).unwrap_or_default(),
                         crate::hw::FILE, if chips.is_empty() { "none".to_string() } else { chips.iter().map(|c| format!("{} {}", c.id, c.run)).collect::<Vec<_>>().join(", ") }, m.id)]
        }
        Ok(o) => vec![format!("hardware: follows its printer.cfg (Legacy): its model's template {id} would differ in {} place(s) ({}{}). `scribbler hw {} adopt --dry-run` lists them; \
                               `adopt --anyway` (the Hardware page: Move to template) moves it all the same",
                              o.differences.len(), o.differences.first().cloned().unwrap_or_default(), if o.differences.len() > 1 { "; ..." } else { "" }, m.id)],
        Err(e) => vec![format!("hardware: follows its printer.cfg (Legacy); not moved to its model's template {id}: {e:#}")],
    }
}

/// Takes a printer back from its hardware file to following its printer.cfg (Legacy), as it was
/// before `adopt`: its format 1 file is put back, its format 3 file and lock are kept beside
/// (KEPT, KEPT_LOCK: a later `adopt` takes them up again), and how its chips run goes back into
/// its settings, so that it starts as it did. Only while it is off. What a start then writes as
/// printer.json is compared with the printer.json of the last start from the file, and the line
/// says that these two were compared (after an edit of the file they differ, rightly).
pub fn unadopt(m: &mut crate::machine::Machine) -> anyhow::Result<Vec<String>> {
    if !super::adopted(&m.dir) {
        anyhow::bail!("this printer follows its printer.cfg already (Legacy): there is nothing to take back");
    }
    if m.running() {
        anyhow::bail!("Switch the printer off first (scribbler stop {}).", m.id);
    }
    let mut lines = Vec::new();
    let before = std::fs::read(m.dir.join("printer.json")).ok();
    let chips = super::run::chips(&m.dir);
    let settings_before = m.meta["settings"].clone();
    // (the K1 CFS kit as the file's parts: a setting again)
    let kit_fitted = super::kit::of_printer(&m.dir);
    let file = m.dir.join(crate::hw::FILE);
    std::fs::rename(&file, m.dir.join(KEPT))?;
    let had_lock = std::fs::rename(m.dir.join(LOCK), m.dir.join(KEPT_LOCK)).is_ok();
    let had_before = std::fs::rename(m.dir.join(BEFORE), &file).is_ok();
    if !m.meta["settings"].is_object() {
        m.meta["settings"] = json!({});
    }
    // how its settings said the chips run when it moved: taken back as they were, word for word, where the file still has
    // the chips run so (else said anew from the file)
    let moved = moves(&m.dir).into_iter().next_back().filter(|e| e["moved"] == "to the template");
    let as_they_were = moved.as_ref().and_then(|e| e["settings"].as_object().cloned()).filter(|was| {
        let was = Value::Object(was.clone());
        chips.as_ref().is_ok_and(|chips| {
            chips.iter().all(|c| crate::simchips::kind(&was, &c.id) == c.run && crate::simchips::dict_of(&was, &c.id) == c.dict.as_deref())
        })
    });
    let s = m.meta["settings"].as_object_mut().unwrap();
    s.retain(|k, _| !crate::simchips::is_setting(k));
    match &chips {
        Ok(chips) if as_they_were.is_some() => {
            s.extend(as_they_were.clone().unwrap_or_default());
            lines.push(format!(
                "chips: {} - the printer's settings again, as they were when it moved (chips=, chip.NAME=)",
                chips.iter().map(|c| format!("{} {}", c.id, c.run)).collect::<Vec<_>>().join(", ")
            ));
        }
        Ok(chips) => {
            let simulated: Vec<&super::Chip> = chips.iter().filter(|c| c.run == crate::simchips::SIMULATED).collect();
            if !chips.is_empty() && simulated.len() == chips.len() {
                s.insert("chips".into(), json!(crate::simchips::SIMULATED));
            } else {
                for c in &simulated {
                    s.insert(format!("chip.{}", c.id), json!(crate::simchips::SIMULATED));
                }
            }
            // (simulated with the dictionary of a chosen file: the setting says it again)
            for c in &simulated {
                if let Some(d) = &c.dict {
                    s.insert(crate::simchips::dict_key(&c.id), json!(d));
                }
            }
            lines.push(format!(
                "chips: {} - now the printer's settings again (chips=, chip.NAME=)",
                chips.iter().map(|c| format!("{} {}", c.id, c.run)).collect::<Vec<_>>().join(", ")
            ));
        }
        Err(e) => {
            lines.push(format!("the hardware file could not be read ({e:#}): its chips' run mode is not carried over; they run emulated"))
        }
    }
    if let Some(f) = kit_fitted.filter(|f| f.kit.is_some()) {
        let s = m.meta["settings"].as_object_mut().unwrap();
        if !s.contains_key("cfs_kit") {
            let mut back = json!({});
            super::kit::settings_of(&f, &mut back);
            s.extend(back.as_object().cloned().unwrap_or_default());
            lines.push(format!(
                "the K1 Series CFS Upgrade Kit: a setting again (cfs_kit=on, cfs={}) - its figures are the library's again, not the file's",
                f.boxes
            ));
        }
    }
    // what a start writes now, the old way
    let made = m.save().and_then(|_| m.prepare());
    if let Err(e) = made {
        // put everything back: a printer that cannot start the old way stays on its file
        if had_before {
            std::fs::rename(&file, m.dir.join(BEFORE))?;
        } else {
            let _ = std::fs::remove_file(&file);
        }
        std::fs::rename(m.dir.join(KEPT), &file)?;
        if had_lock {
            std::fs::rename(m.dir.join(KEPT_LOCK), m.dir.join(LOCK))?;
        }
        m.meta["settings"] = settings_before;
        m.save()?;
        if let Some(b) = &before {
            std::fs::write(m.dir.join("printer.json"), b)?;
        }
        anyhow::bail!("NOT taken back: the printer cannot be described from its printer.cfg ({e:#}). It stays on its {}.", crate::hw::FILE);
    }
    // (the format 1 file says how each chip runs too: in step with the settings)
    crate::simchips::keep_machine_file(m);
    lines.push(format!("taken back: the printer follows its printer.cfg again (Legacy). Its {} is kept as {KEPT}{}; `scribbler hw {} adopt` takes it up again",
                       crate::hw::FILE, if had_before { format!(", and its earlier format 1 file is {} again", crate::hw::FILE) } else { String::new() }, m.id));
    let after = std::fs::read(m.dir.join("printer.json")).ok();
    match (&before, &after) {
        (Some(b), Some(a)) if a == b => lines.push(format!("compared: the printer.json of the printer's last start from its hardware file, with the one its printer.cfg gives now - byte for byte the same ({} bytes)", a.len())),
        (Some(b), Some(a)) => {
            lines.push("compared: the printer.json of the printer's last start from its hardware file, with the one its printer.cfg gives now. They differ - as they do when the hardware file was edited away from what printer.cfg says, or a setting changed since that start. From its next start the printer is what printer.cfg says:".into());
            let (b, a): (Value, Value) = (serde_json::from_slice(b).unwrap_or_default(), serde_json::from_slice(a).unwrap_or_default());
            lines.extend(differences(&b, &a, ("from the hardware file", "from printer.cfg")).iter().map(|l| format!("  {l}")));
        }
        _ => lines.push("(there was no printer.json to compare with)".into()),
    }
    // ... and with the one it had when it moved: undone byte for byte where printer.cfg and the settings are as they were then
    let legacy = std::fs::read(m.dir.join(super::LEGACY_JSON)).ok();
    let same = match (&legacy, &after) {
        (Some(l), Some(a)) if l == a => {
            lines.push(format!("and with the printer.json it had when it moved to the template, from its printer.cfg: byte for byte the same ({} bytes) - the move is undone", a.len()));
            Some(true)
        }
        (Some(l), Some(a)) => {
            lines.push("and with the printer.json it had when it moved to the template, from its printer.cfg: they differ - printer.cfg or a setting changed since:".into());
            let (l, a): (Value, Value) = (serde_json::from_slice(l).unwrap_or_default(), serde_json::from_slice(a).unwrap_or_default());
            lines.extend(differences(&l, &a, ("then", "now")).iter().map(|d| format!("  {d}")));
            Some(false)
        }
        _ => None,
    };
    let _ = std::fs::remove_file(m.dir.join(super::LEGACY_JSON));
    record(&m.dir, json!({"stamp": ms_now(), "moved": "back", "how": "by hand", "same_as_before": same}))?;
    lines.push(format!(
        "it stays that way: a start no longer moves it to its template automatically; `scribbler hw {} adopt` does it by hand",
        m.id
    ));
    Ok(lines)
}

/// For `scribbler create` and the window's New printer, once the printer is made the old way: a
/// printer of a model that has a template is put on its own hardware file at once - if the
/// template gives byte for byte the printer.json its firmware's configuration gives (else it
/// stays Legacy, and why is said). `run`: how its chips are to run - "simulated", "emulated" or
/// "mixed" (the Hardware dial's words; mixed: the chips emulated); None: the default for new
/// printers, every chip simulated where that has been seen through a print, the printer's own
/// computer emulated as always. A model without a template: nothing is done.
pub fn at_create(m: &mut crate::machine::Machine, run: Option<&str>, say: &dyn Fn(&str)) -> anyhow::Result<()> {
    if super::adopted(&m.dir) {
        // made on its template already (`from_template`: a printer with no configuration to compare with)
        if run.is_some_and(|r| !r.trim().is_empty()) {
            say(&format!("run=: this printer's chips start erased and emulated; once they are flashed: scribbler hw {} run CHIP|all emulated|simulated", m.id));
        }
        return Ok(());
    }
    let model = m.meta["model"].as_str().unwrap_or("").to_string();
    let run = match run.map(|r| r.trim().to_ascii_lowercase()).as_deref() {
        None | Some("") => None,
        Some("simulated") => Some(crate::simchips::SIMULATED),
        Some("emulated") | Some("mixed") => Some(crate::simchips::EMULATED),
        Some(other) => anyhow::bail!("run={other}: emulated or mixed (the chips run the device's actual firmware in emulated processors: most accurate), or simulated (our own translation of the firmware into scribbler's engine: fast, only as accurate as our translation); the printer was made, with its chips emulated"),
    };
    let Some((id, _)) = template_for(&model) else {
        if let Some(kind) = run {
            // a model without a template: the same choice the old way
            m.set_settings(&json!({"hardware": if kind == crate::simchips::SIMULATED { "simulated" } else { "emulated" }}))?;
        }
        return Ok(());
    };
    match adopt_by(m, false, By::Create(run), false) {
        Ok(o) if o.switched => {
            let chips = super::run::chips(&m.dir).unwrap_or_default();
            let all_simulated = !chips.is_empty() && chips.iter().all(|c| c.run == crate::simchips::SIMULATED);
            // (the Hardware dial shows what was chosen)
            m.meta["settings"]["preset_hardware"] = json!(if all_simulated {
                "simulated"
            } else if run.is_some() {
                "emulated"
            } else {
                "mixed"
            });
            m.save()?;
            say(&format!("hardware: the printer has its own {} (format {FORMAT}), a copy of the template {id}: edit it by hand or with `scribbler hw {}`", crate::hw::FILE, m.id));
            say(&format!("chips: {}; the printer's own computer emulated{}. To change: scribbler hw {} run CHIP|all emulated|simulated (or run=emulated when making a printer)",
                         chips.iter().map(|c| format!("{} {}", c.id, c.run)).collect::<Vec<_>>().join(", "),
                         if run.is_none() && all_simulated { " (the default for a new printer. Simulated: our own translation of the firmware's code into scribbler's engine - fast, only as accurate as our translation. Emulated: the device's actual firmware in an emulated processor - the most accurate, about a core per chip)" } else { "" }, m.id));
        }
        Ok(o) => {
            say(&format!("hardware: the template {id} does not give what this firmware's configuration describes, so the printer follows its printer.cfg (Legacy):"));
            for l in o.lines.iter().filter(|l| l.starts_with("  ")) {
                say(l);
            }
            if let Some(kind) = run {
                m.set_settings(&json!({"hardware": if kind == crate::simchips::SIMULATED { "simulated" } else { "emulated" }}))?;
            }
        }
        Err(e) => say(&format!("hardware: the printer follows its printer.cfg (Legacy); it was not put on the template {id}: {e:#}")),
    }
    Ok(())
}

/// For a printer made with no configuration to read - an erased eMMC that holds only a system
/// which installs Klipper at its first start (`ocfs`): its model's template becomes its own
/// hardware file at once. There is no printer.json to compare the template with; the template
/// is the printer. Its chips are emulated: they start erased, and a simulated chip is our model
/// of a program (`scribbler hw ID run ...` once the printer's system has flashed them).
pub fn from_template(m: &mut crate::machine::Machine, say: &dyn Fn(&str)) -> anyhow::Result<()> {
    let model = m.meta["model"].as_str().unwrap_or("").to_string();
    let Some((id, template)) = template_for(&model) else {
        anyhow::bail!(
            "there is no hardware template for the model \"{model}\": a printer without a Klipper configuration cannot be made from it"
        );
    };
    let mut text = text_of(
        &machine_from(&id, template, m.meta["name"].as_str()),
        &[
            format!("The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {FORMAT})."),
            format!("Made from the template {id} by `scribbler create`, with no printer.cfg to read: the printer's storage held no"),
            "Klipper configuration yet. Edit it by hand: it is checked at every start, and each problem is reported with its line.".into(),
            "The printer's printer.cfg is not read to build the machine and nothing writes it. (\"title\" is printer.json's name:".into(),
            "change it freely. A chip's \"run\" is how it runs: \"emulated\" - the device's actual firmware in an emulated processor,"
                .into(),
            "the most accurate - or \"simulated\" - our own translation of the firmware into scribbler's engine, fast and only as".into(),
            "accurate as our translation.)".into(),
        ],
    );
    let defs = Defs::library();
    let (read, _) = super::read_text(&text, &defs)?;
    for chip in &read.chips {
        let (new, _) =
            super::run::set_in_text(&text, std::slice::from_ref(chip), &Value::Null, None, crate::simchips::EMULATED, false, true, "")?;
        text = new;
    }
    let (read, _) = super::read_text(&text, &defs)?;
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&defs.lock(&read.uses)))?;
    super::run::save(&m.dir, &text)?;
    if let Some(s) = m.meta["settings"].as_object_mut() {
        s.retain(|k, _| !crate::simchips::is_setting(k));
    }
    m.meta["settings"]["preset_hardware"] = json!("emulated");
    m.save()?;
    say(&format!(
        "hardware: the printer has its own {} (format {FORMAT}), a copy of the template {id}: edit it by hand or with `scribbler hw {}`",
        crate::hw::FILE,
        m.id
    ));
    say(&format!("chips: {} emulated (erased until the printer's system flashes them); the printer's own computer emulated. Once flashed: scribbler hw {} run CHIP|all emulated|simulated",
                 read.chips.iter().map(|c| c.id.as_str()).collect::<Vec<_>>().join(", "), m.id));
    Ok(())
}
