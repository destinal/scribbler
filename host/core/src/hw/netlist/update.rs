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

use super::{jsonc, LOCK};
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
    if s.chars().count() > 60 { format!("{}...", s.chars().take(60).collect::<String>()) } else { s }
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
    if !taken.is_empty() {
        // only what still reads and runs
        if let Err(e) = super::lowered_text(dir, config, &new_text) {
            return vec![format!("note: the template {id} has corrections since this printer took it (rev {from_rev} -> {to_rev}); they were NOT taken, because the hardware file \
                                 would not run with them ({}): it stays as it is", format!("{e:#}").lines().next().unwrap_or(""))];
        }
        if let Err(e) = super::run::save(dir, &new_text) {
            return vec![format!("note: the template {id}'s corrections could not be written ({e}): the hardware file stays as it is")];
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
    let mut record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    record.push(json!({"at": std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0),
                       "template": id, "from_rev": from_rev, "to_rev": to_rev, "taken": taken, "kept": kept}));
    let skip = record.len().saturating_sub(10);
    let _ = write_json(&dir.join(RECORD), &Value::Array(record.into_iter().skip(skip).collect()));
    lines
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

/// For `hw ID`: the corrections taken at the last start that found any, and the user's values that were left.
pub fn lines(dir: &Path) -> Vec<String> {
    let record: Vec<Value> = read_json(&dir.join(RECORD)).and_then(|v| v.as_array().cloned()).unwrap_or_default();
    let mut out = Vec::new();
    let file = std::fs::read_to_string(dir.join(crate::hw::FILE)).ok().and_then(|t| jsonc::parse(&t).ok());
    if let (Some(last), Some(file)) = (record.last(), file) {
        for t in last["taken"].as_array().into_iter().flatten() {
            // (taken back since, or changed again: the file's value is the user's, nothing to say)
            if without_run(jsonc::at(&file.value, t["path"].as_str().unwrap_or(""))) != t["now"] {
                continue;
            }
            out.push(format!("template correction taken at a start ({} rev {} -> {}): {} {} -> {}", last["template"].as_str().unwrap_or(""), last["from_rev"], last["to_rev"],
                             t["path"].as_str().unwrap_or(""), short(&t["was"]), short(&t["now"])));
        }
    }
    out.extend(open(dir).iter().map(kept_line));
    out
}

/// `hw ID update PATH|all`: takes the template's value where the user's own was left at a correction.
pub fn update(m: &crate::machine::Machine, word: &str) -> anyhow::Result<Vec<String>> {
    let open = open(&m.dir);
    let chosen: Vec<&Value> = open.iter().filter(|k| word == "all" || k["path"] == word).collect();
    if chosen.is_empty() {
        anyhow::bail!("{}", if open.is_empty() { "there is no template correction that was left for you to take".to_string() }
                            else { format!("no such correction: {word}. There are: {}", open.iter().filter_map(|k| k["path"].as_str()).collect::<Vec<_>>().join(", ")) });
    }
    let mut text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let mut lines = Vec::new();
    for k in chosen {
        let path = k["path"].as_str().unwrap_or("");
        text = if k["now"].is_null() { jsonc::remove_member(&text, path) } else { jsonc::set(&text, path, &k["now"]) }.map_err(|e| anyhow::anyhow!("{path}: {e}"))?;
        lines.push(format!("{path}: {} -> {} (the template's)", short(&k["yours"]), short(&k["now"])));
    }
    super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &text)?;
    super::run::save(&m.dir, &text)?;
    lines.push(format!("from the printer's next start; `scribbler hw {} undo` takes it back", m.id));
    Ok(lines)
}
