//! A printer's hardware against its printer.cfg - read only. Nothing here (nor anywhere else in
//! this program) writes the printer's configuration: the owner's rule of 2026-12-04, and
//! decision 1 of ~/scribbler-work/src/hw-model-design.md.
//!
//! - `export`: the lines printer.cfg would need to say what the hardware says - the sections of
//!   added parts, the pins of stock parts that moved, the sections of parts taken out, the lines
//!   of fitted parts (machine.json's "mods") - as text to paste or as a unified diff against the
//!   printer's configuration as it is now. The text goes to a file on this computer or to the
//!   screen; the user applies it (the Files tab, Mainsail/Fluidd, adb push), as on a real printer.
//! - `leftovers`: what earlier versions of this program wrote into a printer's configuration
//!   (blocks of lines, lines commented out, `printer.cfg.hw-STAMP` backups beside it). Reported,
//!   never "cleaned up": that would be a write too.
//! - `change`, `view`: the machine file's edits and what the window's Hardware page shows.

use super::klipper;
use crate::adbfiles;
use crate::machine::Machine;
use anyhow::{bail, Context, Result};
use indexmap::IndexMap;
use serde_json::{json, Value};

/// The folder, in a printer's own folder on this computer, where earlier versions of this
/// program kept the configuration files as they were before each time they wrote printer.cfg
/// (each a folder named by its time). Only listed now: `backups`.
pub const BACKUPS: &str = "hw-backups";

/// How the configuration can be reached now.
#[derive(Debug, Clone, PartialEq)]
pub enum Via {
    /// the printer is on: through our adb, in this folder of the printer
    Adb(String),
    /// the printer is off: its storage
    Offline,
    /// neither: why
    No(String),
}

impl Via {
    pub fn name(&self) -> &'static str {
        match self {
            Via::Adb(_) => "adb",
            Via::Offline => "offline",
            Via::No(_) => "none",
        }
    }
}

pub fn via(m: &Machine) -> Via {
    if m.running() {
        let Some(dir) = adbfiles::places(m).into_iter().find(|(what, _)| what == "Klipper configuration").map(|(_, p)| p) else {
            return Via::No("the printer is on, and where its Klipper configuration is on it is not known for this board".into());
        };
        if m.meta["settings"]["adb"] != true && m.meta["settings"]["adb"].as_str().is_none_or(|s| s.is_empty()) {
            return Via::No("the printer is on and was made without adb, so its configuration cannot be read while it runs".into());
        }
        return Via::Adb(dir);
    }
    Via::Offline
}

/// The configuration's files (printer.cfg and the .cfg files beside it), as the printer has them now.
pub fn read(m: &Machine, via: &Via) -> Result<IndexMap<String, String>> {
    match via {
        Via::Adb(dir) => {
            let c = crate::adb::Connection::to(m).context("the printer's adb")?;
            let listing = adbfiles::list(&c, dir)?;
            let mut s = adbfiles::Sync::open(&c)?;
            let mut out = IndexMap::new();
            let mut names: Vec<String> = listing
                .entries
                .iter()
                .filter(|e| e.is_file() || e.is_link())
                .map(|e| e.name.clone())
                .filter(|n| n.ends_with(".cfg") && !n.strip_prefix("printer-").is_some_and(|r| r.starts_with(|c: char| c.is_ascii_digit())))
                .collect();
            names.sort_by_key(|n| n != "printer.cfg");
            for n in names {
                let mut buf = Vec::new();
                if s.recv(&adbfiles::join(dir, &n), &mut buf, &mut |_| true).is_ok() {
                    out.insert(n, String::from_utf8_lossy(&buf).to_string());
                } else {
                    s = adbfiles::Sync::open(&c)?;
                }
            }
            s.quit();
            if !out.contains_key("printer.cfg") {
                bail!("{dir}/printer.cfg is not on the printer");
            }
            Ok(out)
        }
        Via::Offline => {
            let (files, own) = m.read_config();
            if !own && m.config_last_seen().contains_key("printer.cfg") {
                // (it has run: a start read its configuration - the Creator 5 keeps it where this program does not read while it is off)
                bail!("this printer's configuration is not in the folder this program reads out of its storage while it is off; it can be read while the printer runs");
            }
            if !own {
                bail!("this printer has not been started yet, so it has no configuration of its own: start it once (until Klipper is ready), switch it off, and try again");
            }
            Ok(files)
        }
        Via::No(why) => bail!("{why}"),
    }
}

/// Pins the configuration uses (any key's value, in the files Klipper reads; sections commented
/// out not) and the pins the chips' firmware keeps for itself, as machine-file references.
pub fn taken(m: &Machine, hw: &Value, files: &IndexMap<String, String>) -> Vec<String> {
    let names = klipper::Names::of(hw, files);
    let mut out = Vec::new();
    let read = klipper::included(files);
    for text in files.iter().filter(|(n, _)| read.contains(n)).map(|(_, t)| t) {
        for line in text.split('\n') {
            if line.starts_with("#*#") {
                break;
            }
            let line = line.split('#').next().unwrap_or("");
            if line.trim_start().starts_with('[') {
                continue;
            }
            let Some(at) = line.find([':', '=']) else { continue };
            let value = line[at + 1..].replace(": ", ":");
            for word in value.split([',', ' ', '\t']) {
                if let Some((r, _)) = names.pin_ref(word) {
                    out.push(r);
                }
            }
        }
    }
    for c in m.chip_table() {
        let k = c["cfg_name"].as_str().unwrap_or("mcu");
        for p in c["reserved"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            if let Some((r, _)) = names.pin_ref(&if k == "mcu" { p.to_string() } else { format!("{k}:{p}") }) {
                out.push(r);
            }
        }
    }
    out.sort();
    out.dedup();
    out
}

/// The configuration with the lines of the printer's fitted parts (machine.json's "mods") in
/// printer.cfg, as `Machine::prepare` adds them on this computer for the simulated machine's
/// description: their pins are taken on the simulated printer whether or not the printer's own
/// printer.cfg has the lines.
fn with_fitted(m: &Machine, files: &IndexMap<String, String>) -> IndexMap<String, String> {
    let mut out = files.clone();
    if let Some(text) = out.get_mut("printer.cfg") {
        for (id, values) in m.meta["mods"].as_object().into_iter().flatten() {
            if let Some(f) = crate::mods::by_id(id).filter(|f| f.available()) {
                *text = f.apply(text, values);
            }
        }
    }
    out
}

/// The printer's configuration as it is now, read only, and where it was read: through adb
/// while it runs, out of its storage while it is off; where neither can be done, as the last
/// start read it (or, for a printer never started, the firmware's).
pub fn current(m: &Machine) -> Result<(IndexMap<String, String>, String)> {
    let via = via(m);
    match read(m, &via) {
        Ok(f) => Ok((
            f,
            match via {
                Via::Adb(_) => "read from the running printer, through adb".to_string(),
                _ => "read from the printer's storage (it is off)".to_string(),
            },
        )),
        Err(e) => {
            let seen = m.config_last_seen();
            if seen.contains_key("printer.cfg") {
                return Ok((seen, format!("as the printer's last start read it (it cannot be read now: {e:#})")));
            }
            let (firmware, _) = m.read_config();
            if firmware.contains_key("printer.cfg") && !m.running() {
                return Ok((firmware, "the firmware's own configuration (this printer has not been started yet)".to_string()));
            }
            Err(e)
        }
    }
}

/// The lines for the printer's configuration: what would have to change in which files for
/// printer.cfg to say what the hardware says. Made on this computer; nothing is written anywhere
/// by making it.
#[derive(Debug, Clone, Default)]
pub struct Export {
    /// where the configuration was read
    pub source: String,
    /// the files that would change: as they are, and as they would be
    pub before: IndexMap<String, String>,
    pub after: IndexMap<String, String>,
    /// what changes, in words
    pub changes: Vec<String>,
    /// parts whose sections this program does not know: nothing exported for them
    pub left: Vec<String>,
    pub notes: Vec<String>,
}

/// The export for a configuration (`files`: printer.cfg and the files beside it), the fitted
/// parts of machine.json's "mods" (`fitted`) and - for a printer that runs from its machine file -
/// that file (`hw`).
pub fn export_of(files: &IndexMap<String, String>, fitted: &serde_json::Map<String, Value>, hw: Option<&Value>) -> Export {
    let mut e = Export::default();
    let mut now = files.clone();
    if let Some(text) = files.get("printer.cfg") {
        let mut new = text.clone();
        for (id, values) in fitted {
            let Some(f) = crate::mods::by_id(id).filter(|f| f.available()) else { continue };
            let with = f.apply(&new, values);
            if with != new {
                e.changes.push(format!("{id} ({}): its lines added (printer.cfg)", f.name));
                for (file, url) in f.klippy_files {
                    e.notes.push(format!("{id}: its section needs Klipper's module {file}, which the maker's firmware may leave out; scribbler does not add files to the printer's Klipper - \
                                          put it into the printer's klippy/extras yourself if Klipper says the section is unknown ({url})"));
                }
            }
            new = with;
        }
        now.insert("printer.cfg".into(), new);
    }
    if let Some(hw) = hw {
        let u = klipper::update(hw, &now);
        e.changes.extend(u.changes);
        e.left = u.left;
        for (n, t) in u.files {
            now.insert(n, t);
        }
    }
    for (n, t) in &now {
        if files.get(n) != Some(t) {
            e.before.insert(n.clone(), files.get(n).cloned().unwrap_or_default());
            e.after.insert(n.clone(), t.clone());
        }
    }
    e
}

/// The export for a printer as it is now (read only).
pub fn export(m: &Machine) -> Result<Export> {
    let (files, source) = current(m)?;
    let fitted = m.meta["mods"].as_object().cloned().unwrap_or_default();
    let follows_file = super::switched_on(&m.meta["settings"]);
    let hw = if follows_file { super::load(&m.dir)? } else { None };
    let mut e = export_of(&files, &fitted, hw.as_ref());
    e.source = source;
    if !follows_file {
        e.notes.push("this printer's simulated hardware is made from its printer.cfg at each start, not from a machine file: only fitted parts' lines are exported".into());
    }
    Ok(e)
}

/// A text's lines, each with whether a line end follows it (all but, perhaps, the last).
fn lines_of(text: &str) -> Vec<(&str, bool)> {
    let mut out: Vec<(&str, bool)> = text.split('\n').map(|l| (l, true)).collect();
    match out.pop() {
        Some((last, _)) if !last.is_empty() => out.push((last, false)),
        _ => {}
    }
    out
}

/// The steps from one text to another: (' ' kept | '-' lost | '+' gained, the line, whether a
/// line end follows it). A longest common subsequence: configuration files are a few hundred
/// to a few thousand lines.
fn steps<'a>(before: &'a str, after: &'a str) -> Vec<(char, &'a str, bool)> {
    let (a, b) = (lines_of(before), lines_of(after));
    // (the common head and tail first: the table is of the middle only)
    let head = a.iter().zip(b.iter()).take_while(|(x, y)| x == y).count();
    let tail = a[head..].iter().rev().zip(b[head..].iter().rev()).take_while(|(x, y)| x == y).count();
    let (am, bm) = (&a[head..a.len() - tail], &b[head..b.len() - tail]);
    let (n, m) = (am.len(), bm.len());
    let mut l = vec![vec![0u32; m + 1]; n + 1];
    for i in (0..n).rev() {
        for j in (0..m).rev() {
            l[i][j] = if am[i] == bm[j] { l[i + 1][j + 1] + 1 } else { l[i + 1][j].max(l[i][j + 1]) };
        }
    }
    let mut out: Vec<(char, &str, bool)> = a[..head].iter().map(|(t, e)| (' ', *t, *e)).collect();
    let (mut i, mut j) = (0, 0);
    while i < n || j < m {
        if i < n && j < m && am[i] == bm[j] {
            out.push((' ', am[i].0, am[i].1));
            i += 1;
            j += 1;
        } else if i < n && (j == m || l[i + 1][j] >= l[i][j + 1]) {
            out.push(('-', am[i].0, am[i].1));
            i += 1;
        } else {
            out.push(('+', bm[j].0, bm[j].1));
            j += 1;
        }
    }
    out.extend(a[a.len() - tail..].iter().map(|(t, e)| (' ', *t, *e)));
    out
}

/// A unified diff of one file (three lines of context), as `patch -p1` and `git apply` read it.
pub fn unified(name: &str, before: &str, after: &str) -> String {
    const CONTEXT: usize = 3;
    let st = steps(before, after);
    let changed: Vec<usize> = st.iter().enumerate().filter(|(_, s)| s.0 != ' ').map(|(i, _)| i).collect();
    if changed.is_empty() {
        return String::new();
    }
    let mut out = format!("--- a/{name}\n+++ b/{name}\n");
    // line numbers (from 1) in the old and the new file of each step
    let mut at = Vec::with_capacity(st.len());
    let (mut o, mut n) = (1usize, 1usize);
    for s in &st {
        at.push((o, n));
        if s.0 != '+' {
            o += 1;
        }
        if s.0 != '-' {
            n += 1;
        }
    }
    let mut k = 0;
    while k < changed.len() {
        let first = changed[k].saturating_sub(CONTEXT);
        let mut last = changed[k];
        while k + 1 < changed.len() && changed[k + 1] <= last + 2 * CONTEXT + 1 {
            k += 1;
            last = changed[k];
        }
        k += 1;
        let end = (last + CONTEXT).min(st.len() - 1);
        let hunk = &st[first..=end];
        let olds = hunk.iter().filter(|s| s.0 != '+').count();
        let news = hunk.iter().filter(|s| s.0 != '-').count();
        let (o, n) = at[first];
        // (a side of no lines is named by the line before it)
        out.push_str(&format!("@@ -{},{olds} +{},{news} @@\n", if olds == 0 { o - 1 } else { o }, if news == 0 { n - 1 } else { n }));
        for (kind, text, ends) in hunk {
            out.push(*kind);
            out.push_str(text);
            out.push('\n');
            if !ends {
                out.push_str("\\ No newline at end of file\n");
            }
        }
    }
    out
}

/// One file's changes as lines to paste: where, what goes, what comes (the new lines as they
/// are, everything else as comments).
fn pasteable(name: &str, before: &str, after: &str) -> String {
    let st = steps(before, after);
    let mut out = format!("# ==== {name}\n");
    let (mut i, mut line) = (0, 0usize);
    let mut last_kept: Option<&str> = None;
    while i < st.len() {
        if st[i].0 == ' ' {
            line += 1;
            if !st[i].1.trim().is_empty() {
                last_kept = Some(st[i].1);
            }
            i += 1;
            continue;
        }
        let mut j = i;
        while j < st.len() && st[j].0 != ' ' {
            j += 1;
        }
        let lost: Vec<&str> = st[i..j].iter().filter(|s| s.0 == '-').map(|s| s.1).collect();
        let gained: Vec<&str> = st[i..j].iter().filter(|s| s.0 == '+').map(|s| s.1).collect();
        if lost.is_empty() {
            let after_what = match (line, last_kept) {
                (0, _) => "at the top of the file".to_string(),
                (n, Some(t)) => format!("after line {n} (the last line with text before it: \"{}\")", t.trim()),
                (n, None) => format!("after line {n}"),
            };
            // (a block put ahead of Klipper's own block)
            let before_save = st[j..].iter().find(|s| !s.1.trim().is_empty()).is_some_and(|s| s.1.starts_with("#*#"));
            out.push_str(&format!("# ---- add {after_what}{}:\n", if before_save { ", ahead of Klipper's SAVE_CONFIG block" } else { "" }));
        } else {
            let range = if lost.len() == 1 { format!("line {}", line + 1) } else { format!("lines {}-{}", line + 1, line + lost.len()) };
            out.push_str(&format!("# ---- {range}: {}\n", if gained.is_empty() { "take out" } else { "replace" }));
            for l in &lost {
                out.push_str(&format!("#     {l}\n"));
            }
            if !gained.is_empty() {
                out.push_str("# ---- with:\n");
            }
        }
        for g in &gained {
            out.push_str(g);
            out.push('\n');
        }
        line += lost.len();
        i = j;
    }
    out
}

impl Export {
    pub fn is_empty(&self) -> bool {
        self.after.is_empty()
    }

    fn header(&self, printer: &str) -> String {
        let mut h = format!(
            "# Lines for the Klipper configuration of {printer}, made by `scribbler hw ID export-config`.\n\
                             # Apply them yourself (the printer's Files page, Mainsail or Fluidd, adb push): scribbler does not\n\
                             # write the printer's configuration. Configuration {}.\n",
            self.source
        );
        for c in &self.changes {
            h.push_str(&format!("#   {c}\n"));
        }
        if !self.left.is_empty() {
            h.push_str(&format!("# Nothing exported for (sections this program does not know): {}\n", self.left.join("; ")));
        }
        for n in &self.notes {
            h.push_str(&format!("# Note: {n}\n"));
        }
        h
    }

    /// The changes as lines to paste, file by file.
    pub fn lines(&self, printer: &str) -> String {
        let mut out = self.header(printer);
        if self.is_empty() {
            out.push_str("# Nothing to add or change: the configuration says what the hardware says already.\n");
        }
        for (n, after) in &self.after {
            out.push_str("#\n");
            out.push_str(&pasteable(n, &self.before[n], after));
        }
        out
    }

    /// The changes as a unified diff against the configuration as it is (`patch -p1` in the
    /// configuration's folder applies it). The header's lines are text ahead of the first
    /// file, which patch and git apply read past.
    pub fn diff(&self, printer: &str) -> String {
        let mut out = self.header(printer);
        if self.is_empty() {
            out.push_str("# Nothing to add or change: the configuration says what the hardware says already.\n");
        }
        for (n, after) in &self.after {
            out.push_str(&unified(n, &self.before[n], after));
        }
        out
    }

    pub fn json(&self, printer: &str) -> Value {
        json!({"source": self.source, "changes": self.changes, "left": self.left, "notes": self.notes,
               "files": self.after.keys().collect::<Vec<_>>(), "lines": self.lines(printer), "diff": self.diff(printer)})
    }
}

/// How a printer is named in an export's first line.
pub fn printer_title(m: &Machine) -> String {
    format!("\"{}\" ({})", m.name(), m.id)
}

/// The folders on this computer where earlier versions of this program kept a printer's
/// configuration files as they were before writing them, newest first: (stamp, files, what
/// was changed then, the folder). The original bytes are there for the user to put back by hand.
pub fn backups(m: &Machine) -> Vec<Value> {
    let mut out: Vec<Value> = std::fs::read_dir(m.dir.join(BACKUPS)).into_iter().flatten().flatten().filter(|e| e.path().is_dir()).map(|e| {
        let about = std::fs::read_to_string(e.path().join("about.json")).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()).unwrap_or(Value::Null);
        json!({"backup": e.file_name().to_string_lossy(), "files": about["files"], "changes": about["changes"], "via": about["via"], "folder": e.path().display().to_string()})
    }).collect();
    out.sort_by(|a, b| b["backup"].as_str().cmp(&a["backup"].as_str()));
    out
}

/// A name earlier versions gave a backup beside the file: "printer.cfg.hw-20261204_101500".
fn is_hw_backup(name: &str) -> bool {
    name.rsplit_once(".hw-").is_some_and(|(_, stamp)| stamp.len() == 15 && stamp.chars().all(|c| c.is_ascii_digit() || c == '_'))
}

/// What earlier versions of this program left in a configuration: in words, from the files'
/// texts and the names in the configuration's folder. Empty: nothing of ours is there.
pub fn leftovers_of(files: &IndexMap<String, String>, names: &[String]) -> Vec<String> {
    let mut out = Vec::new();
    for (n, text) in files {
        let blocks: Vec<&str> = text
            .lines()
            .filter_map(|l| l.trim().strip_prefix("# >>> scribbler mod: "))
            .map(|s| s.split_whitespace().next().unwrap_or(""))
            .collect();
        if !blocks.is_empty() {
            out.push(format!("{n} has lines an earlier scribbler wrote for fitted parts ({}): between \"# >>> scribbler mod: NAME\" and \"# <<< scribbler mod: NAME\"", blocks.join(", ")));
        }
        if text.lines().any(|l| l.trim_start().starts_with("# >>> scribbler hardware")) {
            out.push(format!(
                "{n} has a block an earlier scribbler wrote for added parts: between \"# >>> scribbler hardware\" and \"{}\"",
                klipper::END
            ));
        }
        let off = text.lines().filter(|l| l.starts_with("#scribbler:")).count();
        if off > 0 {
            out.push(format!("{n} has {off} line(s) an earlier scribbler commented out (they begin \"#scribbler:\"; the line as it was follows the second colon)"));
        }
    }
    let beside: Vec<&str> = names.iter().map(String::as_str).filter(|n| is_hw_backup(n)).collect();
    if !beside.is_empty() {
        out.push(format!(
            "the configuration's folder has {} backup file(s) an earlier scribbler put there: {}",
            beside.len(),
            beside.join(", ")
        ));
    }
    out
}

/// What earlier versions of this program left in this printer's configuration (read only: out
/// of its storage while it is off, as its last start saw it while it runs), with what to do:
/// nothing is taken out by this program - that would be writing the configuration again.
pub fn leftovers(m: &Machine) -> Vec<String> {
    let (files, names) = if m.running() {
        let names = std::fs::read_to_string(m.dir.join("cfg-now").join(crate::machine::NAMES)).unwrap_or_default();
        (m.config_last_seen(), names.lines().map(str::to_string).collect())
    } else {
        let (files, own) = m.read_config();
        if !own {
            return Vec::new();
        }
        (files, m.config_names())
    };
    let mut out = leftovers_of(&files, &names);
    if !out.is_empty() {
        let kept = backups(m);
        out.push(match kept.last() {
            Some(first) => format!("scribbler leaves all of this as it is (it no longer writes the printer's configuration). To have the configuration as it was, edit it yourself; \
                                    the files as they were before scribbler's first write are on this computer in {}", first["folder"].as_str().unwrap_or("")),
            None => "scribbler leaves all of this as it is (it no longer writes the printer's configuration). To have the configuration as it was, take those lines out yourself".to_string(),
        });
    }
    out
}

/// A change of a printer's machine file - `{"op": "add", "template": T, "values": {...}}`,
/// `{"op": "remove", "part": NAME}`, `{"op": "set", "part": NAME, "key": K, "value": V}` - checked,
/// saved, the printer switched to its machine file (machine_file=on); returns the part, what
/// `check` says, and the export (the lines printer.cfg would need; nothing is written).
pub fn change(m: &mut Machine, op: &Value) -> Result<Value> {
    if super::netlist::adopted(&m.dir) {
        anyhow::bail!("this printer runs from its {} (format {}): edit that file by hand - it is checked at the next start, and now by `scribbler hw {} check`. \
                       The editing commands for it come in a later version", super::FILE, super::netlist::FORMAT, m.id);
    }
    let (mut hw, own) = super::of_printer(m)?;
    // the configuration, for the chips' names and the pins it uses (with the fitted parts' lines:
    // their pins are taken on the simulated printer)
    let files = with_fitted(m, &current(m).map(|(f, _)| f).unwrap_or_default());
    let names = klipper::Names::of(&hw, &files);
    let taken = taken(m, &hw, &files);
    let text =
        |k: &str| op[k].as_str().map(str::to_string).unwrap_or_else(|| if op[k].is_null() { String::new() } else { op[k].to_string() });
    let (part, what) = match op["op"].as_str().unwrap_or("") {
        "add" => {
            let values = op["values"].as_object().cloned().unwrap_or_default();
            let id = super::edit::add(&mut hw, &text("template"), &values, &names, &taken)?;
            (id.clone(), format!("added {id}"))
        }
        "remove" => {
            let p = super::edit::remove(&mut hw, &text("part"))?;
            let id = p["id"].as_str().unwrap_or("").to_string();
            (id.clone(), format!("took out {id}"))
        }
        "set" => {
            let id = super::edit::set(&mut hw, &text("part"), &text("key"), &text("value"), &names, &taken)?;
            (id.clone(), format!("{id}: {} = {}", text("key"), text("value")))
        }
        other => bail!("\"{other}\": add, remove or set"),
    };
    let issues = super::check::check(&hw);
    if let Some(e) = issues.iter().find(|i| i.level == "error") {
        bail!("the machine file would not run: {}: {}", e.at, e.what);
    }
    super::save(&m.dir, &hw)?;
    let mut notes = Vec::new();
    if !own {
        notes.push("the printer had no machine file: made from its printer.json, then changed".to_string());
    }
    if !super::switched_on(&m.meta["settings"]) {
        m.set_settings(&json!({super::SWITCH_SETTING: "on"}))?;
        notes.push(
            "the printer now follows its machine file (machine_file=on): printer.json is made from hardware.json at each start".to_string(),
        );
    }
    if m.running() {
        notes.push("the printer is on: the simulated hardware changes at its next start (switch it off and on)".to_string());
    }
    let plan = export(m).map(|e| e.json(&printer_title(m))).unwrap_or_else(|e| json!({"why_not": format!("{e:#}")}));
    Ok(json!({"part": part, "did": what, "notes": notes,
              "issues": issues.iter().filter(|i| i.level != "info").map(|i| i.json()).collect::<Vec<_>>(), "printer_cfg": plan}))
}

/// Everything the window's Hardware page shows: the machine file (or one made from printer.json,
/// not saved: `own` false), its tree as lines, each chip's pins with their functions, the parts on
/// them, how printer.cfg names them and whether printer.cfg uses them, the templates for "Add",
/// what `check` says.
pub fn view(m: &Machine) -> Result<Value> {
    let (hw, own) = super::of_printer(m)?;
    let running = m.running();
    // (the printer's storage is its own while it runs: the configuration as its last start saw it)
    let files = with_fitted(m, &if running { m.config_last_seen() } else { m.read_config().0 });
    let names = klipper::Names::of(&hw, &files);
    let taken = taken(m, &hw, &files);
    let mut pins = super::show::pin_table(&hw);
    for c in pins.iter_mut() {
        let chip = c["chip"].as_str().unwrap_or("").to_string();
        c["cfg_name"] = json!(names
            .cfg_pin(&format!("{chip}:PA0"))
            .and_then(|p| p.rsplit_once(':').map(|(k, _)| k.to_string()))
            .unwrap_or_else(|| "mcu".into()));
        for p in c["pins"].as_array_mut().into_iter().flatten() {
            let r = format!("{chip}:{}", p["pin"].as_str().unwrap_or(""));
            p["cfg"] = json!(names.cfg_pin(&r));
            p["in_config"] = json!(taken.contains(&r));
        }
    }
    Ok(json!({"own": own, "running": running, "file": hw, "tree": super::show::tree(&hw), "pins": pins,
              "templates": super::edit::templates_json(), "thermistor_types": super::edit::thermistor_types(),
              "follows": super::switched_on(&m.meta["settings"]),
              // a printer that runs from a format 3 hardware.json (`netlist`): the template, the boards, how each chip
              // runs, the parts with their connector or pin, the lock - and `hw ID`'s lines; null for any other printer
              "hardware_file": super::netlist::status(m),
              "notices": notices(m),
              "issues": super::check::check(&hw).iter().filter(|i| i.level != "info").map(|i| i.json()).collect::<Vec<_>>()}))
}

/// What a person looking at this printer's hardware should know about its configuration: fitted
/// parts printer.cfg does not have, and what earlier versions of this program left in it.
pub fn notices(m: &Machine) -> Vec<String> {
    let mut out = Vec::new();
    let lacks = m.fitted_not_in_config();
    if !lacks.is_empty() {
        out.push(crate::machine::fitted_notice(&m.id, &lacks));
    }
    out.extend(leftovers(m));
    out
}

/// The window's printer.cfg actions, all read only: "export" (the lines printer.cfg would need,
/// as text to paste and as a diff, for the window to save on this computer or copy), "backups"
/// (the folders of files earlier versions kept on this computer).
pub fn action(m: &Machine, what: &str) -> Result<Value> {
    match what {
        "export" => Ok(export(m)?.json(&printer_title(m))),
        "backups" => Ok(json!({"backups": backups(m)})),
        w => bail!("\"{w}\": export or backups (scribbler does not write the printer's configuration)"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const CFG: &str = "[mcu]\nserial: /dev/ttyS7\n\n[heater_bed]\nheater_pin: PB10\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC4\n\n[fan]\npin: PB0\n\n\
        #*# <---------------------- SAVE_CONFIG ---------------------->\n#*# DO NOT EDIT THIS BLOCK OR BELOW. The contents are auto-generated.\n#*#\n#*# [heater_bed]\n#*# control = pid\n";

    fn files(text: &str) -> IndexMap<String, String> {
        let mut f = IndexMap::new();
        f.insert("printer.cfg".to_string(), text.to_string());
        f.insert("gcode_macro.cfg".to_string(), "[gcode_macro X]\ngcode:\n".to_string());
        f
    }

    /// A unified diff applied to a text, as patch does (the hunks' line numbers trusted and checked).
    fn patched(before: &str, diff: &str) -> String {
        let old: Vec<&str> = before.split_inclusive('\n').collect();
        let (mut out, mut at) = (String::new(), 0usize);
        let mut lines = diff.lines().peekable();
        while let Some(l) = lines.next() {
            if let Some(h) = l.strip_prefix("@@ -") {
                let start: usize = h.split([',', ' ']).next().unwrap().parse().unwrap();
                let count: usize = h.split(' ').next().unwrap().split(',').nth(1).unwrap().parse().unwrap();
                let start = if count == 0 { start } else { start - 1 };
                out.extend(old[at..start].iter().copied());
                at = start;
            } else if l.starts_with("--- ") || l.starts_with("+++ ") || l.starts_with('#') && at == 0 && out.is_empty() {
            } else if let Some(t) = l.strip_prefix(' ').or(l.strip_prefix('-')) {
                assert_eq!(old[at].trim_end_matches('\n'), t, "the diff's old line {}", at + 1);
                if l.starts_with(' ') {
                    out.push_str(old[at]);
                }
                at += 1;
            } else if let Some(t) = l.strip_prefix('+') {
                out.push_str(t);
                if lines.peek().is_none_or(|n| !n.starts_with("\\ No newline")) {
                    out.push('\n');
                }
            }
        }
        out.extend(old[at..].iter().copied());
        out
    }

    #[test]
    fn a_fitted_parts_lines_are_exported_not_written() {
        let fitted = json!({"temp-sensor": {"pin": "PC1"}, "neopixel": {"pin": "PA8", "count": 4}});
        let e = export_of(&files(CFG), fitted.as_object().unwrap(), None);
        assert_eq!(e.after.keys().collect::<Vec<_>>(), vec!["printer.cfg"]);
        assert_eq!(e.before["printer.cfg"], CFG);
        let after = &e.after["printer.cfg"];
        assert!(
            after.contains(
                "# >>> scribbler mod: temp-sensor\n[temperature_sensor enclosure]\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC1\n"
            ),
            "{after}"
        );
        assert!(after.contains("[neopixel case_light]\npin: PA8\nchain_count: 4\n"), "{after}");
        // ahead of Klipper's own block, which stays to the byte
        let save = &CFG[CFG.find("#*# <").unwrap()..];
        assert!(after.ends_with(save) && after.find("[neopixel").unwrap() < after.find("#*# <").unwrap());
        assert_eq!(e.changes.len(), 2, "{:?}", e.changes);
        // the neopixel's Klipper module: said, not installed
        assert!(e.notes.iter().any(|n| n.contains("led.py") && n.contains("yourself")), "{:?}", e.notes);
        // the diff applies to the configuration as it is and gives the configuration wanted
        let diff = e.diff("\"test\" (t1)");
        assert!(diff.contains("--- a/printer.cfg\n+++ b/printer.cfg\n@@ -"), "{diff}");
        assert_eq!(&patched(CFG, &diff), after);
        // the lines to paste: the new lines as they are, everything else a comment
        let lines = e.lines("\"test\" (t1)");
        assert!(lines.contains("# ==== printer.cfg\n# ---- add after line 11 (the last line with text before it: \"pin: PB0\"), ahead of Klipper's SAVE_CONFIG block:\n"), "{lines}");
        assert!(lines.contains("\n[temperature_sensor enclosure]\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC1\n"), "{lines}");
        for l in lines.lines().filter(|l| !l.starts_with('#')) {
            assert!(after.lines().any(|a| a == l), "{l}");
        }
        // with the lines in the printer's configuration (the user put them there): nothing to export
        let again = export_of(&files(after), fitted.as_object().unwrap(), None);
        assert!(again.is_empty() && again.changes.is_empty(), "{:?}", again.changes);
        assert!(again.lines("x").contains("Nothing to add or change"));
    }

    #[test]
    fn a_machine_files_changes_are_exported_with_the_fitted_parts() {
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src/testdata/hw/desc-k1c.json");
        let d: Value = serde_json::from_str(&std::fs::read_to_string(path).unwrap()).unwrap();
        let cx =
            super::super::import::Context { model: crate::machine::model("k1c").unwrap(), settings: json!({}), attachments: json!({}) };
        let mut hw = super::super::import::from_description(&d, &cx).unwrap();
        let cfg = "[mcu]\nserial: /dev/ttyS7\n\n[mcu nozzle_mcu]\nserial: /dev/ttyS1\n\n[heater_bed]\nheater_pin: PB10\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC4\n";
        let f = files(cfg);
        let names = klipper::Names::of(&hw, &f);
        let values = json!({"name": "box", "sensor_pin": "PC1"});
        super::super::edit::add(&mut hw, "temperature_sensor", values.as_object().unwrap(), &names, &[]).unwrap();
        let fitted = json!({"runout": {"pin": "PA9"}});
        let e = export_of(&f, fitted.as_object().unwrap(), Some(&hw));
        let after = &e.after["printer.cfg"];
        assert!(
            after.contains("[filament_switch_sensor spool_runout]\nswitch_pin: !PA9\n")
                && after.contains("[temperature_sensor box]\nsensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC1\n"),
            "{after}"
        );
        assert!(
            e.changes.iter().any(|c| c.contains("[temperature_sensor box] added")) && e.changes.iter().any(|c| c.starts_with("runout")),
            "{:?}",
            e.changes
        );
        assert_eq!(&patched(cfg, &e.diff("x")), after);
        // (a file without a line end at its end stays one where the change is not at its end)
        let bare = cfg.trim_end_matches('\n');
        let e = export_of(&files(bare), &serde_json::Map::new(), Some(&hw));
        assert_eq!(&patched(bare, &e.diff("x")), &e.after["printer.cfg"]);
    }

    #[test]
    fn diffs_have_hunks_with_context_and_line_ends() {
        let a = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n14\n15\n16\n17\n18\n19\n20\n";
        let b = "1\n2\nthree\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n14\n15\n16\n17\n18\n19\n20\n21";
        let d = unified("f.cfg", a, b);
        assert_eq!(d, "--- a/f.cfg\n+++ b/f.cfg\n@@ -1,6 +1,6 @@\n 1\n 2\n-3\n+three\n 4\n 5\n 6\n@@ -18,3 +18,4 @@\n 18\n 19\n 20\n+21\n\\ No newline at end of file\n");
        assert_eq!(patched(a, &d), b);
        assert_eq!(unified("f.cfg", a, a), "");
        let gone = unified("f.cfg", "a\nb\n", "a\n");
        assert_eq!(gone, "--- a/f.cfg\n+++ b/f.cfg\n@@ -1,2 +1,1 @@\n a\n-b\n");
    }

    #[test]
    fn what_earlier_versions_wrote_is_reported() {
        assert!(leftovers_of(&files(CFG), &["printer.cfg".into(), "printer-20260101_120000.cfg".into()]).is_empty());
        let old = format!("[mcu]\n#scribbler:hw:[adxl345]\n#scribbler:hw:cs_pin: PA4\n\n# >>> scribbler mod: runout\n[filament_switch_sensor spool_runout]\n# <<< scribbler mod: runout\n\n{}\n[fan_generic aux]\n{}\n", klipper::BEGIN, klipper::END);
        let said = leftovers_of(&files(&old), &["printer.cfg".into(), "printer.cfg.hw-20261204_101500".into(), "notes.hw-x".into()]);
        assert_eq!(said.len(), 4, "{said:?}");
        assert!(
            said[0].contains("(runout)")
                && said[1].contains("scribbler hardware")
                && said[2].contains("2 line(s)")
                && said[3].contains("1 backup file(s)")
                && said[3].contains("printer.cfg.hw-20261204_101500"),
            "{said:?}"
        );
    }

    /// The rule (2026-12-04): nothing of this program writes a printer's configuration or
    /// Klipper's files. The functions that did are gone; this fails if one of them, or a call
    /// that writes into the configuration's folder, comes back into these files.
    #[test]
    fn nothing_here_writes_the_printers_configuration() {
        let src = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src");
        let own = |t: &str| t.split("#[cfg(test)]").next().unwrap_or("").to_string();
        let config = own(&std::fs::read_to_string(src.join("hw/config.rs")).unwrap());
        for gone in ["s.send(", "Sync::send", "write_config", "fn apply(", "fn restore(", "nand::write_files", "fs.write("] {
            assert!(!config.contains(gone), "hw/config.rs has \"{gone}\" again: the printer's configuration is never written");
        }
        let machine = std::fs::read_to_string(src.join("machine.rs")).unwrap();
        for gone in ["fn write_config", "fn add_klippy_files", "klippy/extras"] {
            assert!(
                !machine.contains(gone),
                "machine.rs has \"{gone}\" again: the printer's configuration and Klipper's files are never written"
            );
        }
        // every write into a printer's storage in machine.rs names its path: none in the configuration's folder
        for (i, l) in machine.lines().enumerate().filter(|(_, l)| l.contains("fs.write(") || l.contains("write_files(")) {
            assert!(!l.contains("printer_data/config") && !l.contains(".cfg"), "machine.rs:{}: writes a configuration file: {l}", i + 1);
        }
    }
}
