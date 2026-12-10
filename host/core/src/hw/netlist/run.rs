//! How each controller chip runs - "emulated" (its firmware in an emulated processor) or
//! "simulated" (our model of it, `simchips`) - on a printer that runs from its hardware file:
//! the file says it (`"boards": {"main": {"chips": {"mcu": {"run": "simulated"}}}}`), and the
//! file alone. machine.json keeps no `chips=` / `chip.NAME=` for such a printer; the settings
//! of that name, the Hardware dial and `hw ID run` are ways to change the file, in place: the
//! one value is rewritten where it stands and every other byte of a hand-written file - its
//! comments, its layout - stays (`jsonc::set`).
//!
//! The printer's own computer (the host board) has no run mode: it is always emulated.
//!
//! A chip may be set simulated only where it can be (`simchips::can_simulate`), and on a model
//! where simulated chips have not been seen through a print only when that is asked for by name
//! (`--unproven`; the file then says "unproven": true beside it).

use super::{adopted, defs_of, jsonc, read_text, Chip, HISTORY};
use crate::machine::Machine;
use crate::simchips::{EMULATED, SIMULATED};
use serde_json::{json, Value};
use std::path::Path;

/// How many earlier texts of the file are kept.
const KEEP: usize = 20;

/// The chips of a printer's hardware file, each with how the file says it runs.
pub fn chips(dir: &Path) -> anyhow::Result<Vec<Chip>> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    // (the SoC's own core runs in an emulator of its own: no run mode of the controller chips)
    Ok(read_text(&text, &defs_of(dir))?.0.chips.into_iter().filter(|c| !c.core).collect())
}

/// The printer's settings as everything that asks "how does chip X run" reads them
/// (`simchips::kind`, the runner, the dials). A printer that follows its printer.cfg: its
/// settings as they are. One that runs from its hardware file: whatever machine.json may still
/// say of the chips is left out, and the file's run modes are put in their place - `chips` where
/// all chips run alike, `chip.NAME` for each otherwise. (A file that does not read: no chip is
/// simulated; its start says what is wrong with it.)
pub fn settings(m: &Machine) -> Value {
    let mut s = m.meta["settings"].clone();
    if !adopted(&m.dir) {
        return s;
    }
    // (the K1 CFS kit and the boxes on its cable, where the file has them)
    super::kit::settings_over(&m.dir, &mut s);
    if !s.is_object() {
        s = json!({});
    }
    let o = s.as_object_mut().unwrap();
    o.retain(|k, _| !crate::simchips::is_setting(k));
    let Ok(chips) = chips(&m.dir) else { return s };
    let simulated = chips.iter().filter(|c| c.run == SIMULATED).count();
    if chips.is_empty() {
    } else if simulated == chips.len() {
        o.insert("chips".into(), json!(SIMULATED));
    } else if simulated == 0 {
        // (emulated is what a chip is when nothing is said; said only for the dial that was turned to it)
        if o.get("preset_hardware").and_then(Value::as_str) == Some(EMULATED) {
            o.insert("chips".into(), json!(EMULATED));
        }
    } else {
        for c in &chips {
            o.insert(format!("chip.{}", c.id), json!(c.run));
        }
    }
    // (a chip simulated with the dictionary of a chosen file: `simchips::dict_of` reads it here as on any printer)
    for c in chips.iter().filter(|c| c.run == SIMULATED) {
        if let Some(d) = &c.dict {
            o.insert(crate::simchips::dict_key(&c.id), json!(d));
        }
    }
    s
}

pub(crate) fn history_files(dir: &Path) -> Vec<std::path::PathBuf> {
    let mut files: Vec<_> = std::fs::read_dir(dir.join(HISTORY))
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.extension().is_some_and(|e| e == "json"))
        .collect();
    files.sort();
    files
}

/// Keeps a text of the file in hw-history/ unless it is the newest one there already; the
/// newest `KEEP` stay.
fn remember(dir: &Path, text: &str) -> std::io::Result<()> {
    let files = history_files(dir);
    if files.last().and_then(|f| std::fs::read_to_string(f).ok()).as_deref() == Some(text) {
        return Ok(());
    }
    std::fs::create_dir_all(dir.join(HISTORY))?;
    let mut stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis()).unwrap_or(0);
    while dir.join(HISTORY).join(format!("{stamp:015}.json")).exists() {
        stamp += 1;
    }
    std::fs::write(dir.join(HISTORY).join(format!("{stamp:015}.json")), text)?;
    for old in files.iter().rev().skip(KEEP - 1) {
        let _ = std::fs::remove_file(old);
    }
    Ok(())
}

/// At a start: the file as it is now goes into the history if it is not what was saved last (it
/// was edited by hand since). Nothing here can stop a start.
pub fn notice_hand_edit(dir: &Path) {
    if let Ok(text) = std::fs::read_to_string(dir.join(crate::hw::FILE)) {
        let _ = remember(dir, &text);
    }
}

/// Writes the printer's hardware file: the text it had goes into the history first, the new
/// one is put in place whole (through a new file), and into the history too.
pub fn save(dir: &Path, text: &str) -> anyhow::Result<()> {
    let file = dir.join(crate::hw::FILE);
    if let Ok(old) = std::fs::read_to_string(&file) {
        if old == text {
            return Ok(());
        }
        remember(dir, &old)?;
    }
    let tmp = dir.join(format!("{}.new", crate::hw::FILE));
    std::fs::write(&tmp, text)?;
    std::fs::rename(&tmp, &file)?;
    remember(dir, text)?;
    Ok(())
}

/// "simulated" or "emulated" as a person may write it (a setting taken away: emulated, what a
/// chip is when nothing is said).
pub fn kind_of(v: &Value) -> Option<&'static str> {
    match v {
        Value::Null => Some(EMULATED),
        _ => match v.as_str().map(|v| v.trim().to_ascii_lowercase()).as_deref() {
            Some("simulated" | "simulation" | "sim") => Some(SIMULATED),
            Some("emulated" | "emulation" | "firmware") => Some(EMULATED),
            _ => None,
        },
    }
}

/// The text with the chips' run mode set (`which`: a chip as the printer or Klipper names it;
/// None: every chip), and one line for each chip changed. Only the values are touched.
/// `mcus`: the description's chips (what `simchips::can_simulate` judges by); `proven`: simulated
/// chips have been seen through a print on this printer's model; `unproven_ok`: asked for by name.
/// The chips `which` names (a chip as the printer or Klipper names it; None: every controller chip).
fn targets<'a>(chips: &'a [Chip], which: Option<&str>) -> anyhow::Result<Vec<&'a Chip>> {
    let names: Vec<String> = chips.iter().map(|c| c.id.clone()).collect();
    let targets: Vec<&Chip> = match which {
        // (all: the controller chips - the SoC's own core runs in an emulator of its own)
        None => chips.iter().filter(|c| !c.core).collect(),
        Some(asked) => {
            let short = match asked {
                "leveling_mcu" | "bed_mcu" => "bed",
                n => n.strip_suffix("_mcu").unwrap_or(n),
            };
            match chips.iter().find(|c| c.id == asked).or_else(|| chips.iter().find(|c| c.id == short)) {
                Some(c) => vec![c],
                None => anyhow::bail!("this printer's chips are {} (its own computer is always emulated)", names.join(", ")),
            }
        }
    };
    if targets.is_empty() {
        anyhow::bail!("this printer's hardware file has no controller chips");
    }
    Ok(targets)
}

#[expect(clippy::too_many_arguments, reason = "an options struct would change all ten callers and no behaviour")]
pub fn set_in_text(
    text: &str,
    chips: &[Chip],
    mcus: &Value,
    which: Option<&str>,
    kind: &str,
    proven: bool,
    unproven_ok: bool,
    how_to: &str,
) -> anyhow::Result<(String, Vec<String>)> {
    let targets = targets(chips, which)?;
    let mut out = text.to_string();
    let mut lines = Vec::new();
    for c in targets {
        if kind != SIMULATED {
            let entry = mcus.as_array().into_iter().flatten().find(|e| e["name"] == c.id.as_str()).cloned().unwrap_or(Value::Null);
            if crate::simchips::chip_simulated_only(&entry) {
                // (all chips: this one stays as it is; this one by name: refused)
                if which.is_some() {
                    anyhow::bail!("chip {} has no program of its own to run (none is published): it can only be simulated", c.id);
                }
                lines.push(format!("chip {}: {SIMULATED}, as it has to be (it has no program of its own to run)", c.id));
                continue;
            }
        }
        if kind == SIMULATED {
            let entry = mcus.as_array().into_iter().flatten().find(|e| e["name"] == c.id.as_str()).cloned().unwrap_or(Value::Null);
            crate::simchips::can_simulate(&entry).map_err(|e| anyhow::anyhow!(e))?;
            if !proven && !unproven_ok {
                anyhow::bail!("simulated chips have not been seen through a print on this model yet. To try one anyway: {how_to}");
            }
        }
        let path = c.path();
        out = jsonc::set(&out, &format!("{path}.run"), &json!(kind)).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
        if kind == SIMULATED && !proven {
            out = jsonc::set(&out, &format!("{path}.unproven"), &json!(true)).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
        }
        let line = jsonc::parse(&out)
            .ok()
            .and_then(|d| d.line(&format!("{path}.run")))
            .map(|l| format!(" ({}:{l})", crate::hw::FILE))
            .unwrap_or_default();
        lines.push(if c.run == kind {
            format!("chip {}: {kind} already{line}", c.id)
        } else {
            format!("chip {}: {kind} (it was {}){line}", c.id, c.run)
        });
        if kind == SIMULATED {
            let entry = mcus.as_array().into_iter().flatten().find(|e| e["name"] == c.id.as_str()).cloned().unwrap_or(Value::Null);
            if let Some(gaps) = crate::simchips::model_gaps(&entry) {
                lines.push(format!("  {gaps}"));
            }
        }
    }
    Ok((out, lines))
}

/// Sets how the chips of a printer on its hardware file run, in the file, in place. What was
/// done, a line a chip, and when it takes effect. `dict`: simulated with the dictionary of this
/// firmware file (one chip; `simdict`); without it a simulated chip speaks by its own program's.
pub fn set(m: &Machine, which: Option<&str>, kind: &str, unproven_ok: bool, dict: Option<&Path>) -> anyhow::Result<Vec<String>> {
    if !adopted(&m.dir) {
        anyhow::bail!("{}", crate::hw::no_file(&m.id));
    }
    let done = set_file(m, which, kind, unproven_ok, dict);
    // (a copy no chip speaks by any more - or one taken for a change that was then not written - goes)
    m.tidy_chip_dicts();
    done
}

fn set_file(m: &Machine, which: Option<&str>, kind: &str, unproven_ok: bool, dict: Option<&Path>) -> anyhow::Result<Vec<String>> {
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let l = super::lowered(&m.dir, &m.dir.join("cfg-now"))?;
    // (a chip with no program of its own, models.json "simulated_only": marked, so that it is never set emulated)
    let mut desc = l.out.description.clone();
    crate::simchips::mark_simulated_only(&mut desc, &m.model(), &m.dir);
    let mcus = &desc["mcus"];
    let how_to = format!(
        "scribbler hw {} run {} simulated{} --unproven",
        m.id,
        which.unwrap_or("all"),
        if dict.is_some() { " dict=FILE" } else { "" }
    );
    let (mut new, mut lines) =
        set_in_text(&text, &l.machine.chips, mcus, which, kind, crate::simchips::by_hand(&m.model()), unproven_ok, &how_to)?;
    let targets = targets(&l.machine.chips, which)?;
    // (a chip that can only be simulated is no choice: nothing to say of it)
    let chosen = |c: &&Chip| {
        let entry = mcus.as_array().into_iter().flatten().find(|e| e["name"] == c.id.as_str()).cloned().unwrap_or(Value::Null);
        !crate::simchips::chip_simulated_only(&entry)
    };
    if let Some(note) = crate::simchips::taken_off_note(&m.model()).filter(|_| kind == SIMULATED && targets.iter().any(chosen)) {
        lines.push(note);
    }
    if dict.is_some() && (kind != SIMULATED || which.is_none() || targets.len() != 1) {
        anyhow::bail!(
            "dict= goes with one chip set simulated (hw {} run CHIP simulated dict=FILE): each chip's dictionary is of its own program",
            m.id
        );
    }
    for c in &targets {
        let entry = mcus.as_array().into_iter().flatten().find(|e| e["name"] == c.id.as_str()).cloned().unwrap_or(Value::Null);
        let path = format!("{}.dict", c.path());
        match dict {
            // simulated with the dictionary of a chosen file: checked, a copy kept in the printer's folder, the file says it
            Some(file) => {
                let rel = crate::simdict::take(&m.dir, &entry, file).map_err(|e| anyhow::anyhow!(e))?;
                new = super::jsonc::set(&new, &path, &json!(rel)).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
                lines.push(format!(
                    "  {} (a copy is kept in the printer's folder, {rel}); the printer's disk and the chip's flash are not changed",
                    crate::simdict::said(&rel)
                ));
            }
            None => {
                // simulated by its own program's dictionary: said now if there is none
                if kind == SIMULATED {
                    crate::simdict::own_check(&m.dir, &entry).map_err(|e| anyhow::anyhow!(e))?;
                }
                if super::jsonc::parse(&new).is_ok_and(|d| d.spans.contains_key(&path)) {
                    new = super::jsonc::remove_member(&new, &path).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
                    lines.push(format!(
                        "  chip {}: the chosen dictionary is no longer used{}",
                        c.id,
                        if kind == SIMULATED { " - it speaks by its own program's again" } else { "" }
                    ));
                }
            }
        }
    }
    // (what is written reads as a machine, or nothing is written)
    read_text(&new, &defs_of(&m.dir))?;
    if new != text {
        save(&m.dir, &new)?;
        lines.push(if m.running() {
            format!("from the printer's next start: stop it and start it whole (scribbler stop {0}; scribbler start {0})", m.id)
        } else {
            "from the printer's next start".to_string()
        });
    }
    Ok(lines)
}

/// The text with an "enabled" flag set: false is written; enabled again, the flag is taken out
/// (fitted is what a thing is when nothing is said), so that the file is what it was before.
fn flag(text: &str, path: &str, on: bool) -> anyhow::Result<String> {
    let has = super::jsonc::parse(text).is_ok_and(|d| d.spans.contains_key(path));
    match (on, has) {
        (true, true) => super::jsonc::remove_member(text, path),
        (true, false) => Ok(text.to_string()),
        (false, _) => super::jsonc::set(text, path, &Value::Bool(false)),
    }
    .map_err(|e| anyhow::anyhow!("hardware.json: {e}"))
}

/// `hw ID enable|disable PART`: the part stays in the file, with everything written of it, and is
/// built into the machine or not (`"enabled"`). Nothing is written unless the file then still
/// compiles to a machine today's runtime takes (what the printer's firmware then does without the
/// part - Klipper without a motor or a thermistor - is the printer's, as with the part unplugged).
pub fn enable(m: &Machine, part: &str, on: bool) -> anyhow::Result<Vec<String>> {
    if !adopted(&m.dir) {
        anyhow::bail!("{}", crate::hw::no_file(&m.id));
    }
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let doc = super::jsonc::parse(&text).map_err(|e| anyhow::anyhow!("hardware.json:{}  {}", e.line, e.what))?;
    let defs = defs_of(&m.dir);
    let when = if m.running() {
        format!("from the printer's next start: stop it and start it whole (scribbler stop {0}; scribbler start {0})", m.id)
    } else {
        "from the printer's next start".to_string()
    };
    // a board ("main") or one of a board's chips ("main.mcu"): everything on it goes with it
    let (board, chip) = part.split_once('.').map(|(b, c)| (b, Some(c))).unwrap_or((part, None));
    if doc.value["parts"].get(part).is_none() && doc.value["boards"].get(board).is_some() {
        let b = &doc.value["boards"][board];
        let is = b["is"].as_str().unwrap_or("?");
        let def = defs.board(b);
        let path = match chip {
            None => format!("boards.{board}.enabled"),
            Some(c) => {
                let chips: Vec<&str> =
                    def.into_iter().flat_map(|d| d["chips"].as_array().into_iter().flatten()).filter_map(|c| c["id"].as_str()).collect();
                if !chips.contains(&c) {
                    anyhow::bail!(
                        "board {board} ({is}) has no chip \"{c}\": {}",
                        if chips.is_empty() {
                            "it has no controller chips (it is the printer's own computer)".to_string()
                        } else {
                            chips.join(", ")
                        }
                    );
                }
                format!("boards.{board}.chips.{c}.enabled")
            }
        };
        let what = match chip {
            Some(c) => format!("chip {c} of board {board}"),
            None => format!("board {board}"),
        };
        if chip.is_none() && def.is_some_and(|d| !d["host"].is_null()) {
            anyhow::bail!("board {board} ({is}) is the printer's own computer: it cannot be disabled - nothing would run without it. The boards and parts connected to it can be.");
        }
        if super::jsonc::at(&doc.value, &path).as_bool().unwrap_or(true) == on {
            return Ok(vec![format!("{what}: {} already", if on { "enabled" } else { "disabled" })]);
        }
        let new = flag(&text, &path, on)?;
        let l = super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &new).map_err(|e| {
            anyhow::anyhow!("{what} was NOT {}: the machine could not be built so - {e:#}", if on { "enabled" } else { "disabled" })
        })?;
        save(&m.dir, &new)?;
        let mut out = Vec::new();
        if on {
            out.push(format!("{what}: enabled - built into the machine again, with everything on it, as written"));
        } else {
            let off = l.machine.off.iter().find(|o| o.board == board && o.chip.as_deref() == chip);
            let (chips, parts) = off.map(|o| (o.chips.clone(), o.parts.clone())).unwrap_or_default();
            out.push(format!("{what}: disabled - it stays in the file with all that is written of it, and is not built into the machine (as if unplugged); back with `scribbler hw {} enable {part}`", m.id));
            out.push(format!(
                "  with it go: {} ({}), and the {} part(s) on {}: {}",
                if chips.len() == 1 { "its chip" } else { "its chips" },
                chips.join(", "),
                parts.len(),
                if chips.len() == 1 { "it" } else { "them" },
                if parts.is_empty() { "none".to_string() } else { parts.join(", ") }
            ));
            out.push(format!("  the firmware is not told: Klipper will look for {} on {} serial line, find nothing, and report it (as with the board unplugged)", chips.join(", "), if chips.len() == 1 { "its" } else { "their" }));
        }
        out.push(when);
        return Ok(out);
    }
    let Some(p) = doc.value["parts"].get(part) else {
        let names: Vec<String> = doc.value["parts"].as_object().map(|p| p.keys().cloned().collect()).unwrap_or_default();
        let boards: Vec<String> = doc.value["boards"].as_object().map(|p| p.keys().cloned().collect()).unwrap_or_default();
        anyhow::bail!(
            "the hardware file has no part \"{part}\": {}; its boards (BOARD, or BOARD.CHIP for one chip): {}",
            names.join(", "),
            boards.join(", ")
        );
    };
    if p["enabled"].as_bool().unwrap_or(true) == on {
        return Ok(vec![format!("{part}: {} already", if on { "enabled" } else { "disabled" })]);
    }
    let new = flag(&text, &format!("parts.{part}.enabled"), on)?;
    // (what is written must still be a machine that can run)
    if let Err(e) = super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &new) {
        anyhow::bail!("{part} was NOT {}: the machine could not be built without it - {e:#}", if on { "enabled" } else { "disabled" });
    }
    save(&m.dir, &new)?;
    Ok(vec![
        if on {
            format!("{part}: enabled - built into the machine again, as written")
        } else {
            format!("{part}: disabled - it stays in the file with all that is written of it, and is not built into the machine (as if not fitted); back with `scribbler hw {} enable {part}`", m.id)
        },
        when,
    ])
}

/// `scribbler set ID chips=...` / `chip.NAME=...` on a printer that runs from its hardware file:
/// an alias that edits the file (nothing of it goes into machine.json).
pub fn set_by_setting(m: &Machine, key: &str, value: &Value) -> anyhow::Result<Vec<String>> {
    let (kind, dict) = match kind_of(value) {
        // (chip.NAME.dict=null: the chosen dictionary goes - the chip speaks by its own program's again)
        Some(_) if key.ends_with(".dict") && value.is_null() => (SIMULATED, None),
        Some(kind) => (kind, None),
        None => crate::simchips::parse_setting(key, value).map_err(|_| anyhow::anyhow!("{key}: emulated (the device's actual firmware in an emulated processor: the most accurate, about a core per chip), simulated (our own translation of the firmware into scribbler's engine: fast, only as accurate as our translation), or \"simulated dict=FILE\" (simulated, speaking by the dictionary of the firmware file FILE)"))?,
    };
    let which = key.strip_prefix("chip.").map(|w| w.strip_suffix(".dict").unwrap_or(w));
    if which.is_none() && key != "chips" {
        anyhow::bail!("{key}: chips=... for all chips, chip.NAME=... for one");
    }
    let mut lines = set(m, which, kind, false, dict.as_deref().map(Path::new)).map_err(|e| anyhow::anyhow!("{key}: {e:#}"))?;
    lines.insert(0, format!("{key}: this printer runs from its {}, which says how each chip runs: changed there", crate::hw::FILE));
    Ok(lines)
}
