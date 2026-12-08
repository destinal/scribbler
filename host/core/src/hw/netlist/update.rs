//! Template corrections. A printer's hardware.json is a copy of its model's template, and its lock
//! keeps that template as it was when the copy was made. When the library's template says
//! something else since (a figure corrected: the Hi's bed is 800 W, not 300), then at the
//! printer's next start
//! - a value of the file that still EQUALS the locked template's is the template's, not the
//!   user's: the corrected value is taken, in place, with a save in the history (`hw ID undo`
//!   takes it back) and a line at the start and in `hw ID`;
//! - a value the user set himself (it differs from the locked template's) is never touched: it is
//!   reported, and `hw ID update PATH|all` takes the template's when the user wants it.
//!
//! The lock then holds the newer template, so each correction is judged once: a correction undone
//! is the user's value from then on and is not taken again.
//!
//! A board's definition is corrected the same way (`boards_at_start`): where the library has a newer
//! revision of a board the printer uses, the lock keeps it beside the one it took ("boards/ID@N") and the
//! board's entry in the file names it ("rev": N) - one save in the history per board, so `hw ID undo`
//! takes it back (the entry without "rev" is the first revision again). A board whose copy in the lock
//! was edited by hand (its "hash" no longer fits) is not overwritten: said at the start, in `hw ID` and
//! in the config check, and `hw ID update boards.NAME` takes the library's.

use super::{jsonc, Defs, LOCK};
use crate::hw::library;
use serde_json::{json, Value};
use std::path::Path;

/// Beside the hardware file: what was taken and what was left at the starts that found a newer template (the newest 10).
pub const RECORD: &str = "hardware.updates.json";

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

/// At a start of a printer that runs from its hardware file, before the file is compiled: the corrections
/// its template has had since the printer took it. Returns what to say. Nothing here stops a start: where a
/// correction cannot be taken (the file would not read or run with it) the file stays and that is said.
pub fn at_start(dir: &Path, config: &Path) -> Vec<String> {
    let mut said = template_at_start(dir, config);
    said.extend(boards_at_start(dir, config));
    said
}

fn template_at_start(dir: &Path, config: &Path) -> Vec<String> {
    let Ok(text) = std::fs::read_to_string(dir.join(crate::hw::FILE)) else { return Vec::new() };
    let Ok(doc) = jsonc::parse(&text) else { return Vec::new() };
    let Some(id) = doc.value["from"].as_str().map(str::to_string) else { return Vec::new() };
    let key = format!("printers/{id}");
    let (Some(mut lock), Some(lib)) = (read_json(&dir.join(LOCK)), library::get("printers", &id)) else { return Vec::new() };
    let locked = lock["definitions"][&key]["definition"].clone();
    if !locked.is_object() || locked["machine"] == lib["machine"] {
        return Vec::new();
    }
    let (from_rev, to_rev) = (locked["rev"].as_u64().unwrap_or(0), lib["rev"].as_u64().unwrap_or(0));
    let mut diffs = Vec::new();
    differences(&locked["machine"], &lib["machine"], "", &mut diffs);
    let mut new_text = text.clone();
    let (mut taken, mut kept, mut lines) = (Vec::new(), Vec::new(), Vec::new());
    for (path, was, now) in &diffs {
        let has = jsonc::parse(&new_text).map(|d| jsonc::at(&d.value, path).clone()).unwrap_or(Value::Null);
        // (a chip's entry in the file also says how it runs)
        let (same_as_was, same_as_now) = (without_run(&has) == *was, without_run(&has) == *now);
        if same_as_now {
            continue;
        }
        if !same_as_was {
            kept.push(json!({"path": path, "yours": has, "was": was, "now": now}));
            continue;
        }
        let changed = if now.is_null() { jsonc::remove_member(&new_text, path) } else { jsonc::set(&new_text, path, now) };
        match changed {
            Ok(t) => {
                new_text = t;
                taken.push(json!({"path": path, "was": was, "now": now}));
            }
            Err(why) => kept.push(json!({"path": path, "yours": has, "was": was, "now": now, "why": why})),
        }
    }
    // A figure that leaves the "calibration" block keeps the number its last start read (the printer's saved
    // calibration, else its configuration): from now on it is the file's own - hardware, as the Creator 5's tool
    // holders' places became (rev 3) - and the printer's holders stay where its firmware believes they are.
    let mut held = Vec::new();
    if let Some(t) = taken.iter().find(|t| t["path"] == "calibration") {
        let left: Vec<String> =
            t["was"].as_object().into_iter().flatten().map(|(k, _)| k.clone()).filter(|k| t["now"].get(k).is_none()).collect();
        let file = config.join("printer.cfg");
        let cfg = file.is_file().then(|| crate::cfg::read(&file)).filter(|c| !c.is_empty());
        let now = super::read_text(&text, &super::defs_of(dir))
            .map(|(m, _)| super::bridge::calibration_now(&m, cfg.as_ref()))
            .unwrap_or_default();
        for (path, value, said) in now.into_iter().filter(|(p, _, _)| left.contains(p)) {
            let has = jsonc::parse(&new_text).map(|d| jsonc::at(&d.value, &path).clone()).unwrap_or(Value::Null);
            if has == value {
                held.push(json!({"path": path, "value": value, "said": said}));
                continue;
            }
            match jsonc::set(&new_text, &path, &value) {
                Ok(t) => {
                    new_text = t;
                    held.push(json!({"path": path, "was": has, "value": value, "said": said}));
                }
                Err(why) => {
                    lines.push(format!("note: {path} could not be fixed at its last figure ({why}): the file's own {} stands", short(&has)))
                }
            }
        }
    }
    if !taken.is_empty() {
        // only what still reads and runs
        if let Err(e) = super::lowered_text(dir, config, &new_text) {
            return vec![format!("note: the template {id} has corrections since this printer took it (rev {from_rev} -> {to_rev}); they were NOT taken, because the hardware file \
                                 would not run with them ({}): it is unchanged", format!("{e:#}").lines().next().unwrap_or(""))];
        }
        if let Err(e) = super::run::save(dir, &new_text) {
            return vec![format!("note: the template {id}'s corrections could not be written ({e}): the hardware file is unchanged")];
        }
    }
    // the lock holds the template as it is now: each correction is judged once
    lock["definitions"][&key] = json!({"rev": to_rev, "definition": lib});
    if let Err(e) = write_json(&dir.join(LOCK), &lock) {
        lines.push(format!("note: {LOCK} could not be written ({e})"));
    }
    for t in &taken {
        lines.push(format!("template correction taken ({id} rev {from_rev} -> {to_rev}): {} {} -> {} - the value was the template's, not yours; `scribbler hw ID undo` takes it back",
                           t["path"].as_str().unwrap_or(""), short(&t["was"]), short(&t["now"])));
    }
    for k in &kept {
        lines.push(kept_line(k));
    }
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
    let mut record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    record.push(json!({"at": std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0),
                       "template": id, "from_rev": from_rev, "to_rev": to_rev, "taken": taken, "kept": kept, "held": held}));
    let skip = record.len().saturating_sub(10);
    let _ = write_json(&dir.join(RECORD), &Value::Array(record.into_iter().skip(skip).collect()));
    lines
}

/// A figure that left the template's "calibration" block, kept at the number its last start read.
fn held_line(h: &Value) -> String {
    let said = h["said"].as_str().unwrap_or("");
    let whence = said.split_once(", ").map_or("", |(_, w)| w);
    format!(
        "{} is now stored in the hardware file (no longer read from the configuration at each start): kept at {}, the value from the last start ({whence}){}",
        h["path"].as_str().unwrap_or(""),
        short(&h["value"]),
        if h.get("was").is_some() { " - written into the file; `scribbler hw ID undo` reverts it" } else { "" }
    )
}

fn kept_line(k: &Value) -> String {
    let why = k["why"].as_str().map(|w| format!(" (it could not be written in place: {w})")).unwrap_or_default();
    format!("template correction NOT taken: {} - yours, {}, stays; the template now says {} (it said {}){why}. `scribbler hw ID update {}` takes the template's",
            k["path"].as_str().unwrap_or(""), short(&k["yours"]), short(&k["now"]), short(&k["was"]), k["path"].as_str().unwrap_or(""))
}

/// The corrections the user's own values were left out of, that still stand: the file's value is neither the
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

/// For `hw ID history`: the corrections the starts took by themselves (the newest 10 starts that found any), each
/// a line - the template's (a changed value, a part the template gained) and the boards' newer revisions.
pub fn history_lines(dir: &Path) -> Vec<String> {
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let mut out = Vec::new();
    for r in &record {
        let when = super::edit::when(&(r["at"].as_u64().unwrap_or(0) * 1000).to_string());
        let paths =
            |k: &str| r[k].as_array().into_iter().flatten().filter_map(|t| t["path"].as_str().map(str::to_string)).collect::<Vec<_>>();
        if let Some(t) = r["template"].as_str() {
            let (taken, kept) = (paths("taken"), paths("kept"));
            if taken.is_empty() && kept.is_empty() {
                continue;
            }
            out.push(format!(
                "  {when}  template correction taken at a start ({t} rev {} -> {}): {}{}",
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
                    "  {when}  board correction taken at a start ({} rev {} -> {}, board {b}): {}",
                    r["is"].as_str().unwrap_or(""),
                    r["from_rev"],
                    r["to_rev"],
                    r["changed"].as_str().unwrap_or("")
                ),
            });
        }
    }
    if !out.is_empty() {
        out.insert(
            0,
            format!("corrections the starts took by themselves, oldest first ({RECORD}; `scribbler hw ID undo` takes the last back):"),
        );
    }
    out
}

/// For `hw ID`: the corrections taken at the last start that found any, and the user's values that were left.
pub fn lines(dir: &Path) -> Vec<String> {
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let mut out = Vec::new();
    let file = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok().and_then(|t| jsonc::parse(&t).ok());
    if let (Some(last), Some(file)) = (record.iter().rev().find(|r| r["template"].is_string()), file) {
        for t in last["taken"].as_array().into_iter().flatten() {
            // (taken back since, or changed again: the file's value is the user's, nothing to say)
            if without_run(jsonc::at(&file.value, t["path"].as_str().unwrap_or(""))) != t["now"] {
                continue;
            }
            out.push(format!(
                "template correction taken at a start ({} rev {} -> {}): {} {} -> {}",
                last["template"].as_str().unwrap_or(""),
                last["from_rev"],
                last["to_rev"],
                t["path"].as_str().unwrap_or(""),
                short(&t["was"]),
                short(&t["now"])
            ));
        }
        for h in last["held"].as_array().into_iter().flatten().filter(|h| h.get("was").is_some()) {
            if *jsonc::at(&file.value, h["path"].as_str().unwrap_or("")) == h["value"] {
                out.push(held_line(h));
            }
        }
    }
    out.extend(open(dir).iter().map(kept_line));
    out.extend(board_lines(dir));
    out
}

/// The corrections a printer can take (`hw ID update PATH`), for the Hardware page: each board the library has a
/// newer revision of - {path "boards.NAME", kind "board", board, is, from, to, changes (in words), why (it was not
/// taken at a start: null where the next start takes it by itself)} - and each correction of the template a value
/// of the user's own was left out of - {path, kind "template", yours, template, was}.
pub fn offered(dir: &Path) -> Vec<Value> {
    let mut out = Vec::new();
    if let (Ok(text), Some(lock)) = (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) {
        let doc = jsonc::parse(&text).map(|d| d.value).unwrap_or_default();
        let standing = board_corrections(&text, &lock);
        for (name, is, from, to) in pending_boards(dir) {
            let why = match standing.iter().find(|c| c.0 == name) {
                Some(c) => c.4.clone(),
                None => Some("it was taken back since (Undo)".to_string()),
            };
            let old = Defs::from_lock(&lock).board(&doc["boards"][&name]).cloned().unwrap_or_default();
            let lib = library::get("boards", &is).cloned().unwrap_or_default();
            out.push(json!({"path": format!("boards.{name}"), "kind": "board", "board": name, "is": is, "from": from, "to": to,
                            "changes": board_changes(&old, &lib), "why": why}));
        }
    }
    for k in open(dir) {
        out.push(json!({"path": k["path"], "kind": "template", "yours": k["yours"], "template": k["now"], "was": k["was"]}));
    }
    out
}

/// `hw ID update PATH|all`: takes the template's value where the user's own was left at a correction.
pub fn update(m: &crate::machine::Machine, word: &str) -> anyhow::Result<Vec<String>> {
    if word.starts_with("boards.") {
        return update_boards(m, word);
    }
    if word == "all" && open(&m.dir).is_empty() {
        return update_boards(m, word);
    }
    let open = open(&m.dir);
    let chosen: Vec<&Value> = open.iter().filter(|k| word == "all" || k["path"] == word).collect();
    if chosen.is_empty() {
        anyhow::bail!(
            "{}",
            if open.is_empty() {
                "there is no pending template correction to take".to_string()
            } else {
                format!(
                    "no such correction: {word}. There are: {}",
                    open.iter().filter_map(|k| k["path"].as_str()).collect::<Vec<_>>().join(", ")
                )
            }
        );
    }
    let mut text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let mut lines = Vec::new();
    for k in chosen {
        let path = k["path"].as_str().unwrap_or("");
        text = if k["now"].is_null() { jsonc::remove_member(&text, path) } else { jsonc::set(&text, path, &k["now"]) }
            .map_err(|e| anyhow::anyhow!("{path}: {e}"))?;
        lines.push(format!("{path}: {} -> {} (the template's)", short(&k["yours"]), short(&k["now"])));
    }
    super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &text)?;
    super::run::save(&m.dir, &text)?;
    if word == "all" {
        lines.extend(update_boards(m, word).unwrap_or_default().into_iter().filter(|l| !l.starts_with("from the printer's next start")));
    }
    lines.push(format!("from the printer's next start; `scribbler hw {} undo` takes it back", m.id));
    Ok(lines)
}

/// The boards the library has a newer revision of that a start did not take (`hw ID update boards.NAME|all`), or
/// that were taken back since: the library's taken.
fn update_boards(m: &crate::machine::Machine, word: &str) -> anyhow::Result<Vec<String>> {
    let (mut text, mut lock) = (
        std::fs::read_to_string(m.dir.join(crate::hw::FILE))?,
        read_json(&m.dir.join(LOCK)).ok_or_else(|| anyhow::anyhow!("{LOCK} does not read"))?,
    );
    let config = m.dir.join("cfg-now");
    let mut lines = Vec::new();
    for (name, is, from, to) in boards_left(&text, &lock) {
        if word != "all" && word != format!("boards.{name}") {
            continue;
        }
        text = take_board(&m.dir, &config, &text, &mut lock, &name, &is, to).map_err(|e| anyhow::anyhow!("boards.{name}: {e}"))?;
        lines.push(format!("boards.{name}: {is} rev {from} -> {to} (the library's)"));
    }
    if lines.is_empty() {
        anyhow::bail!("there is no pending board correction to take{}", if word == "all" { String::new() } else { format!(" as {word}") });
    }
    lines.push(format!("from the printer's next start; `scribbler hw {} undo` takes it back", m.id));
    Ok(lines)
}

/// The boards of a printer's file the library has a correction of that the printer has not taken: (name, is, the
/// revision used, the library's).
pub fn pending_boards(dir: &Path) -> Vec<(String, String, u64, u64)> {
    let (Ok(text), Some(lock)) = (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) else {
        return Vec::new();
    };
    let mut out: Vec<(String, String, u64, u64)> =
        board_corrections(&text, &lock).into_iter().map(|(n, i, f, t, _)| (n, i, f, t)).collect();
    out.extend(taken_back(&text, &lock));
    out
}

/// Takes the library's correction of one board now (`add-kit`, for a connector the kit needs): the line said.
pub fn take_now(dir: &Path, name: &str) -> anyhow::Result<String> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    let mut lock = read_json(&dir.join(LOCK)).ok_or_else(|| anyhow::anyhow!("{LOCK} does not read"))?;
    let (_, is, from, to) =
        pending_boards(dir).into_iter().find(|(n, ..)| n == name).ok_or_else(|| anyhow::anyhow!("board {name}: no correction pending"))?;
    let old = Defs::from_lock(&lock)
        .board(&jsonc::parse(&text).map(|d| d.value["boards"][name].clone()).unwrap_or_default())
        .cloned()
        .unwrap_or_default();
    let lib = library::get("boards", &is).cloned().unwrap_or_default();
    take_board(dir, &dir.join("cfg-now"), &text, &mut lock, name, &is, to).map_err(|e| anyhow::anyhow!("boards.{name}: {e}"))?;
    Ok(format!("board correction taken ({is} rev {from} -> {to}, board {name}): {}", board_changes(&old, &lib)))
}

/// The boards whose library revision is newer than the one the file uses and was not taken: left at a start, or
/// taken back since. (name, is, the revision used, the library's)
fn boards_left(text: &str, lock: &Value) -> Vec<(String, String, u64, u64)> {
    let mut out: Vec<(String, String, u64, u64)> =
        board_corrections(text, lock).into_iter().filter(|c| c.4.is_some()).map(|(n, i, f, t, _)| (n, i, f, t)).collect();
    out.extend(taken_back(text, lock));
    out
}

/// Boards whose library revision is in the lock already (a correction taken once) but which the file does not use.
fn taken_back(text: &str, lock: &Value) -> Vec<(String, String, u64, u64)> {
    let Ok(doc) = jsonc::parse(text) else { return Vec::new() };
    let defs = Defs::from_lock(lock);
    doc.value["boards"]
        .as_object()
        .into_iter()
        .flatten()
        .filter_map(|(name, b)| {
            let (is, key) = (b["is"].as_str()?, defs.board_id(b)?);
            let lib = library::get("boards", is)?["rev"].as_u64()?;
            let uses = lock["definitions"][format!("boards/{key}")]["rev"].as_u64().unwrap_or(0);
            (uses < lib && held(lock, is).iter().any(|(_, r)| *r == lib)).then(|| (name.clone(), is.to_string(), uses, lib))
        })
        .collect()
}

/// The revisions of a board the lock holds: (its key, the revision), the first taken first.
fn held(lock: &Value, is: &str) -> Vec<(String, u64)> {
    let first = format!("boards/{is}");
    let mut out: Vec<(String, u64)> = lock["definitions"]
        .as_object()
        .into_iter()
        .flatten()
        .filter(|(k, _)| **k == first || k.strip_prefix(&first).is_some_and(|rest| rest.starts_with('@')))
        .map(|(k, v)| (k.clone(), v["rev"].as_u64().unwrap_or(0)))
        .collect();
    out.sort_by_key(|(k, _)| *k != first);
    out
}

/// A board correction that stands for a board of the file: (its name, is, the revision the file uses, the library's,
/// why it was not taken: None where it can be).
fn board_corrections(text: &str, lock: &Value) -> Vec<(String, String, u64, u64, Option<String>)> {
    let Ok(doc) = jsonc::parse(text) else { return Vec::new() };
    let defs = Defs::from_lock(lock);
    let mut out = Vec::new();
    for (name, b) in doc.value["boards"].as_object().into_iter().flatten() {
        let (Some(is), Some(key)) = (b["is"].as_str(), defs.board_id(b)) else { continue };
        let held = held(lock, is);
        let (Some(lib), Some(newest)) = (library::get("boards", is).and_then(|d| d["rev"].as_u64()), held.iter().map(|(_, r)| *r).max())
        else {
            continue;
        };
        let uses = lock["definitions"][format!("boards/{key}")]["rev"].as_u64().unwrap_or(0);
        if lib <= newest || held.iter().any(|(_, r)| *r == lib) {
            continue;
        }
        let why = if uses != newest {
            Some(format!("the file names revision {uses} of it (\"rev\"), an earlier one than the lock's newest ({newest})"))
        } else if Defs::edited_by_hand(lock, &format!("boards/{key}")) {
            Some(format!("this printer's copy of the board ({LOCK}, \"boards/{key}\") was edited by hand"))
        } else {
            None
        };
        out.push((name.clone(), is.to_string(), uses, lib, why));
    }
    out
}

/// What changed in a board from one revision to the other, shortly ("connectors.FAN_HOTEND.active nothing -> \"low\"").
fn board_changes(old: &Value, new: &Value) -> String {
    let mut diffs = Vec::new();
    differences(old, new, "", &mut diffs);
    let said: Vec<String> = diffs
        .iter()
        .filter(|(p, _, _)| p != "rev" && !p.starts_with("sources") && !p.ends_with(".note") && p != "about")
        .map(|(p, was, now)| format!("{p} {} -> {}", short(was), short(now)))
        .collect();
    if said.is_empty() {
        "its notes".to_string()
    } else {
        said.join(", ")
    }
}

/// The board's library revision taken into the lock and the file (the entry's "rev"): one save in the history.
fn take_board(dir: &Path, config: &Path, text: &str, lock: &mut Value, name: &str, is: &str, lib_rev: u64) -> Result<String, String> {
    let lib = library::get("boards", is).ok_or("the library does not have it")?.clone();
    let mut new_lock = lock.clone();
    new_lock["definitions"][format!("boards/{is}@{lib_rev}")] = json!({"rev": lib_rev, "hash": super::hash(&lib), "definition": lib});
    let new_text = jsonc::set(text, &format!("boards.{name}.rev"), &json!(lib_rev))?;
    super::lowered_text_with(dir, config, &new_text, Defs::from_lock(&new_lock))
        .map_err(|e| format!("the hardware file would not run with it ({})", format!("{e:#}").lines().next().unwrap_or("")))?;
    write_json(&dir.join(LOCK), &new_lock).map_err(|e| format!("{LOCK} could not be written ({e})"))?;
    if let Err(e) = super::run::save(dir, &new_text) {
        let _ = write_json(&dir.join(LOCK), lock);
        return Err(format!("the hardware file could not be written ({e})"));
    }
    *lock = new_lock;
    Ok(new_text)
}

/// At a start (after the template's corrections): the boards the library has a newer revision of.
fn boards_at_start(dir: &Path, config: &Path) -> Vec<String> {
    let (Ok(mut text), Some(mut lock)) = (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) else {
        return Vec::new();
    };
    let mut lines = Vec::new();
    let mut record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let before = record.len();
    for (name, is, from, to, why) in board_corrections(&text, &lock) {
        let old = Defs::from_lock(&lock)
            .board(&jsonc::parse(&text).map(|d| d.value["boards"][&name].clone()).unwrap_or_default())
            .cloned()
            .unwrap_or_default();
        let lib = library::get("boards", &is).cloned().unwrap_or_default();
        let at = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        let why = match why {
            Some(w) => Some(w),
            None => match take_board(dir, config, &text, &mut lock, &name, &is, to) {
                Ok(t) => {
                    text = t;
                    let what = board_changes(&old, &lib);
                    lines.push(format!("board correction taken ({is} rev {from} -> {to}, board {name}): {what} - this printer's copy was the library's; `scribbler hw ID undo` takes it back"));
                    record.push(json!({"at": at, "board": name, "is": is, "from_rev": from, "to_rev": to, "changed": what}));
                    None
                }
                Err(e) => Some(e),
            },
        };
        if let Some(w) = why {
            // said once per revision: the record has it already
            if !record.iter().any(|r| r["board"] == json!(name) && r["to_rev"] == json!(to) && r["kept"].is_string()) {
                record.push(json!({"at": at, "board": name, "is": is, "from_rev": from, "to_rev": to, "kept": w}));
            }
            lines.push(board_kept_line(&name, &is, from, to, &w));
        }
    }
    if record.len() != before {
        let skip = record.len().saturating_sub(10);
        let _ = write_json(&dir.join(RECORD), &Value::Array(record.into_iter().skip(skip).collect()));
    }
    lines
}

fn board_kept_line(name: &str, is: &str, from: u64, to: u64, why: &str) -> String {
    format!("board correction NOT taken ({is} rev {from} -> {to}, board {name}): {why}; it stays unchanged. `scribbler hw ID update boards.{name}` takes the library's")
}

/// For `hw ID` and the config check: the board corrections that stand untaken, and those taken at a start that the
/// file still has.
pub fn board_lines(dir: &Path) -> Vec<String> {
    let (Ok(text), Some(lock)) = (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) else {
        return Vec::new();
    };
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let doc = jsonc::parse(&text).map(|d| d.value).unwrap_or_default();
    let mut out = Vec::new();
    for r in record.iter().filter(|r| r["board"].is_string() && r["kept"].is_null()) {
        let name = r["board"].as_str().unwrap_or("");
        // the newest record of the board only, and only while the file still names that revision
        if record.iter().rev().find(|x| x["board"] == r["board"]).is_some_and(|x| std::ptr::eq(x, r))
            && doc["boards"][name]["rev"] == r["to_rev"]
        {
            out.push(format!(
                "board correction taken at a start ({} rev {} -> {}, board {name}): {}",
                r["is"].as_str().unwrap_or(""),
                r["from_rev"],
                r["to_rev"],
                r["changed"].as_str().unwrap_or("")
            ));
        }
    }
    out.extend(
        board_corrections(&text, &lock)
            .into_iter()
            .filter_map(|(name, is, from, to, why)| why.map(|w| board_kept_line(&name, &is, from, to, &w))),
    );
    out.extend(taken_back(&text, &lock).into_iter().map(|(name, is, from, to)| format!("board correction taken back ({is} rev {to} -> {from}, board {name}): the file uses rev {from}; `scribbler hw ID update boards.{name}` takes rev {to} again")));
    out
}

/// For the config check: the board corrections a start did not take, that still stand.
pub fn boards_not_taken(dir: &Path) -> Vec<String> {
    let (Ok(text), Some(lock)) = (std::fs::read_to_string(dir.join(crate::hw::FILE)), read_json(&dir.join(LOCK))) else {
        return Vec::new();
    };
    board_corrections(&text, &lock)
        .into_iter()
        .filter_map(|(name, is, from, to, why)| why.map(|w| board_kept_line(&name, &is, from, to, &w)))
        .collect()
}
