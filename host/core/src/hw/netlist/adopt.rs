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

/// Who asks for the printer's own file.
#[derive(Clone, Copy, PartialEq)]
enum By {
    /// `scribbler hw ID adopt`: an existing printer; its chips run as its settings say now
    Adopt,
    /// `scribbler create`: a new printer; its chips run as `run` says (None: the default for new
    /// printers - simulated wherever that has been seen through a print, else emulated)
    Create(Option<&'static str>),
}

/// One candidate for the printer's file, compiled: the text, the definitions it was read with,
/// the machine, the description with what `prepare` adds, and what there is to say of it.
struct Candidate {
    text: String,
    defs: Defs,
    read: super::Machine,
    made: Value,
    notes: Vec<String>,
}

fn candidate(m: &crate::machine::Machine, text: String, defs: Defs, now: &std::path::Path) -> anyhow::Result<Candidate> {
    // through the text, as a start will read it
    let (read, issues) = super::read_text(&text, &defs)?;
    let cfg = now.is_file().then(|| crate::cfg::read(&now)).filter(|c| !c.is_empty());
    let out = bridge::lower(&read, &defs, Some(&m.dir.join("fw")), cfg.as_ref())
        .map_err(|refused| anyhow::anyhow!("today's runtime cannot run the template's machine:\n{}", refused.join("\n")))?;
    let (mut made, mut guesses) = (out.description.clone(), out.guesses.clone());
    m.describe_rest_from(&mut made, &mut guesses, now);
    let mut notes: Vec<String> = issues.iter().map(|i| format!("note: {}", i.say())).collect();
    notes.extend(out.from_firmware.iter().map(|f| format!("from the firmware: {f}")));
    notes.extend(bridge::calibration_line(&out.calibration).map(|l| format!("calibration: {l}")));
    notes.extend(out.report.iter().map(|r| format!("not carried (as today): {r}")));
    Ok(Candidate { text, defs, read, made, notes })
}

/// Moves a printer to its model's template, if the bridge then reproduces its printer.json:
/// the one a start would write now (written anew here, as a start does, while the printer is
/// off; a running printer's is that of its start). Its chips go on running as they do: what the
/// settings `chips=` / `chip.NAME=` say is written into the file, and taken out of machine.json.
pub fn adopt(m: &mut crate::machine::Machine, dry_run: bool) -> anyhow::Result<Outcome> {
    adopt_by(m, dry_run, By::Adopt)
}

fn adopt_by(m: &mut crate::machine::Machine, dry_run: bool, by: By) -> anyhow::Result<Outcome> {
    if super::adopted(&m.dir) {
        anyhow::bail!("this printer runs from its {} already", crate::hw::FILE);
    }
    let model = m.meta["model"].as_str().unwrap_or("").to_string();
    let Some((id, template)) = template_for(&model) else {
        anyhow::bail!(
            "there is no template for the model \"{model}\" yet: the printer stays as it is (Legacy: it follows its printer.cfg)"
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
        lines.push("compared with printer.json as a start would write it now (made anew from the printer's configuration and settings, beside the printer: nothing of the printer was written)".into());
    } else if !m.running() && by == By::Adopt {
        m.prepare().map_err(|e| anyhow::anyhow!("the printer's description could not be made as a start would make it: {e:#}"))?;
        lines.push("compared with printer.json as a start writes it now (made anew from the printer's configuration and settings)".into());
    }
    let Some(has) = fresh.or_else(|| std::fs::read(m.dir.join("printer.json")).ok()) else {
        anyhow::bail!("this printer has no printer.json to compare with");
    };
    let has_value: Value = serde_json::from_slice(&has)?;
    // (today's description is titled by the configuration's path; the title is the printer's to change afterwards)
    let title = has_value["name"].as_str();
    let how = if by == By::Adopt { format!("`scribbler hw {} adopt`", m.id) } else { "`scribbler create`".to_string() };
    let from_template = text_of(
        &machine_from(&id, template, title),
        &[
            format!("The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {FORMAT})."),
            format!("Made from the template {id} by {how}. Edit it by hand: it is checked at every start,"),
            "and what is wrong is said with its line. The printer's printer.cfg is not read to build the machine and".into(),
            "nothing writes it. (\"title\" is printer.json's name: change it freely. A chip's \"run\" is how it runs:".into(),
            "\"emulated\" - the device's actual firmware in an emulated processor, the most accurate - or \"simulated\" -".into(),
            "our own translation of the firmware into scribbler's engine, fast and only as accurate as our translation.)".into(),
        ],
    );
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
    lines.extend(c.notes.iter().cloned());
    if !identical {
        lines.push(format!("NOT adopted: the template {id} does not give this printer's printer.json. Nothing was changed. What differs:"));
        for l in differences(&has_value, &c.made) {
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
        lines.push("The printer stays as it is (Legacy: it follows its printer.cfg).".into());
        return Ok(Outcome { identical, switched: false, lines });
    }
    lines.push(format!("the template {id} gives this printer's printer.json byte for byte ({} bytes)", has.len()));
    // how each chip runs: into the file
    let proven = crate::simchips::proven(&m.model());
    let mut text = c.text.clone();
    for chip in c.read.chips.iter().filter(|c| !c.core) {
        let entry = c.made["mcus"].as_array().into_iter().flatten().find(|e| e["name"] == chip.id.as_str()).cloned().unwrap_or(Value::Null);
        let can = crate::simchips::can_simulate(&entry);
        let kind = match by {
            By::Adopt => crate::simchips::kind(&m.meta["settings"], &chip.id),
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
            if !proven && by != By::Adopt {
                anyhow::bail!("simulated chips have not been seen through a print on this model yet: the printer is made with its chips emulated; `scribbler hw {} run all simulated --unproven` tries them", m.id);
            }
        }
        // (a printer set to simulated by hand on such a model was asked for: the file says so)
        let (new, said) = super::run::set_in_text(&text, std::slice::from_ref(chip), &c.made["mcus"], None, kind, proven, true, "")?;
        text = new;
        lines.extend(said.iter().map(|_| format!("chip {}: {kind}{}", chip.id, if by == By::Adopt { ", as it runs now" } else { "" })));
    }
    if dry_run {
        lines.push("dry run: the printer was not switched".into());
        return Ok(Outcome { identical, switched: false, lines });
    }
    let (read, _) = super::read_text(&text, &c.defs)?;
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
    }
    m.save()?;
    lines.push(format!("adopted: from its next start the printer runs from {} ({} parts on {} board(s)); its printer.cfg is no longer what builds the machine",
                       file.display(), read.parts.len(), read.uses.iter().filter(|u| u.starts_with("boards/")).count()));
    lines.push(format!("back to following its printer.cfg: scribbler hw {} unadopt", m.id));
    Ok(Outcome { identical, switched: true, lines })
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
    let file = m.dir.join(crate::hw::FILE);
    std::fs::rename(&file, m.dir.join(KEPT))?;
    let had_lock = std::fs::rename(m.dir.join(LOCK), m.dir.join(KEPT_LOCK)).is_ok();
    let had_before = std::fs::rename(m.dir.join(BEFORE), &file).is_ok();
    if !m.meta["settings"].is_object() {
        m.meta["settings"] = json!({});
    }
    let s = m.meta["settings"].as_object_mut().unwrap();
    s.retain(|k, _| !crate::simchips::is_setting(k));
    match &chips {
        Ok(chips) => {
            let simulated: Vec<&super::Chip> = chips.iter().filter(|c| c.run == crate::simchips::SIMULATED).collect();
            if !chips.is_empty() && simulated.len() == chips.len() {
                s.insert("chips".into(), json!(crate::simchips::SIMULATED));
            } else {
                for c in &simulated {
                    s.insert(format!("chip.{}", c.id), json!(crate::simchips::SIMULATED));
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
            lines.extend(differences(&b, &a).iter().map(|l| format!("  {}", l.replace("the hardware file gives", "printer.cfg gives").replace("the printer has", "the hardware file gave"))));
        }
        _ => lines.push("(there was no printer.json to compare with)".into()),
    }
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
    match adopt_by(m, false, By::Create(run)) {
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
            "there is no hardware template for the model \"{model}\": a printer without a Klipper configuration cannot be made of it"
        );
    };
    let mut text = text_of(
        &machine_from(&id, template, m.meta["name"].as_str()),
        &[
            format!("The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {FORMAT})."),
            format!("Made from the template {id} by `scribbler create`, with no printer.cfg to read: the printer's storage held no"),
            "Klipper configuration yet. Edit it by hand: it is checked at every start, and what is wrong is said with its line.".into(),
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
