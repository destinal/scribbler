//! The hardware update. A printer's hardware.json is a copy of its model's template, and its lock keeps every
//! library definition the printer uses (the template, its boards, its part types) as they were when the printer
//! took them, so that a later library does not change a printer under its user. When the library improves one of
//! them (a revision raised: the K2's camera power, the Nebula Pad's accelerometer socket), the printer is OFFERED
//! the improvement - a start only says so (`notice`) - and takes it when its user says (`apply`: `scribbler hw ID
//! update`, the launcher's Update button; the owner's decision of 2026-12-11, "nothing changes without the user").
//!
//! - **Boards** first: the lock keeps the library's newer revision beside the one it took ("boards/ID@N") and the
//!   board's entry in the file names it ("rev": N). A board whose copy in the lock was edited by hand (its "hash"
//!   no longer fits) is left, and said; `hw ID update boards.NAME` takes the library's all the same.
//! - **Part types and chips** ("devices/...", "chips/..."): the lock's copy is replaced by the library's newer
//!   revision, unless it was edited by hand.
//! - **The template** last: a value of the file that still EQUALS the locked template's is the template's, not the
//!   user's, and takes the template's new value, in place. A value the user set himself (it differs from the locked
//!   template's), or a part he took out, is never touched: it is said, and `hw ID update PATH` takes the template's
//!   when he wants it. The lock then holds the newer template, so each change is judged once.
//!
//! All of it is checked together (the file must read and today's runtime run it) and written as one save. Before,
//! the file and its lock are copied to `hw-updates/STAMP/`, so `hw ID update --undo` puts both back - and the
//! update is offered again. Each library file says what each revision changed in plain words ("changes": {"N":
//! "..."}); that is what the user reads.

use super::{jsonc, Defs, LOCK};
use crate::hw::library;
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

/// Beside the hardware file: what each update took and what it left (the newest 10), and before the owner's
/// decision of 2026-12-11 what starts took by themselves.
pub const RECORD: &str = "hardware.updates.json";

/// Beside the hardware file: the file and lock as each update found them (the newest 5), for `update --undo`.
pub const BACKUPS: &str = "hw-updates";

/// Keys of a template's machine that are the printer's own in its file.
const OWN: &[&str] = &["format", "title", "from"];

/// What differs between two versions of a template's machine: (path, the value before, the value now), Null for
/// "not there". Objects are gone into; anything else - a number, a text, a list - is one value. An object with a
/// key that a path cannot name (the "calibration" block's keys are paths themselves) is one value too.
fn differences(old: &Value, new: &Value, path: &str, out: &mut Vec<(String, Value, Value)>) {
    let plain = |v: &Value| v.as_object().is_some_and(|o| o.keys().all(|k| !k.contains(['.', '[', ']'])));
    match (old.as_object(), new.as_object()) {
        (Some(a), Some(b)) if plain(old) && plain(new) => {
            let mut keys: Vec<&String> = a.keys().collect();
            keys.extend(b.keys().filter(|k| !a.contains_key(*k)));
            for k in keys {
                if path.is_empty() && OWN.contains(&k.as_str()) {
                    continue;
                }
                let sub = if path.is_empty() { k.clone() } else { format!("{path}.{k}") };
                differences(a.get(k).unwrap_or(&Value::Null), b.get(k).unwrap_or(&Value::Null), &sub, out);
            }
        }
        _ if old != new => out.push((path.to_string(), old.clone(), new.clone())),
        _ => {}
    }
}

/// A chip's entry without how it runs (the printer's own choice, written into its file).
fn without_run(v: &Value) -> Value {
    let mut v = v.clone();
    if let Some(o) = v.as_object_mut() {
        o.remove("run");
        o.remove("unproven");
    }
    v
}

fn short(v: &Value) -> String {
    let s = if v.is_null() { "nothing".to_string() } else { jsonc::compact(v) };
    if s.chars().count() > 60 {
        format!("{}...", s.chars().take(60).collect::<String>())
    } else {
        s
    }
}

fn read_json(path: &Path) -> Option<Value> {
    serde_json::from_str(&std::fs::read_to_string(path).ok()?).ok()
}

fn write_json(path: &Path, v: &Value) -> std::io::Result<()> {
    let tmp = path.with_extension("json.new");
    std::fs::write(&tmp, crate::jsonfmt::to_string(v))?;
    std::fs::rename(&tmp, path)
}

fn now_ms() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0)
}

fn fingerprint(text: &str) -> String {
    super::hash(&Value::String(text.to_string()))
}

// ---- what an update would do

/// One change of a definition's own path ("parts.cam.set.power"): what the file had, what it gets, and - where the
/// user's own value is in the way - his value, which stays.
#[derive(Debug, Clone)]
pub struct Detail {
    pub path: String,
    pub was: Value,
    pub now: Value,
    /// Some: the file's value is the user's own (or he took the part out), and stays
    pub yours: Option<Value>,
    /// the change in words, for the window ("Chamber camera, power: not set -> PG18:driven-low:PG7")
    pub words: String,
}

/// What one library definition the printer uses brings in.
#[derive(Debug, Clone)]
pub struct Item {
    /// "template", "board" or "definition" (a part type, a chip)
    pub kind: &'static str,
    /// the template's or definition's key ("printers/creality/k2", "devices/accel/adxl345-spi"), or "boards.NAME"
    pub key: String,
    /// what the user calls it ("K2 template", "Nebula Pad (Ingenic X2000E)")
    pub name: String,
    pub id: String,
    pub from: u64,
    pub to: u64,
    /// in plain words, a line a revision ("changes" of the library file); none where the file has no note
    pub notes: Vec<String>,
    pub details: Vec<Detail>,
    /// Some: not taken by an update (this printer's copy in the lock was edited by hand)
    pub blocked: Option<String>,
}

impl Item {
    /// What the user reads of it: its notes, else one line of what it is.
    pub fn plain(&self) -> Vec<String> {
        if !self.notes.is_empty() {
            return self.notes.clone();
        }
        let n = self.details.iter().filter(|d| d.yours.is_none()).count();
        if self.kind == "template" && self.details.iter().all(|d| d.path.ends_with(".marks") || d.path.contains(".marks.")) {
            return vec![format!("{}: notes on where its figures come from; nothing in the machine changes", self.name)];
        }
        vec![match self.kind {
            "template" => format!("{}: {n} correction{} to its description", self.name, if n == 1 { "" } else { "s" }),
            _ => format!("{}: a corrected description (revision {} instead of {})", self.name, self.to, self.from),
        }]
    }

    fn json(&self) -> Value {
        json!({"kind": self.kind, "key": self.key, "name": self.name, "id": self.id, "from": self.from, "to": self.to,
               "notes": self.notes, "plain": self.plain(), "blocked": self.blocked,
               "details": self.details.iter().map(|d| json!({"path": d.path, "was": d.was, "now": d.now, "yours": d.yours,
                                                             "kept": d.yours.is_some(), "words": d.words})).collect::<Vec<_>>()})
    }
}

/// Everything an update of this printer would bring in, in the order it is taken.
#[derive(Debug, Clone, Default)]
pub struct Plan {
    pub items: Vec<Item>,
}

impl Plan {
    pub fn is_empty(&self) -> bool {
        self.items.is_empty()
    }
    /// The lines the user reads, one a change.
    pub fn plain(&self) -> Vec<String> {
        self.items.iter().filter(|i| i.blocked.is_none()).flat_map(Item::plain).collect()
    }
    /// Where the user's own edits are in the way: a value of his that stays, a board copy of his.
    pub fn conflicts(&self) -> usize {
        self.items.iter().map(|i| i.details.iter().filter(|d| d.yours.is_some()).count() + usize::from(i.blocked.is_some())).sum()
    }
    /// Whether applying it would take anything (an item whose every change is in the user's way still moves the lock on).
    pub fn takes_anything(&self) -> bool {
        self.items.iter().any(|i| i.blocked.is_none())
    }
    /// What the update brings in, as a short fingerprint: "Not now" hides the notice until it changes (a newer revision).
    pub fn fingerprint(&self) -> String {
        let what: Vec<Value> = self
            .items
            .iter()
            .filter(|i| i.blocked.is_none())
            .map(|i| json!([i.key, i.to, i.details.iter().map(|d| json!([d.path, d.now])).collect::<Vec<_>>()]))
            .collect();
        super::hash(&json!(what))
    }
    pub fn json(&self) -> Value {
        json!({"available": self.takes_anything(), "fingerprint": self.fingerprint(), "changes": self.plain().len(), "conflicts": self.conflicts(), "plain": self.plain(),
               "items": self.items.iter().map(Item::json).collect::<Vec<_>>()})
    }
}

/// The revisions' notes of a library file from `from` (not included) to `to`.
fn notes_of(def: &Value, from: u64, to: u64) -> Vec<String> {
    (from + 1..=to).filter_map(|n| def["changes"][n.to_string()].as_str().map(str::to_string)).collect()
}

/// A value in words, for the window: "not set" for nothing.
fn said(v: &Value) -> String {
    match v {
        Value::Null => "not set".to_string(),
        Value::String(s) => s.clone(),
        _ => short(v),
    }
}

/// A change of a template's machine in words: a part by its label, a part added as its one-line form.
fn words_of(file: &Value, path: &str, was: &Value, now: &Value) -> String {
    let words: Vec<&str> = path.split('.').collect();
    if words.len() >= 2 && words[0] == "parts" {
        let part = &file["parts"][words[1]];
        let name = part["label"].as_str().or(now["label"].as_str()).unwrap_or(words[1]);
        if words.len() == 2 {
            return match (was.is_null(), now.is_null()) {
                (true, _) => format!(
                    "new part {}: {}{}",
                    words[1],
                    now["is"].as_str().unwrap_or("?"),
                    now["on"].as_str().map(|o| format!(" on {o}")).unwrap_or_default()
                ),
                (_, true) => format!("{name} taken out"),
                _ => format!("{name} changed"),
            };
        }
        let rest = if words[2] == "set" { &words[3..] } else { &words[2..] };
        return format!("{name}, {}: {} -> {}", rest.join("."), said(was), said(now));
    }
    format!("{path}: {} -> {}", said(was), said(now))
}

/// A part of the template the user took out of his file (a path below it is not his to be given back).
fn taken_out(file: &Value, locked: &Value, path: &str) -> Option<String> {
    let words: Vec<&str> = path.split('.').collect();
    (1..words.len()).map(|n| words[..n].join(".")).find(|p| !jsonc::at(locked, p).is_null() && jsonc::at(file, p).is_null())
}

/// What the template brings in: None where the locked template's machine is the library's.
fn template_item(text: &str, lock: &Value) -> Option<Item> {
    let doc = jsonc::parse(text).ok()?;
    let id = doc.value["from"].as_str()?.to_string();
    let key = format!("printers/{id}");
    let (locked, lib) = (&lock["definitions"][&key]["definition"], library::get("printers", &id)?);
    if !locked.is_object() || locked["machine"] == lib["machine"] {
        return None;
    }
    let (from, to) = (locked["rev"].as_u64().unwrap_or(0), lib["rev"].as_u64().unwrap_or(0));
    let mut diffs = Vec::new();
    differences(&locked["machine"], &lib["machine"], "", &mut diffs);
    let mut details = Vec::new();
    for (path, was, now) in diffs {
        let has = jsonc::at(&doc.value, &path).clone();
        if without_run(&has) == now {
            continue;
        }
        let yours = if let Some(gone) = taken_out(&doc.value, &locked["machine"], &path) {
            Some(json!({"taken_out": gone}))
        } else {
            (without_run(&has) != was).then_some(has)
        };
        let words = words_of(&doc.value, &path, &was, &now);
        details.push(Detail { path, was, now, yours, words });
    }
    if details.is_empty() {
        return None;
    }
    let name = format!("{} template", lib["name"].as_str().unwrap_or(&id));
    Some(Item { kind: "template", key, name, id, from, to, notes: notes_of(lib, from, to), details, blocked: None })
}

/// What each board's newer revision brings in.
fn board_items(text: &str, lock: &Value) -> Vec<Item> {
    let Ok(doc) = jsonc::parse(text) else { return Vec::new() };
    let defs = Defs::from_lock(lock);
    let mut out = Vec::new();
    for (name, b) in doc.value["boards"].as_object().into_iter().flatten() {
        let (Some(is), Some(key)) = (b["is"].as_str(), defs.board_id(b)) else { continue };
        let Some(lib) = library::get("boards", is) else { continue };
        let to = lib["rev"].as_u64().unwrap_or(0);
        let from = lock["definitions"][format!("boards/{key}")]["rev"].as_u64().unwrap_or(0);
        if to <= from {
            continue;
        }
        let old = defs.board(b).cloned().unwrap_or_default();
        let details = definition_details(&old, lib);
        let notes = notes_of(lib, from, to);
        if details.is_empty() && notes.is_empty() {
            continue;
        }
        let blocked = Defs::edited_by_hand(lock, &format!("boards/{key}"))
            .then(|| format!("this printer's copy of the board was edited by hand ({LOCK}, \"boards/{key}\"), so it is left as it is"));
        out.push(Item {
            kind: "board",
            key: format!("boards.{name}"),
            name: lib["name"].as_str().unwrap_or(is).to_string(),
            id: is.to_string(),
            from,
            to,
            notes,
            details,
            blocked,
        });
    }
    out
}

/// What changed in a definition from one revision to the other, leaving out what is only words.
fn definition_details(old: &Value, new: &Value) -> Vec<Detail> {
    let mut diffs = Vec::new();
    differences(old, new, "", &mut diffs);
    diffs
        .into_iter()
        .filter(|(p, _, _)| {
            !matches!(p.as_str(), "rev" | "about" | "changes" | "name")
                && !p.starts_with("sources")
                && !p.starts_with("changes.")
                && !p.ends_with(".note")
                && !p.ends_with(".about")
                && !p.ends_with("_note")
        })
        .map(|(path, was, now)| {
            let words = format!("{path}: {} -> {}", said(&was), said(&now));
            Detail { path, was, now, yours: None, words }
        })
        .collect()
}

/// The part types and chips of the lock the library has a newer revision of.
fn definition_items(lock: &Value) -> Vec<Item> {
    let mut out = Vec::new();
    for (key, e) in lock["definitions"].as_object().into_iter().flatten() {
        let Some((kind, id)) = key.split_once('/') else { continue };
        if kind == "boards" || kind == "printers" || key.contains('@') {
            continue;
        }
        let Some(lib) = library::get(kind, id) else { continue };
        let (from, to) = (e["rev"].as_u64().unwrap_or(0), lib["rev"].as_u64().unwrap_or(0));
        if to <= from {
            continue;
        }
        let details = definition_details(&e["definition"], lib);
        let notes = notes_of(lib, from, to);
        if details.is_empty() && notes.is_empty() {
            continue;
        }
        let blocked = Defs::edited_by_hand(lock, key)
            .then(|| format!("this printer's copy was edited by hand ({LOCK}, \"{key}\"), so it is left as it is"));
        let name = lib["name"].as_str().unwrap_or(id).to_string();
        out.push(Item { kind: "definition", key: key.clone(), name, id: id.to_string(), from, to, notes, details, blocked });
    }
    out
}

fn plan_of(text: &str, lock: &Value) -> Plan {
    let mut items = board_items(text, lock);
    // (only the part types the machine still uses: one whose part was taken out stays in the lock, unused)
    let uses = super::read_text(text, &Defs::from_lock(lock)).map(|(m, _)| m.uses).ok();
    items.extend(definition_items(lock).into_iter().filter(|i| uses.as_ref().is_none_or(|u| u.contains(&i.key))));
    items.extend(template_item(text, lock));
    Plan { items }
}

/// What an update of the printer in this folder would bring in (empty: it is up to date, or it has no hardware file).
pub fn plan(dir: &Path) -> Plan {
    match (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) {
        (Ok(text), Some(lock)) => plan_of(&text, &lock),
        _ => Plan::default(),
    }
}

/// Beside the backups: the update the user said "Not now" to ({"fingerprint"}).
const NOT_NOW: &str = "not-now.json";

/// "Not now" on the launcher's notice: the notice is hidden for this printer until the library brings something
/// newer for it (the owner's decision of 2026-12-11). The Hardware page and `hw ID update --check` still say it.
pub fn not_now(dir: &Path) -> anyhow::Result<()> {
    let p = plan(dir);
    std::fs::create_dir_all(dir.join(BACKUPS))?;
    write_json(&dir.join(BACKUPS).join(NOT_NOW), &json!({"fingerprint": p.fingerprint(), "at": now_ms()}))?;
    Ok(())
}

/// Whether the user said "Not now" to this very update.
fn hidden(dir: &Path, p: &Plan) -> bool {
    read_json(&dir.join(BACKUPS).join(NOT_NOW)).is_some_and(|v| v["fingerprint"].as_str() == Some(p.fingerprint().as_str()))
}

/// `plan(dir).json()`, kept while the file and its lock stay as they are: the launcher's list asks every 1.5 s.
pub fn available(dir: &Path) -> Value {
    use std::collections::HashMap;
    use std::sync::Mutex;
    type Seen = (Option<std::time::SystemTime>, Option<std::time::SystemTime>, Option<std::time::SystemTime>);
    static KEPT: Mutex<Option<HashMap<PathBuf, (Seen, Value)>>> = Mutex::new(None);
    let stamp = |f: &str| std::fs::metadata(dir.join(f)).and_then(|m| m.modified()).ok();
    let seen = (stamp(crate::hw::FILE), stamp(LOCK), stamp(&format!("{BACKUPS}/{NOT_NOW}")));
    if seen.0.is_none() || seen.1.is_none() {
        return json!({"available": false});
    }
    let mut kept = KEPT.lock().unwrap_or_else(|e| e.into_inner());
    let map = kept.get_or_insert_with(HashMap::new);
    if let Some((s, v)) = map.get(dir) {
        if *s == seen {
            return v.clone();
        }
    }
    let p = plan(dir);
    let mut v = p.json();
    v["not_now"] = json!(p.takes_anything() && hidden(dir, &p));
    map.insert(dir.to_path_buf(), (seen, v.clone()));
    v
}

/// At a start: one line where an update is offered. Nothing is changed.
pub fn notice(dir: &Path, id: &str) -> Option<String> {
    let p = plan(dir);
    if !p.takes_anything() {
        return None;
    }
    let plain = p.plain();
    Some(format!(
        "a hardware update is available ({}: {}). `scribbler hw {id} update --dry-run` shows it; nothing changes until you apply it with `scribbler hw {id} update`",
        count(plain.len()),
        plain.join("; ")
    ))
}

fn count(n: usize) -> String {
    format!("{n} change{}", if n == 1 { "" } else { "s" })
}

/// The update in lines, as `--dry-run` and `update` show it.
fn plan_lines(p: &Plan, id: &str) -> Vec<String> {
    let mut out = Vec::new();
    for i in &p.items {
        if let Some(why) = &i.blocked {
            out.push(format!("  {} (rev {} -> {}): not taken - {why}.", i.name, i.from, i.to));
            out.push(format!(
                "    `scribbler hw {id} update {}` takes the library's all the same.",
                if i.kind == "board" { i.key.as_str() } else { "all" }
            ));
            continue;
        }
        for n in i.plain() {
            out.push(format!("  {n}"));
        }
        let head = match i.kind {
            "board" => format!("{}  {} rev {} -> {}", i.key, i.id, i.from, i.to),
            "template" => format!("template {} rev {} -> {}", i.id, i.from, i.to),
            _ => format!("{} rev {} -> {}", i.key, i.from, i.to),
        };
        out.push(format!("    {head}"));
        for d in &i.details {
            match &d.yours {
                None => out.push(format!("      {}: {} -> {}", d.path, short(&d.was), short(&d.now))),
                Some(y) if y.get("taken_out").is_some() => out.push(format!(
                    "      {}: {} -> {}  (you took out {}: it stays out)",
                    d.path,
                    short(&d.was),
                    short(&d.now),
                    y["taken_out"].as_str().unwrap_or("")
                )),
                Some(y) => out.push(format!(
                    "      {}: yours is {}; the update says {}. Yours stays (`scribbler hw {id} update {}` takes the new value)",
                    d.path,
                    short(y),
                    short(&d.now),
                    d.path
                )),
            }
        }
    }
    out
}

/// `scribbler hw ID update --dry-run`.
pub fn dry_run(m: &crate::machine::Machine) -> Vec<String> {
    let p = plan(&m.dir);
    if p.is_empty() {
        return vec![format!("{}'s hardware is up to date.", m.id)];
    }
    let mut out = vec![head(m, &p), String::new()];
    out.extend(plan_lines(&p, &m.id));
    out.push(String::new());
    out.push(if p.takes_anything() {
        format!("Nothing was changed. `scribbler hw {} update` applies it.", m.id)
    } else {
        "Nothing was changed.".to_string()
    });
    out
}

fn head(m: &crate::machine::Machine, p: &Plan) -> String {
    let model = m.model()["name"].as_str().map(|n| format!(" ({n})")).unwrap_or_default();
    let c = p.conflicts();
    format!(
        "Hardware update for {}{model}: {}{}",
        m.id,
        count(p.plain().len()),
        if c == 0 { String::new() } else { format!(", {c} of them with your own edit in the way") }
    )
}

/// `scribbler hw ID update --check`: (whether an update is offered, the line to say).
pub fn check(m: &crate::machine::Machine) -> (Value, String) {
    let p = plan(&m.dir);
    let n = p.plain().len();
    let v = json!({"id": m.id, "available": p.takes_anything(), "changes": n, "conflicts": p.conflicts()});
    let line = if p.takes_anything() {
        format!(
            "{}: a hardware update is available ({}). `scribbler hw {} update --dry-run` shows {}.",
            m.id,
            count(n),
            m.id,
            if n == 1 { "it" } else { "them" }
        )
    } else {
        format!("{}: the hardware is up to date.", m.id)
    };
    (v, line)
}

// ---- applying it

/// `scribbler hw ID update` (the launcher's Update): everything the plan takes, as one save; the file and lock as
/// they were kept for `update --undo`. The printer must be stopped.
pub fn apply(m: &crate::machine::Machine) -> anyhow::Result<Vec<String>> {
    if m.running() {
        anyhow::bail!("{0} is running. Stop it first (`scribbler stop {0}`): the update takes effect at its next start.", m.id);
    }
    let p = plan(&m.dir);
    if !p.takes_anything() {
        let mut out = vec![format!("{}'s hardware is up to date.", m.id)];
        if !p.is_empty() {
            out.extend(plan_lines(&p, &m.id));
        }
        return Ok(out);
    }
    let taken = take(&m.dir, &m.dir.join("cfg-now"), &p)?;
    let mut out = vec![format!("Updated {}'s hardware ({}). It takes effect at the next start.", m.id, count(p.plain().len()))];
    out.extend(p.plain().iter().map(|l| format!("  {l}")));
    let kept: Vec<&Detail> = p.items.iter().flat_map(|i| i.details.iter()).filter(|d| d.yours.is_some()).collect();
    let blocked: Vec<&Item> = p.items.iter().filter(|i| i.blocked.is_some()).collect();
    if !kept.is_empty() || !blocked.is_empty() {
        out.push(format!("Kept yours ({}):", kept.len() + blocked.len()));
        for d in kept {
            match &d.yours {
                Some(y) if y.get("taken_out").is_some() => {
                    out.push(format!("  {}: you took out {}, so it stays out.", d.path, y["taken_out"].as_str().unwrap_or("")))
                }
                Some(y) => {
                    out.push(format!("  {}: yours is {}; the update says {}.", d.path, short(y), short(&d.now)));
                    out.push(format!("    `scribbler hw {} update {}` takes {} instead.", m.id, d.path, short(&d.now)));
                }
                None => {}
            }
        }
        for i in blocked {
            out.push(format!("  {}: {}.", i.name, i.blocked.as_deref().unwrap_or("")));
            if i.kind == "board" {
                out.push(format!("    `scribbler hw {} update {}` takes the library's instead.", m.id, i.key));
            }
        }
    }
    out.extend(taken);
    out.push(format!("The previous file is kept: `scribbler hw {} update --undo` puts it back.", m.id));
    Ok(out)
}

/// Takes the plan into the file and lock of `dir` (config: the folder with the configuration the last start read,
/// for the figures a template moves out of its "calibration" block): checked whole, then the old file and lock kept
/// in `hw-updates/`, then written. Returns lines of what was said besides the plan.
pub(crate) fn take(dir: &Path, config: &Path, p: &Plan) -> anyhow::Result<Vec<String>> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    let lock_text = std::fs::read_to_string(dir.join(LOCK))?;
    let mut lock: Value = serde_json::from_str(&lock_text)?;
    let mut new_text = text.clone();
    let mut lines = Vec::new();
    let stamp = now_ms();
    let mut record_entries = Vec::new();
    for i in p.items.iter().filter(|i| i.blocked.is_none()) {
        match i.kind {
            "board" => {
                let lib = library::get("boards", &i.id).ok_or_else(|| anyhow::anyhow!("{}: the library does not have it", i.id))?;
                lock["definitions"][format!("boards/{}@{}", i.id, i.to)] =
                    json!({"rev": i.to, "hash": super::hash(lib), "definition": lib});
                new_text = jsonc::set(&new_text, &format!("{}.rev", i.key), &json!(i.to)).map_err(|e| anyhow::anyhow!("{}: {e}", i.key))?;
                let name = i.key.trim_start_matches("boards.");
                record_entries.push(json!({"at": stamp / 1000, "stamp": stamp, "by": "update", "board": name, "is": i.id,
                                           "from_rev": i.from, "to_rev": i.to,
                                           "changed": i.details.iter().map(|d| d.words.clone()).collect::<Vec<_>>().join(", ")}));
            }
            "definition" => {
                let (kind, id) = i.key.split_once('/').unwrap_or(("", ""));
                let lib = library::get(kind, id).ok_or_else(|| anyhow::anyhow!("{}: the library does not have it", i.key))?;
                lock["definitions"][&i.key] = json!({"rev": i.to, "hash": super::hash(lib), "definition": lib});
                record_entries.push(json!({"at": stamp / 1000, "stamp": stamp, "by": "update", "definition": i.key,
                                           "from_rev": i.from, "to_rev": i.to}));
            }
            _ => {
                let lib = library::get("printers", &i.id).ok_or_else(|| anyhow::anyhow!("{}: the library does not have it", i.id))?;
                let (mut taken, mut kept) = (Vec::new(), Vec::new());
                for d in &i.details {
                    if let Some(y) = &d.yours {
                        kept.push(json!({"path": d.path, "yours": y, "was": d.was, "now": d.now}));
                        continue;
                    }
                    let changed =
                        if d.now.is_null() { jsonc::remove_member(&new_text, &d.path) } else { jsonc::set(&new_text, &d.path, &d.now) };
                    new_text = changed.map_err(|e| anyhow::anyhow!("{}: {e}", d.path))?;
                    taken.push(json!({"path": d.path, "was": d.was, "now": d.now}));
                }
                let held = hold_calibration(dir, config, &text, &taken, &mut new_text, &mut lines);
                lines.extend(held.iter().filter(|h| h.get("was").is_some()).map(held_line));
                let same: Vec<&str> = held.iter().filter(|h| h.get("was").is_none()).filter_map(|h| h["path"].as_str()).collect();
                if !same.is_empty() {
                    lines.push(format!(
                        "{} value{} now stored in the hardware file (no longer read from the configuration at each start), unchanged - the same as at the last start: {}",
                        same.len(),
                        if same.len() == 1 { " is" } else { "s are" },
                        same.join(", ")
                    ));
                }
                lock["definitions"][&i.key] = json!({"rev": i.to, "definition": lib});
                record_entries.push(json!({"at": stamp / 1000, "stamp": stamp, "by": "update", "template": i.id,
                                           "from_rev": i.from, "to_rev": i.to, "taken": taken, "kept": kept, "held": held}));
            }
        }
    }
    // only what still reads and runs
    super::lowered_text_with(dir, config, &new_text, Defs::from_lock(&lock)).map_err(|e| {
        anyhow::anyhow!(
            "the update was NOT applied: the hardware file would not run with it ({}). Nothing was changed.",
            format!("{e:#}").lines().filter(|l| !l.trim().is_empty()).take(3).collect::<Vec<_>>().join(" ")
        )
    })?;
    // the file and lock as they were, for `update --undo`
    let keep = dir.join(BACKUPS).join(stamp.to_string());
    std::fs::create_dir_all(&keep)?;
    std::fs::write(keep.join(crate::hw::FILE), &text)?;
    std::fs::write(keep.join(LOCK), &lock_text)?;
    let lock_after = crate::jsonfmt::to_string(&lock);
    write_json(
        &keep.join("update.json"),
        &json!({"at": stamp, "plain": p.plain(), "after": fingerprint(&new_text), "lock_after": fingerprint(&lock_after)}),
    )?;
    prune_backups(dir);
    std::fs::write(dir.join(format!("{LOCK}.new")), &lock_after)?;
    std::fs::rename(dir.join(format!("{LOCK}.new")), dir.join(LOCK))?;
    if let Err(e) = super::run::save(dir, &new_text) {
        let _ = std::fs::write(dir.join(LOCK), &lock_text);
        anyhow::bail!("the update was NOT applied: the hardware file could not be written ({e})");
    }
    let mut record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    record.extend(record_entries);
    let skip = record.len().saturating_sub(10);
    let _ = write_json(&dir.join(RECORD), &Value::Array(record.into_iter().skip(skip).collect()));
    Ok(lines)
}

/// A figure that leaves the template's "calibration" block keeps the number its last start read (the printer's
/// saved calibration, else its configuration): from then on it is the file's own - hardware, as the Creator 5's
/// tool holders' places became (rev 3) - and the printer's holders stay where its firmware believes they are.
fn hold_calibration(dir: &Path, config: &Path, text: &str, taken: &[Value], new_text: &mut String, lines: &mut Vec<String>) -> Vec<Value> {
    let mut held = Vec::new();
    let Some(t) = taken.iter().find(|t| t["path"] == "calibration") else { return held };
    let left: Vec<String> =
        t["was"].as_object().into_iter().flatten().map(|(k, _)| k.clone()).filter(|k| t["now"].get(k).is_none()).collect();
    let file = config.join("printer.cfg");
    let cfg = file.is_file().then(|| crate::cfg::read(&file)).filter(|c| !c.is_empty());
    let now =
        super::read_text(text, &super::defs_of(dir)).map(|(m, _)| super::bridge::calibration_now(&m, cfg.as_ref())).unwrap_or_default();
    for (path, value, said) in now.into_iter().filter(|(p, _, _)| left.contains(p)) {
        let has = jsonc::parse(new_text).map(|d| jsonc::at(&d.value, &path).clone()).unwrap_or(Value::Null);
        if has == value {
            held.push(json!({"path": path, "value": value, "said": said}));
            continue;
        }
        match jsonc::set(new_text, &path, &value) {
            Ok(t) => {
                *new_text = t;
                held.push(json!({"path": path, "was": has, "value": value, "said": said}));
            }
            Err(why) => {
                lines.push(format!("note: {path} could not be fixed at its last figure ({why}): the file's own {} stands", short(&has)))
            }
        }
    }
    held
}

fn prune_backups(dir: &Path) {
    let mut kept = backups(dir);
    while kept.len() > 5 {
        let _ = std::fs::remove_dir_all(kept.remove(0));
    }
}

/// The updates' backups, oldest first.
fn backups(dir: &Path) -> Vec<PathBuf> {
    let mut out: Vec<(u64, PathBuf)> = std::fs::read_dir(dir.join(BACKUPS))
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|e| Some((e.file_name().to_str()?.parse::<u64>().ok()?, e.path())))
        .filter(|(_, p)| p.join("update.json").is_file())
        .collect();
    out.sort();
    out.into_iter().map(|(_, p)| p).collect()
}

/// The newest update that can still be undone: the file is as it left it. (its folder, its record)
fn undoable(dir: &Path) -> Option<(PathBuf, Value)> {
    let last = backups(dir).pop()?;
    let rec = read_json(&last.join("update.json"))?;
    let now = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok()?;
    (rec["after"].as_str() == Some(fingerprint(&now).as_str())).then_some((last, rec))
}

/// For the window: the update that `update --undo` would take back ({"at": ms, "plain": [...]}), if any.
pub fn last_update(dir: &Path) -> Option<Value> {
    undoable(dir).map(|(_, rec)| json!({"at": rec["at"], "plain": rec["plain"]}))
}

/// `scribbler hw ID update --undo`: the file and lock as the last update found them; the update is offered again.
pub fn undo(m: &crate::machine::Machine) -> anyhow::Result<Vec<String>> {
    if m.running() {
        anyhow::bail!("{0} is running. Stop it first (`scribbler stop {0}`).", m.id);
    }
    let Some((folder, rec)) = undoable(&m.dir) else {
        if backups(&m.dir).is_empty() {
            anyhow::bail!("there is no hardware update to undo");
        }
        anyhow::bail!(
            "{} was changed after the last hardware update, so it is not undone as a whole: `scribbler hw {} history` lists the saves, and `scribbler hw {} revert STAMP` goes back to one",
            crate::hw::FILE,
            m.id,
            m.id
        );
    };
    let text = std::fs::read_to_string(folder.join(crate::hw::FILE))?;
    let lock_text = std::fs::read_to_string(folder.join(LOCK))?;
    let lock: Value = serde_json::from_str(&lock_text)?;
    super::lowered_text_with(&m.dir, &m.dir.join("cfg-now"), &text, Defs::from_lock(&lock))
        .map_err(|e| anyhow::anyhow!("NOT undone: the file before the update does not make a machine any more - {e:#}"))?;
    std::fs::write(m.dir.join(format!("{LOCK}.new")), &lock_text)?;
    std::fs::rename(m.dir.join(format!("{LOCK}.new")), m.dir.join(LOCK))?;
    super::run::save(&m.dir, &text)?;
    // what the update took and kept is no longer so
    let stamp = rec["at"].clone();
    if let Some(record) = read_json(&m.dir.join(RECORD)).and_then(|v| v.as_array().cloned()) {
        let _ = write_json(&m.dir.join(RECORD), &Value::Array(record.into_iter().filter(|r| r["stamp"] != stamp).collect()));
    }
    let undone = m.dir.join(BACKUPS).join("undone");
    std::fs::create_dir_all(&undone)?;
    if let Some(name) = folder.file_name() {
        let _ = std::fs::remove_dir_all(undone.join(name));
        std::fs::rename(&folder, undone.join(name))?;
    }
    Ok(vec![
        format!(
            "Put back {}'s hardware as it was before the update of {}.",
            m.id,
            super::edit::when(&rec["at"].as_u64().unwrap_or(0).to_string())
        ),
        format!("The update is offered again; `scribbler hw {} update` applies it.", m.id),
    ])
}

/// For `hw ID undo`: where the last save was an update's, the update is undone as a whole (its lock too).
pub(crate) fn undo_if_last(m: &crate::machine::Machine) -> Option<anyhow::Result<Vec<String>>> {
    undoable(&m.dir)?;
    Some(undo(m))
}

// ---- the user's values an update left, taken when he asks

/// A figure that left the template's "calibration" block, kept at the number its last start read.
fn held_line(h: &Value) -> String {
    let said = h["said"].as_str().unwrap_or("");
    let whence = said.split_once(", ").map_or("", |(_, w)| w);
    format!(
        "{} is now stored in the hardware file (no longer read from the configuration at each start): kept at {}, the value from the last start ({whence}){}",
        h["path"].as_str().unwrap_or(""),
        short(&h["value"]),
        if h.get("was").is_some() { " - written into the file; `scribbler hw ID update --undo` reverts it" } else { "" }
    )
}

fn kept_line(k: &Value) -> String {
    let path = k["path"].as_str().unwrap_or("");
    if let Some(gone) = k["yours"]["taken_out"].as_str() {
        return format!(
            "template change not taken: {path} - you took out {gone}, so it stays out; the template now says {}. `scribbler hw ID update {path}` puts it in",
            short(&k["now"])
        );
    }
    format!(
        "template change not taken: {path} - yours, {}, stays; the template now says {} (it said {}). `scribbler hw ID update {path}` takes the template's",
        short(&k["yours"]),
        short(&k["now"]),
        short(&k["was"])
    )
}

/// The template changes the user's own values were left out of, that still stand: the file's value is neither the
/// template's now nor was it changed since to something else than what was reported.
fn open(dir: &Path) -> Vec<Value> {
    let Some(file) = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()) else { return Vec::new() };
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let mut out: Vec<Value> = Vec::new();
    for k in record.iter().flat_map(|e| e["kept"].as_array().cloned().unwrap_or_default()) {
        out.retain(|o| o["path"] != k["path"]);
        if without_run(jsonc::at(&file.value, k["path"].as_str().unwrap_or(""))) != k["now"] {
            out.push(k);
        }
    }
    out
}

/// For `hw ID history`: what the updates took (and, before 2026-12-11, the starts by themselves), each a line.
pub fn history_lines(dir: &Path) -> Vec<String> {
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let mut out = Vec::new();
    for r in &record {
        let when = super::edit::when(&(r["at"].as_u64().unwrap_or(0) * 1000).to_string());
        let by = if r["by"] == "update" { "by the hardware update" } else { "at a start" };
        let paths =
            |k: &str| r[k].as_array().into_iter().flatten().filter_map(|t| t["path"].as_str().map(str::to_string)).collect::<Vec<_>>();
        if let Some(t) = r["template"].as_str() {
            let (taken, kept) = (paths("taken"), paths("kept"));
            if taken.is_empty() && kept.is_empty() {
                continue;
            }
            out.push(format!(
                "  {when}  template change taken {by} ({t} rev {} -> {}): {}{}",
                r["from_rev"],
                r["to_rev"],
                if taken.is_empty() { "nothing".to_string() } else { taken.join(", ") },
                if kept.is_empty() { String::new() } else { format!("; yours kept: {}", kept.join(", ")) }
            ));
        } else if let Some(b) = r["board"].as_str() {
            out.push(match r["kept"].as_str() {
                Some(why) => format!(
                    "  {when}  board correction NOT taken ({} rev {} -> {}, board {b}): {why}",
                    r["is"].as_str().unwrap_or(""),
                    r["from_rev"],
                    r["to_rev"]
                ),
                None => format!(
                    "  {when}  board correction taken {by} ({} rev {} -> {}, board {b}): {}",
                    r["is"].as_str().unwrap_or(""),
                    r["from_rev"],
                    r["to_rev"],
                    r["changed"].as_str().unwrap_or("")
                ),
            });
        } else if let Some(d) = r["definition"].as_str() {
            out.push(format!("  {when}  {d} rev {} -> {} taken {by}", r["from_rev"], r["to_rev"]));
        }
    }
    if !out.is_empty() {
        out.insert(
            0,
            format!("library improvements taken, oldest first ({RECORD}; `scribbler hw ID update --undo` takes the last update back):"),
        );
    }
    out
}

/// For `hw ID`: the update offered, the user's values an update left, the last update that can be undone.
pub fn lines(dir: &Path) -> Vec<String> {
    let mut out = Vec::new();
    let p = plan(dir);
    if p.takes_anything() {
        let plain = p.plain();
        out.push(format!(
            "hardware update available ({}): {}. `scribbler hw ID update --dry-run` shows it",
            count(plain.len()),
            plain.join("; ")
        ));
    }
    for i in p.items.iter().filter(|i| i.blocked.is_some()) {
        out.push(format!(
            "{} rev {} -> {} not offered: {}; `scribbler hw ID update {}` takes the library's",
            i.name,
            i.from,
            i.to,
            i.blocked.as_deref().unwrap_or(""),
            if i.kind == "board" { i.key.as_str() } else { "all" }
        ));
    }
    out.extend(open(dir).iter().map(kept_line));
    // the figures the last update stored in the file at their last start's numbers, while the file still has them
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    if let (Some(last), Some(file)) = (
        record.iter().rev().find(|r| r["template"].is_string()),
        std::fs::read_to_string(dir.join(crate::hw::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()),
    ) {
        for h in last["held"].as_array().into_iter().flatten().filter(|h| h.get("was").is_some()) {
            if *jsonc::at(&file.value, h["path"].as_str().unwrap_or("")) == h["value"] {
                out.push(held_line(h));
            }
        }
    }
    if let Some(u) = last_update(dir) {
        out.push(format!(
            "hardware updated {}: {}. `scribbler hw ID update --undo` puts the previous file back",
            super::edit::when(&u["at"].as_u64().unwrap_or(0).to_string()),
            u["plain"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join("; ")
        ));
    }
    out
}

/// The user's own values an update left (`hw ID update PATH` takes the template's), for the Hardware page:
/// {path, kind "template", yours, template, was}.
pub fn offered(dir: &Path) -> Vec<Value> {
    open(dir)
        .into_iter()
        .map(|k| json!({"path": k["path"], "kind": "template", "yours": k["yours"], "template": k["now"], "was": k["was"]}))
        .collect()
}

/// `hw ID update PATH|boards.NAME|all`: the template's value where the user's own was left by an update; a board's or
/// part type's library revision where this printer's copy was edited by hand; all: the update, then all of those.
pub fn update(m: &crate::machine::Machine, word: &str) -> anyhow::Result<Vec<String>> {
    if m.running() {
        anyhow::bail!("{0} is running. Stop it first (`scribbler stop {0}`): the change takes effect at its next start.", m.id);
    }
    let mut lines = Vec::new();
    if word == "all" {
        let p = plan(&m.dir);
        if p.takes_anything() {
            lines.extend(apply(m)?.into_iter().filter(|l| !l.starts_with("Kept yours") && !l.starts_with("    `scribbler hw")));
        }
    }
    if word.starts_with("boards.") || word.contains('/') || word == "all" {
        // a copy edited by hand: the library's all the same
        let p = plan(&m.dir);
        let chosen: Vec<Item> = p
            .items
            .into_iter()
            .filter(|i| i.blocked.is_some() && i.kind != "template" && (word == "all" || i.key == word))
            .map(|mut i| {
                i.blocked = None;
                i
            })
            .collect();
        if !chosen.is_empty() {
            let plan = Plan { items: chosen.clone() };
            lines.extend(take(&m.dir, &m.dir.join("cfg-now"), &plan)?);
            for i in &chosen {
                lines.push(format!("{}: {} rev {} -> {} (the library's)", i.key, i.id, i.from, i.to));
            }
        } else if word != "all" {
            let p = plan(&m.dir);
            if p.items.iter().any(|i| i.key == word) {
                lines.extend(apply(m)?);
                return Ok(lines);
            }
            anyhow::bail!("there is nothing to take as {word}");
        }
        if word != "all" {
            lines.push(format!("from the printer's next start; `scribbler hw {} update --undo` takes it back", m.id));
            return Ok(lines);
        }
    }
    let open = open(&m.dir);
    let chosen: Vec<&Value> = open.iter().filter(|k| word == "all" || k["path"] == word).collect();
    if chosen.is_empty() {
        if word == "all" {
            if lines.is_empty() {
                lines.push(format!("{}'s hardware is up to date.", m.id));
            }
            return Ok(lines);
        }
        anyhow::bail!(
            "{}",
            if open.is_empty() {
                "there is no template change left out to take".to_string()
            } else {
                format!(
                    "no such change: {word}. There are: {}",
                    open.iter().filter_map(|k| k["path"].as_str()).collect::<Vec<_>>().join(", ")
                )
            }
        );
    }
    let mut text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    for k in chosen {
        let path = k["path"].as_str().unwrap_or("");
        // a part the user took out comes back whole, as the template has it now
        let (at, value) = match k["yours"]["taken_out"].as_str() {
            Some(gone) => (
                gone.to_string(),
                library::get(
                    "printers",
                    jsonc::parse(&text).ok().and_then(|d| d.value["from"].as_str().map(str::to_string)).as_deref().unwrap_or(""),
                )
                .map(|t| jsonc::at(&t["machine"], gone).clone())
                .unwrap_or(Value::Null),
            ),
            None => (path.to_string(), k["now"].clone()),
        };
        text = if value.is_null() { jsonc::remove_member(&text, &at) } else { jsonc::set(&text, &at, &value) }
            .map_err(|e| anyhow::anyhow!("{at}: {e}"))?;
        lines.push(format!("{at}: {} -> {} (the template's)", short(&k["yours"]), short(&value)));
    }
    super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &text)?;
    super::run::save(&m.dir, &text)?;
    lines.push(format!("from the printer's next start; `scribbler hw {} undo` takes it back", m.id));
    Ok(lines)
}

// ---- a board taken now (a kit that needs its connector)

/// The boards of a printer's file the library has a newer revision of: (name, is, the revision used, the library's).
pub fn pending_boards(dir: &Path) -> Vec<(String, String, u64, u64)> {
    let (Ok(text), Some(lock)) = (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) else {
        return Vec::new();
    };
    board_items(&text, &lock).into_iter().map(|i| (i.key.trim_start_matches("boards.").to_string(), i.id, i.from, i.to)).collect()
}

/// Takes the library's revision of one board now (`add-kit`, for a connector the kit needs): the line said.
pub fn take_now(dir: &Path, name: &str) -> anyhow::Result<String> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    let lock = read_json(&dir.join(LOCK)).ok_or_else(|| anyhow::anyhow!("{LOCK} does not read"))?;
    let mut item = board_items(&text, &lock)
        .into_iter()
        .find(|i| i.key == format!("boards.{name}"))
        .ok_or_else(|| anyhow::anyhow!("board {name}: no newer revision"))?;
    item.blocked = None;
    let what = item.details.iter().map(|d| d.words.clone()).collect::<Vec<_>>().join(", ");
    let line = format!("board correction taken ({} rev {} -> {}, board {name}): {what}", item.id, item.from, item.to);
    take(dir, &dir.join("cfg-now"), &Plan { items: vec![item] })?;
    Ok(line)
}

/// For tests: the whole update taken in `dir` (`apply` without a printer), with what it said besides.
#[cfg(test)]
pub(crate) fn take_all(dir: &Path, config: &Path) -> anyhow::Result<Vec<String>> {
    let p = plan(dir);
    let mut said = p.plain();
    said.extend(take(dir, config, &p)?);
    Ok(said)
}

/// For the config check: one line where a hardware update is offered.
pub fn boards_not_taken(dir: &Path) -> Vec<String> {
    let p = plan(dir);
    if !p.takes_anything() {
        return Vec::new();
    }
    vec![format!("a hardware update is available ({}); `scribbler hw ID update --dry-run` shows it", count(p.plain().len()))]
}
