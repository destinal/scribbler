//! A hardware file drafted from printer.cfg, for the window: the draft a new printer of the user's own
//! would get (the New printer dialog shows it before the printer is made), and a draft's review on the
//! Hardware page (the items, least certain first, each with its line in hardware.json and the line of
//! printer.cfg it came from; confirm; accept). See include/scribbler.h.

use crate::{guarded, text};
use scribbler_core::hw::{self, netlist};
use scribbler_core::machine::Machine;
use serde_json::{json, Value};
use std::ffi::c_char;
use std::path::{Path, PathBuf};

/// Line `n` (from 1) of a text file, without its indentation.
fn line_of(file: &Path, n: usize) -> Option<String> {
    let text = std::fs::read_to_string(file).ok()?;
    text.lines().nth(n.checked_sub(1)?).map(|l| l.trim().to_string())
}

/// A configuration file by its name, in the folder the printer's configuration was last read into (and its
/// folders, for an included file).
fn config_file(dir: &Path, name: &str, depth: usize) -> Option<PathBuf> {
    let here = dir.join(name);
    if here.is_file() {
        return Some(here);
    }
    if depth == 0 {
        return None;
    }
    let mut folders: Vec<PathBuf> = std::fs::read_dir(dir).ok()?.flatten().map(|e| e.path()).filter(|p| p.is_dir()).collect();
    folders.sort();
    folders.iter().find_map(|d| config_file(d, name, depth - 1))
}

/// "printer.cfg:45 [stepper_x] rotation_distance" -> ("printer.cfg", 45)
fn file_and_line(from: &str) -> Option<(&str, usize)> {
    let (file, line) = from.split(' ').next()?.rsplit_once(':')?;
    Some((file, line.parse().ok()?))
}

/// # Safety
///
/// `id` is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_review_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || {
        let m = Machine::open(&id)?;
        let file = m.dir.join(hw::FILE);
        let text = std::fs::read_to_string(&file)?;
        let doc = netlist::jsonc::parse(&text).ok();
        let value = doc.as_ref().map(|d| d.value.clone()).unwrap_or_default();
        let config = m.dir.join("cfg-now");
        let items: Vec<Value> = netlist::review::items(&text)?
            .iter()
            .enumerate()
            .map(|(n, i)| {
                let from_text = i
                    .from
                    .as_deref()
                    .and_then(file_and_line)
                    .and_then(|(name, line)| config_file(&config, name, 3).and_then(|f| line_of(&f, line)));
                // (an undecided thing is about a place in the file - "boards.main": that line, not the list's own entry)
                let about = netlist::jsonc::at(&value, &i.path)["at"].as_str().filter(|a| !a.contains(':')).map(str::to_string);
                let line = match (&about, &doc) {
                    (Some(at), Some(d)) if i.path.starts_with("draft.") => d.line(at),
                    _ if i.path.starts_with("draft.") => None,
                    _ => i.line,
                };
                json!({"n": n + 1, "path": i.path, "mark": i.mark, "what": i.what, "line": line,
                       "line_text": line.and_then(|l| line_of(&file, l)), "from": i.from, "from_text": from_text})
            })
            .collect();
        Ok(json!({"draft": netlist::review::is_draft(&value), "accepted": value["draft"]["accepted"] == true,
                  "from": value["draft"]["from"], "file": hw::FILE, "items": items}))
    })
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_review_do_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let m = Machine::open(&id)?;
        let lines = match op["op"].as_str().unwrap_or("") {
            "confirm" => {
                let mut words: Vec<String> =
                    op["items"].as_array().into_iter().flatten().filter_map(|p| p.as_str().map(str::to_string)).collect();
                if let Some(mark) = op["all"].as_str() {
                    words.push("--all".to_string());
                    if !mark.is_empty() {
                        words.push(mark.to_string());
                    }
                }
                netlist::review::confirm(&m.dir, &words)?
            }
            "accept" => netlist::review::accept(&m.dir)?,
            other => anyhow::bail!("nvm_hw_review_do_json: no such op \"{other}\""),
        };
        Ok(json!({"lines": lines}))
    })
}

/// How many values of a drafted file carry each mark: {"guessed": 5, "inferred": 4, "from-config": 5}.
fn mark_counts(file: &Value) -> Value {
    let mut counts = serde_json::Map::new();
    for (_, mark) in netlist::review::marks_of(file) {
        let n = counts.get(&mark).and_then(Value::as_u64).unwrap_or(0);
        counts.insert(mark, json!(n + 1));
    }
    Value::Object(counts)
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_hw_draft_json(cfg: *const c_char, options: *const c_char) -> *mut c_char {
    let (cfg, options) = (text(cfg), text(options));
    guarded(move || {
        let options: Value = if options.trim().is_empty() { json!({}) } else { serde_json::from_str(&options)? };
        let pairs: Vec<(String, String)> = options
            .as_object()
            .into_iter()
            .flatten()
            .filter_map(|(k, v)| v.as_str().filter(|v| !v.is_empty()).map(|v| (k.clone(), v.to_string())))
            .collect();
        let d = netlist::draft::draft(Path::new(&cfg), &netlist::draft::Options::from_pairs(&pairs)?)?;
        let block = &d.file["draft"];
        // (each chip's board with its plain name, as the library has it)
        let boards = hw::library::list("boards");
        let mut chips = block["chips"].clone();
        for c in chips.as_array_mut().into_iter().flatten() {
            for key in ["board", "runner_up"] {
                let name = c[key].as_str().and_then(|id| boards.iter().find(|(b, _)| b.as_str() == id)).map(|(_, d)| d["name"].clone());
                if let Some(name) = name.filter(|n| n.is_string()) {
                    c[format!("{key}_name")] = name;
                }
            }
        }
        Ok(json!({"said": d.said, "from": block["from"], "chips": chips, "undecided": block["undecided"],
                  "unread": block["unread"], "not_carried": block["not_carried"],
                  "boards": d.file["boards"].as_object().map_or(0, |b| b.len()), "parts": d.file["parts"].as_object().map_or(0, |p| p.len()),
                  "marks": mark_counts(&d.file)}))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_source_line_is_told_apart_into_file_and_line() {
        assert_eq!(file_and_line("printer.cfg:45 [stepper_x] rotation_distance"), Some(("printer.cfg", 45)));
        assert_eq!(file_and_line("macros.cfg:7 [gcode_macro A]"), Some(("macros.cfg", 7)));
        assert_eq!(file_and_line("boards.main"), None);
    }

    #[test]
    fn a_line_of_a_file_and_an_included_file_in_a_folder_are_found() {
        let d = std::env::temp_dir().join(format!("scribbler-hwdraft-{}", std::process::id()));
        std::fs::create_dir_all(d.join("extras")).unwrap();
        std::fs::write(d.join("printer.cfg"), "[stepper_x]\n  rotation_distance: 40\n").unwrap();
        std::fs::write(d.join("extras/fan.cfg"), "[fan]\npin: PA8\n").unwrap();
        assert_eq!(line_of(&d.join("printer.cfg"), 2).as_deref(), Some("rotation_distance: 40"));
        assert_eq!(line_of(&d.join("printer.cfg"), 0), None);
        assert_eq!(line_of(&d.join("printer.cfg"), 9), None);
        assert_eq!(config_file(&d, "fan.cfg", 3), Some(d.join("extras/fan.cfg")));
        assert_eq!(config_file(&d, "none.cfg", 3), None);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn the_marks_of_a_file_are_counted() {
        let f = json!({"parts": {"bed": {"marks": {"watts": "guessed"}}, "hotend": {"marks": {"watts": "guessed", "at": "from-config"}}}});
        assert_eq!(mark_counts(&f), json!({"guessed": 2, "from-config": 1}));
    }
}
