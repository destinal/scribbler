//! A printer's own hardware file, from its model's template or from its printer.cfg: `adopt_by` gives a printer
//! that has none yet (made by an earlier version: it followed its printer.cfg, or had a format 1 file) a format 3
//! hardware.json - at its start, at `scribbler create`, or by `scribbler hw ID adopt`. The template is taken where
//! the bridge then makes byte for byte the printer.json the printer had; else a file drafted from the printer's
//! own printer.cfg (`draft`); else the nearer of the two, as a draft, with what differs said. What the printer
//! had is kept beside the new file, and `unadopt` puts it back.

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

/// ... and against "as the file drafted from its printer.cfg makes it".
pub const NOW_AND_DRAFT: (&str, &str) = ("now", "from the draft");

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
    /// the file was drafted from the printer's own printer.cfg (the import), not copied from a template
    pub drafted: bool,
    /// the new file's title where it is not the one the printer had (`title_of`): printer.json is then the same apart
    /// from its "name"
    pub retitled: Option<String>,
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
        m.describe_rest_with(&mut made, &mut guesses, crate::machine::BoxesFrom::Machine(&read), fitted.kit.clone(), &settings);
    } else {
        m.describe_rest_of(&mut made, &mut guesses, &read);
    }
    let mut notes: Vec<String> = issues.iter().map(|i| format!("note: {}", i.say())).collect();
    notes.extend(out.from_firmware.iter().map(|f| format!("from the firmware: {f}")));
    notes.extend(bridge::calibration_line(&out.calibration).map(|l| format!("calibration: {l}")));
    notes.extend(out.report.iter().map(|r| format!("not simulated (as today): {r}")));
    Ok(Candidate { text, defs, read, made, notes })
}

/// Gives a printer that still follows its printer.cfg a hardware file of its own, now (`adopt_by`); a start does
/// the same by itself. `dry_run`: says what would be done and what differs, and changes nothing.
pub fn adopt(m: &mut crate::machine::Machine, dry_run: bool) -> anyhow::Result<Outcome> {
    adopt_by(m, dry_run, By::Adopt)
}

/// `adopt`. (`anyway` was "even where the template differs": a printer is always moved now, to the nearest file,
/// with what differs listed; the word is still taken.)
pub fn adopt_with(m: &mut crate::machine::Machine, dry_run: bool, _anyway: bool) -> anyhow::Result<Outcome> {
    adopt_by(m, dry_run, By::Adopt)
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

/// The record's moves in words, oldest first, for `hw ID history` and the Hardware page.
pub fn moves_said(m: &crate::machine::Machine) -> Vec<String> {
    let all = moves(&m.dir);
    if all.is_empty() {
        return Vec::new();
    }
    let mut out = vec![format!("how this printer came to its hardware file, oldest first ({}):", super::MOVES)];
    for e in &all {
        let when = super::edit::when(&e["stamp"].as_u64().unwrap_or(0).to_string());
        let what = if e["moved"] == "back" {
            format!("its files put back as they were before, {}", e["how"].as_str().unwrap_or("by hand"))
        } else {
            let n = e["differences"].as_array().map(Vec::len).unwrap_or(0);
            format!(
                "given {}, {}{}",
                given(e["drafted"] == true, e["template"].as_str().unwrap_or("?")),
                e["how"].as_str().unwrap_or("by hand"),
                if e["identical"] == true {
                    let apart = if e["title"].is_object() { " apart from its title" } else { "" };
                    format!(": the same machine byte for byte{apart} ({} bytes of printer.json)", e["bytes"])
                } else {
                    format!(" - the nearest match ({n} difference(s)):")
                }
            )
        };
        out.push(format!("  {}  {when}  {what}", e["stamp"]));
        if let (Some(was), Some(now)) = (e["title"]["was"].as_str(), e["title"]["now"].as_str()) {
            out.push(format!("      title: \"{now}\" (it was \"{was}\")"));
        }
        for d in e["differences"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            out.push(format!("      {d}"));
        }
    }
    if super::adopted(&m.dir) && all.last().is_some_and(|e| e["moved"] != "back") {
        out.push(format!("to put the files back as they were: scribbler hw {} unadopt (while it is off)", m.id));
    }
    out
}

/// Where a printer's new hardware file came from (`adopt_by`).
#[derive(Clone, Copy, PartialEq)]
enum Source {
    /// its model's template
    Template,
    /// the file it had before `unadopt` (KEPT)
    Kept,
    /// drafted from its own printer.cfg by the import (`draft`)
    Draft,
}

/// The configuration the printer's hardware was read from until now: with the setting hardware=stock the stock
/// configuration's copy with its fitted parts' lines (`Machine::hardware_config`, beside cfg-now), else cfg-now's.
fn read_until_now(m: &crate::machine::Machine, now: &std::path::Path) -> std::path::PathBuf {
    let stock = now.parent().and_then(|d| d.parent()).map(|base| base.join(crate::machine::HARDWARE_CFG).join("printer.cfg"));
    match stock {
        Some(s) if m.meta["settings"]["hardware"].as_str() == Some("stock") && s.is_file() => s,
        _ => now.to_path_buf(),
    }
}

/// The printer's file drafted from its own printer.cfg (`draft`), as a candidate: with the lines every printer's
/// own file begins with.
fn drafted(
    m: &crate::machine::Machine,
    from: &std::path::Path,
    now: &std::path::Path,
    how: &str,
) -> anyhow::Result<Candidate> {
    // (titled as its template titles printers, else by the model's name: `draft`'s own choice)
    let o = super::draft::Options { model: Some(m.model()), fw: Some(m.dir.join("fw")), ..super::draft::Options::default() };
    let d = super::draft::draft(from, &o)?;
    let text = format!(
        "// The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {FORMAT}).\n\
         // Drafted from the printer's printer.cfg by {how}. `scribbler hw {} review` lists what in it is guessed,\n\
         // inferred or taken from the configuration. Edit it by hand: it is checked at every start, and each\n\
         // problem is reported with its line. The printer's printer.cfg is not read to build the machine and\n\
         // nothing writes it.\n{}",
        m.id, d.text
    );
    candidate(m, text, Defs::library(), now)
}

/// Gives a printer that has no format 3 hardware file one of its own, always: its model's template where that is
/// the machine its printer.cfg described until now (printer.json byte for byte: the proof, made once, here);
/// else a file drafted from its own printer.cfg by the import, where that is the same machine; else whichever of
/// the two is nearer, marked as a draft, with every difference listed in the file, in the record and in `lines`.
/// The printer.json compared with is the one a start from printer.cfg would write now (written anew here while
/// the printer is off; a running printer's is that of its start). Its chips go on running as they do: what the
/// settings `chips=` / `chip.NAME=` say is written into the file, and taken out of machine.json.
fn adopt_by(m: &mut crate::machine::Machine, dry_run: bool, by: By) -> anyhow::Result<Outcome> {
    if super::adopted(&m.dir) {
        anyhow::bail!("this printer runs from its {} already", crate::hw::FILE);
    }
    let model = m.meta["model"].as_str().unwrap_or("").to_string();
    let template = template_for(&model);
    // (a model with no template - a generic printer, or a model made before its template was written: its file
    // is drafted from its own printer.cfg below)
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
        m.prepare_unmoved().map_err(|e| anyhow::anyhow!("the printer's description could not be made as a start would make it: {e:#}"))?;
        lines.push("compared with printer.json as a start writes it now (rebuilt from the printer's configuration and settings)".into());
    } else if by == By::Start {
        lines.push("compared with the printer.json this start wrote from the printer's configuration and settings".into());
    }
    let Some(has) = fresh.or_else(|| std::fs::read(m.dir.join("printer.json")).ok()) else {
        anyhow::bail!("this printer has no printer.json to compare with");
    };
    let has_value: Value = serde_json::from_slice(&has)?;
    // (a description from printer.cfg is titled by the configuration's path, "Creality printer, from
    // cfg-now/printer.cfg"; the new file takes its template's title, or the model's name: the title is set aside when
    // the two are compared, and is the printer's to change afterwards)
    let title_before = has_value["name"].as_str().unwrap_or("").to_string();
    let how = match by {
        By::Adopt => format!("`scribbler hw {} adopt`", m.id),
        By::Start => "itself at a start".to_string(),
        By::Create(_) => "`scribbler create`".to_string(),
    };
    let same = |c: &Candidate, words: (&str, &str)| -> anyhow::Result<(bool, Vec<String>)> {
        let mut made = c.made.clone();
        made["name"] = has_value["name"].clone();
        let identical = serde_json::to_vec_pretty(&made)? == has;
        Ok((identical, if identical { Vec::new() } else { differences(&has_value, &made, words) }))
    };
    // ---- its model's template
    let mut pick: Option<(Candidate, Source, bool, Vec<String>)> = None;
    let id = template.as_ref().map(|(id, _)| id.clone());
    // the file it had before `unadopt`, where that still gives the printer
    if let Ok(kept) = std::fs::read_to_string(m.dir.join(KEPT)) {
        let defs = std::fs::read_to_string(m.dir.join(KEPT_LOCK))
            .ok()
            .and_then(|t| serde_json::from_str::<Value>(&t).ok())
            .map(|l| Defs::from_lock(&l))
            .unwrap_or_default();
        // (its title is its own: a kept file is the same machine whatever the description was called then)
        let kept_as = candidate(m, kept, defs, &now).map(|mut c| {
            c.made["name"] = has_value["name"].clone();
            c
        });
        match kept_as {
            Ok(c) if serde_json::to_vec_pretty(&c.made)? == has => {
                lines.push(format!("the file this printer had before (kept as {KEPT}) still gives its printer.json: taken up again, with what was written in it"));
                pick = Some((c, Source::Kept, true, Vec::new()));
            }
            _ => lines.push(format!(
                "the file this printer had before (kept as {KEPT}) does not give its printer.json any more: it is not taken up"
            )),
        }
    }
    if let (Some((id, template)), true) = (&template, pick.is_none()) {
        let from_template = text_of(
            &machine_from(id, template, None),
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
                lines.push(format!(
                    "the K1 Series CFS Upgrade Kit (the setting cfs_kit=on) goes into the file as parts: {}",
                    said.join("; ")
                ));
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
        if pick.is_none() {
            match candidate(m, from_template, Defs::library(), &now) {
                Ok(c) => {
                    let (identical, d) = same(&c, NOW_AND_TEMPLATE)?;
                    pick = Some((c, Source::Template, identical, d));
                }
                Err(e) => lines.push(format!("the template {id} cannot be this printer's hardware file: {e:#}")),
            }
        }
    }
    // ---- not the same machine: the printer's own printer.cfg, read once more by the import
    if !pick.as_ref().is_some_and(|p| p.2) {
        match drafted(m, &read_until_now(m, &now), &now, &how) {
            Ok(c) => {
                let (identical, d) = same(&c, NOW_AND_DRAFT)?;
                // (the nearer of the two; the template where they are as near)
                if identical || pick.as_ref().is_none_or(|p| d.len() < p.3.len()) {
                    pick = Some((c, Source::Draft, identical, d));
                }
            }
            Err(e) if pick.is_none() => {
                anyhow::bail!("no hardware file could be drafted from this printer's printer.cfg ({e:#}). By hand: scribbler hw import PRINTER.CFG model={model} --out {}", m.dir.join(crate::hw::FILE).display())
            }
            Err(e) => lines.push(format!("a hardware file could not be drafted from its printer.cfg ({e:#}): the template is taken")),
        }
    }
    drop(scratch);
    let Some((c, source, identical, differences)) = pick else {
        anyhow::bail!(
            "this printer could not be given a hardware file. By hand: scribbler hw import PRINTER.CFG model={model} --out {}",
            m.dir.join(crate::hw::FILE).display()
        );
    };
    let drafted = source == Source::Draft;
    let template = match source {
        Source::Draft => super::own::DRAFTED.to_string(),
        Source::Kept => TAKEN_UP.to_string(),
        Source::Template => id.clone().unwrap_or_default(),
    };
    let from = match (source, &id) {
        (Source::Draft, _) => "the hardware file drafted from its printer.cfg".to_string(),
        (_, Some(id)) => format!("the template {id}"),
        (_, None) => "its hardware file".to_string(),
    };
    lines.extend(c.notes.iter().cloned());
    if drafted {
        if let Some(id) = &id {
            lines.push(format!("the template {id} is not this printer's machine as its printer.cfg describes it: its hardware file is drafted from its own printer.cfg instead"));
        }
    }
    let words = if drafted { NOW_AND_DRAFT } else { NOW_AND_TEMPLATE };
    let retitled = c.made["name"].as_str().filter(|t| *t != title_before).map(str::to_string);
    if let Some(t) = &retitled {
        lines.push(format!("title: \"{t}\" (it was \"{title_before}\"); change it freely in the file"));
    }
    if identical {
        lines.push(format!(
            "{from} gives this printer's printer.json byte for byte{} ({} bytes)",
            if retitled.is_some() { " apart from its title" } else { "" },
            has.len()
        ));
    } else {
        lines.push(format!(
            "{from} is the nearest to this printer, but not the same machine. What differs (\"{}\": as the printer was, from its printer.cfg; \"{}\": as its hardware file makes it):",
            words.0, words.1
        ));
        for l in &differences {
            lines.push(format!("  {l}"));
        }
        if !m.meta["attachments"]["probes"].as_array().is_none_or(Vec::is_empty) || !has_value["probes"].is_null() {
            lines.push("  (attached probes are added while the printer runs; parts for them come in a later version)".into());
        }
        if m.running() {
            lines.push("  (the printer is running: this is the printer.json of its start. Started by an older version of this program, it can lack what this version describes - a bed's power, say. Stop it first: it is then compared with a description made anew)".into());
        }
        if has_value["heat"] != c.made["heat"] {
            lines.push("  (\"heat\" comes from the settings fast_heat and heat_scale: they were changed since the running printer's start. Stop it first)".into());
        }
    }
    // how each chip runs: into the file
    let proven = crate::simchips::proven(&m.model());
    let mut text = c.text.clone();
    if !identical && !drafted {
        // a template that is not quite this printer: a draft, with what differs to look over (`hw ID review`)
        let items: Vec<Value> =
            differences.iter().map(|d| json!({"at": "", "what": format!("printer.cfg describes this differently - {d}")})).collect();
        let block = json!({
            "from": format!("the template {template}"),
            "about": "This printer's printer.cfg describes a machine that differs from its model's template. The template was taken as the nearest; `scribbler hw ID review` lists what differs, `confirm` settles an item, `accept` ends the draft.",
            "model": model,
            "undecided": items,
        });
        text = super::jsonc::add_member(&text, "draft", &block).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
    }
    // (a chip with no program of its own, models.json "simulated_only": simulated whatever is asked)
    let mut made = c.made.clone();
    crate::simchips::mark_simulated_only(&mut made, &m.model(), &m.dir);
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
        let (new, said) =
            super::run::set_in_text(&text, std::slice::from_ref(chip), &c.made["mcus"], None, kind, proven || only_simulated, true, "")?;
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
        lines.push("dry run: nothing was changed".into());
        return Ok(Outcome { identical, switched: false, lines, template, differences, drafted, retitled });
    }
    let (read, _) = super::read_text(&text, &c.defs)?;
    // what the printer was, to put back (`unadopt`): its printer.json, and how its settings said its chips run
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
        lines.push(format!("the earlier {} (format 1) is kept as {BEFORE}", crate::hw::FILE));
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
        By::Adopt => "by hand",
        By::Create(_) => "when it was made",
    };
    record(
        &m.dir,
        json!({"stamp": ms_now(), "moved": "to the template", "template": template, "drafted": drafted, "how": how, "identical": identical,
               "bytes": has.len(), "differences": differences, "settings": chip_settings,
               "title": retitled.as_ref().map(|t| json!({"was": title_before, "now": t}))}),
    )?;
    lines.push(format!(
        "from its next start the printer runs from {} ({} parts on {} board(s)); its printer.cfg is checked against it, and no longer builds the machine",
        file.display(),
        read.parts.len(),
        read.uses.iter().filter(|u| u.starts_with("boards/")).count()
    ));
    lines.push(format!("to put the files back as they were: scribbler hw {} unadopt", m.id));
    Ok(Outcome { identical, switched: true, lines, template, differences, drafted, retitled })
}

fn read_has_kit(read: &super::Machine) -> bool {
    super::kit::fitted_in(read).kit.is_some()
}

/// What stands for the template in a move's outcome and record when the printer took up the file an earlier
/// `unadopt` kept.
const TAKEN_UP: &str = "the hardware file it had before";

/// Which file a printer was given, in words ("a copy of the template creality/k1c").
fn given(drafted: bool, template: &str) -> String {
    if drafted {
        "a hardware file drafted from its printer.cfg".to_string()
    } else if template == TAKEN_UP || template.is_empty() {
        format!("{TAKEN_UP} (kept as {KEPT}), taken up again")
    } else {
        format!("a copy of the template {template}")
    }
}

/// The one line a start or a `create` says of a printer's move to its own hardware file.
pub(super) fn said_of_move(m: &crate::machine::Machine, o: &Outcome, when: &str) -> String {
    let what = given(o.drafted, &o.template);
    let open = std::fs::read_to_string(m.dir.join(crate::hw::FILE))
        .ok()
        .and_then(|t| super::jsonc::parse(&t).ok())
        .filter(|d| super::review::is_draft(&d.value))
        .map(|d| super::review::open_items(&d.value))
        .unwrap_or(0);
    let kept = if m.dir.join(BEFORE).is_file() { format!(" The old file is kept as {BEFORE}.") } else { String::new() };
    let review = if open > 0 { format!(" {open} item(s) to look over: scribbler hw {} review.", m.id) } else { String::new() };
    let title = o.retitled.as_ref().map(|t| format!(" Its title is now \"{t}\".")).unwrap_or_default();
    if o.identical {
        format!(
            "hardware: {when} the printer was given its own hardware file ({}, format {FORMAT}), {what}. It describes the same machine as before, byte for byte{}.{title}{kept}{review} \
             To put the files back: scribbler hw {} unadopt",
            crate::hw::FILE,
            if o.retitled.is_some() { " apart from its title" } else { "" },
            m.id
        )
    } else {
        format!(
            "hardware: {when} the printer was given its own hardware file ({}, format {FORMAT}), {what} - the nearest match, marked as a draft. \
             It differs from the machine printer.cfg described in {} place(s): {}{}.{title}{kept}{review} To put the files back: scribbler hw {} unadopt",
            crate::hw::FILE,
            o.differences.len(),
            o.differences.first().cloned().unwrap_or_default(),
            if o.differences.len() > 1 { "; ..." } else { "" },
            m.id
        )
    }
}

/// At a start of a printer that has no format 3 hardware file yet (made by an earlier version: it followed its
/// printer.cfg, or had a format 1 file), once its printer.json is written the old way: the printer is given its
/// own hardware file, always (`adopt_by`) - and says so in one line. Its chips go on running as they do; the move
/// is in its record (`moves`, `hw ID history`) and `unadopt` puts the files back. A printer on its file already:
/// the K1 CFS kit of its settings moves into the file (`kit::move_in`). Nothing is done while the printer runs.
pub fn at_start(m: &mut crate::machine::Machine) -> Vec<String> {
    if super::adopted(&m.dir) && !m.running() {
        return super::kit::move_in(m);
    }
    if super::adopted(&m.dir) || m.running() || m.model()["controllers"] == "absent" {
        return Vec::new();
    }
    match adopt_by(m, false, By::Start) {
        Ok(o) => vec![said_of_move(m, &o, "at this start")],
        Err(e) => vec![format!(
            "hardware: this printer has no hardware file ({}, format {FORMAT}) and could not be given one: {e:#}",
            crate::hw::FILE
        )],
    }
}

/// What a printer's hardware file is titled when nothing else is asked: its template's title (the file's "from"),
/// else the title of its model's template, else the model's name.
fn title_of(file: &Value, model: &Value) -> Option<String> {
    let of = |t: &Value| t["machine"]["title"].as_str().map(str::to_string);
    file["from"]
        .as_str()
        .and_then(|id| library::get("printers", id))
        .and_then(of)
        .or_else(|| model["id"].as_str().and_then(template_for).and_then(|(_, t)| of(t)))
        .or_else(|| model["name"].as_str().map(str::to_string))
}

/// The title the description read from printer.cfg gave every printer ("Creality printer, from cfg-now/printer.cfg"),
/// which files made by earlier versions took over.
fn titled_by_config(title: &str) -> bool {
    title.starts_with("Creality printer, from ") && title.ends_with("printer.cfg")
}

/// At a start: a hardware file still titled by its printer's configuration path (`titled_by_config`) takes the
/// title a new printer of its model gets (`title_of`), once, with one line. Any other title is the printer's own.
pub(super) fn retitle_at_start(dir: &std::path::Path, model: &Value) -> Option<String> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok()?;
    let doc = super::jsonc::parse(&text).ok()?;
    let old = doc.value["title"].as_str().filter(|t| titled_by_config(t))?;
    let new = title_of(&doc.value, model)?;
    let changed = super::jsonc::set(&text, "title", &json!(new)).ok()?;
    super::run::save(dir, &changed).ok()?;
    Some(format!(
        "{}: the title \"{old}\" is now \"{new}\", the model's name, as new printers have it (change it freely in the file)",
        crate::hw::FILE
    ))
}

/// Puts a printer's files back as they were before it was given its own hardware file (`adopt_by`): its format 1
/// file is hardware.json again, its format 3 file and lock are kept beside (KEPT, KEPT_LOCK), how its chips run
/// goes back into its settings, and its printer.json is the one it had. Only while it is off. This is for going
/// back to an earlier version of this program: this version runs every printer from a hardware file, so its next
/// start gives the printer one again - the kept file, where that still describes the same machine.
pub fn unadopt(m: &mut crate::machine::Machine) -> anyhow::Result<Vec<String>> {
    if !super::adopted(&m.dir) {
        anyhow::bail!("this printer has no hardware file of its own yet: there is nothing to put back");
    }
    if m.running() {
        anyhow::bail!("Switch the printer off first (scribbler stop {}).", m.id);
    }
    let moved = moves(&m.dir).into_iter().next_back().filter(|e| e["moved"] == "to the template");
    if moved.is_none() && !m.dir.join(BEFORE).is_file() && !m.dir.join(super::LEGACY_JSON).is_file() {
        anyhow::bail!(
            "this printer was made on its hardware file: there is nothing older to put back. `scribbler hw {} undo` takes back the last change to the file; `scribbler hw {} history` lists them",
            m.id,
            m.id
        );
    }
    let mut lines = Vec::new();
    let chips = super::run::chips(&m.dir);
    // (the K1 CFS kit as the file's parts: a setting again)
    let kit_fitted = super::kit::of_printer(&m.dir);
    let file = m.dir.join(crate::hw::FILE);
    std::fs::rename(&file, m.dir.join(KEPT))?;
    let _ = std::fs::rename(m.dir.join(LOCK), m.dir.join(KEPT_LOCK));
    let had_before = std::fs::rename(m.dir.join(BEFORE), &file).is_ok();
    if !m.meta["settings"].is_object() {
        m.meta["settings"] = json!({});
    }
    // how its settings said the chips run when it moved: taken back as they were, word for word, where the file still has
    // the chips run so (else said anew from the file)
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
    m.save()?;
    // the printer.json it had when it moved
    let legacy = m.dir.join(super::LEGACY_JSON);
    let had_json = legacy.is_file() && std::fs::rename(&legacy, m.dir.join("printer.json")).is_ok();
    record(&m.dir, json!({"stamp": ms_now(), "moved": "back", "how": "by hand"}))?;
    lines.push(format!(
        "put back: the printer's files are as they were before it was given its own hardware file. Its {} is kept as {KEPT}{}{}",
        crate::hw::FILE,
        if had_before { format!(", its earlier format 1 file is {} again", crate::hw::FILE) } else { String::new() },
        if had_json { ", and its printer.json is the one it had then" } else { "" }
    ));
    lines.push(format!(
        "this version of scribbler runs every printer from a hardware file: at its next start (or with `scribbler hw {} adopt`) the printer is given one again - the kept file, where it still describes the same machine",
        m.id
    ));
    Ok(lines)
}

/// For `scribbler create` and the window's New printer, once the printer's first description is made from its
/// firmware's configuration: the printer is put on its own hardware file at once (`adopt_by`) - a copy of its
/// model's template where that is the machine the configuration describes, else the nearest file, marked as a
/// draft, with what differs said. `run`: how its chips are to run - "simulated", "emulated" or "mixed" (the
/// Hardware dial's words; mixed: the chips emulated); None: the default for new printers, every chip simulated
/// where that has been seen through a print, the printer's own computer emulated as always.
pub fn at_create(m: &mut crate::machine::Machine, run: Option<&str>, say: &dyn Fn(&str)) -> anyhow::Result<()> {
    if super::adopted(&m.dir) {
        // made on its template already (`from_template`: a printer with no configuration to compare with)
        if run.is_some_and(|r| !r.trim().is_empty()) {
            say(&format!("run=: this printer's chips start erased and emulated; once they are flashed: scribbler hw {} run CHIP|all emulated|simulated", m.id));
        }
        return Ok(());
    }
    let run = match run.map(|r| r.trim().to_ascii_lowercase()).as_deref() {
        None | Some("") => None,
        Some("simulated") => Some(crate::simchips::SIMULATED),
        Some("emulated") | Some("mixed") => Some(crate::simchips::EMULATED),
        Some(other) => anyhow::bail!("run={other}: emulated or mixed (the chips run the device's actual firmware in emulated processors: most accurate), or simulated (our own translation of the firmware into scribbler's engine: fast, only as accurate as our translation); the printer was made, with its chips emulated"),
    };
    if m.model()["controllers"] == "absent" {
        // (no controller chips are emulated for this model yet: there is no machine to describe)
        return Ok(());
    }
    let o = adopt_by(m, false, By::Create(run))?;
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
    if o.identical && !o.drafted {
        say(&format!(
            "hardware: the printer has its own {} (format {FORMAT}), a copy of the template {}: edit it by hand or with `scribbler hw {}`",
            crate::hw::FILE,
            o.template,
            m.id
        ));
    } else {
        say(&said_of_move(m, &o, "as it was made,"));
        for l in o.lines.iter().filter(|l| l.starts_with("  ")) {
            say(l);
        }
    }
    say(&format!("chips: {}; the printer's own computer emulated{}. To change: scribbler hw {} run CHIP|all emulated|simulated (or run=emulated when making a printer)",
                 chips.iter().map(|c| format!("{} {}", c.id, c.run)).collect::<Vec<_>>().join(", "),
                 if run.is_none() && all_simulated { " (the default for a new printer. Simulated: our own translation of the firmware's code into scribbler's engine - fast, only as accurate as our translation. Emulated: the device's actual firmware in an emulated processor - the most accurate, about a core per chip)" } else { "" }, m.id));
    Ok(())
}

/// For a printer made with no configuration to read - an erased eMMC that holds only a system
/// which installs Klipper at its first start (`ocfs`): its model's template becomes its own
/// hardware file at once. There is no printer.json to compare the template with; the template
/// is the printer. Its chips are emulated: they start erased, and a simulated chip is our model
/// of a program (`scribbler hw ID run ...` once the printer's system has flashed them).
pub fn from_template(m: &mut crate::machine::Machine, say: &dyn Fn(&str)) -> anyhow::Result<()> {
    from_template_as(m, true, say)
}

/// For a printer of a model whose machine is its template and nothing else (models.json
/// "hardware": "template" - a model brought up on the hardware file alone, which the older
/// reading of printer.cfg never knew): the template becomes the printer's own hardware file
/// when it is made, each chip running as the template says. `erased`: `from_template`'s case.
pub fn from_template_as(m: &mut crate::machine::Machine, erased: bool, say: &dyn Fn(&str)) -> anyhow::Result<()> {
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
            if erased {
                format!("Made from the template {id} by `scribbler create`, with no printer.cfg to read: the printer's storage held no")
            } else {
                format!("Made from the template {id} by `scribbler create`: this model's machine is its template, whatever the")
            },
            if erased {
                "Klipper configuration yet. Edit it by hand: it is checked at every start, and each problem is reported with its line."
                    .to_string()
            } else {
                "configuration says. Edit it by hand: it is checked at every start, and each problem is reported with its line.".to_string()
            },
            "The printer's printer.cfg is not read to build the machine and nothing writes it. (\"title\" is printer.json's name:".into(),
            "change it freely. A chip's \"run\" is how it runs: \"emulated\" - the device's actual firmware in an emulated processor,"
                .into(),
            "the most accurate - or \"simulated\" - our own translation of the firmware into scribbler's engine, fast and only as".into(),
            "accurate as our translation.)".into(),
        ],
    );
    let defs = Defs::library();
    let (read, _) = super::read_text(&text, &defs)?;
    for chip in read.chips.iter().filter(|_| erased) {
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
    m.meta["settings"]["preset_hardware"] = json!(if erased { "emulated" } else { "mixed" });
    m.save()?;
    say(&format!(
        "hardware: the printer has its own {} (format {FORMAT}), a copy of the template {id}: edit it by hand or with `scribbler hw {}`",
        crate::hw::FILE,
        m.id
    ));
    if !erased {
        let chips = super::run::chips(&m.dir).unwrap_or_default();
        say(&format!(
            "chips: {}; the printer's own computer emulated. To change: scribbler hw {} run CHIP|all emulated|simulated",
            chips.iter().map(|c| format!("{} {}", c.id, c.run)).collect::<Vec<_>>().join(", "),
            m.id
        ));
        return Ok(());
    }
    say(&format!("chips: {} emulated (erased until the printer's system flashes them); the printer's own computer emulated. Once flashed: scribbler hw {} run CHIP|all emulated|simulated",
                 read.chips.iter().map(|c| c.id.as_str()).collect::<Vec<_>>().join(", "), m.id));
    Ok(())
}
