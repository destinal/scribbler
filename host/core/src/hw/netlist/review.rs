//! A draft's review (hw-netlist-design.md, section 6): `scribbler hw ID review` lists what the import
//! (`draft`) was not sure of, least certain first, each with its line in hardware.json and the line of
//! printer.cfg it came from; `confirm` settles an item (its mark goes), editing a marked value settles
//! it too; `accept` ends the draft. Nothing forces a review: the marks stay until dealt with.
//!
//! The marks are in the file beside what they are about: a part's `"marks": {"watts": "guessed"}`, a
//! joint's or a body's (`mechanics.joints.x.marks`). The `"draft"` block has the rest: what is
//! undecided, the sections that became no part, what the parts do not carry.

use super::{draft, jsonc};
use serde_json::Value;
use std::path::Path;

/// The marked values of a machine file: (its path - "parts.hotend.watts", "mechanics.joints.x.mm_per_rev" -, its mark).
pub fn marks_of(file: &Value) -> Vec<(String, String)> {
    let mut out = Vec::new();
    for (under, owners) in
        [("parts", &file["parts"]), ("mechanics.joints", &file["mechanics"]["joints"]), ("mechanics.bodies", &file["mechanics"]["bodies"])]
    {
        for (id, o) in owners.as_object().into_iter().flatten() {
            for (key, mark) in o["marks"].as_object().into_iter().flatten() {
                if let Some(mark) = mark.as_str() {
                    out.push((format!("{under}.{id}.{key}"), mark.to_string()));
                }
            }
        }
    }
    out
}

/// Where a marked value's mark is written: "parts.hotend.watts" -> "parts.hotend.marks.watts".
fn mark_path(item: &str) -> Option<String> {
    let (owner, key) = item.rsplit_once('.')?;
    Some(format!("{owner}.marks.{key}"))
}

/// Where the value itself is: a part's parameter under "set", anything else beside the marks.
fn value_path(file: &Value, item: &str) -> String {
    let Some((owner, key)) = item.rsplit_once('.') else { return item.to_string() };
    if !jsonc::at(file, &format!("{owner}.set.{key}")).is_null() {
        format!("{owner}.set.{key}")
    } else {
        format!("{owner}.{key}")
    }
}

/// Is this file a draft still (made by an import and not accepted)?
pub fn is_draft(file: &Value) -> bool {
    file["draft"].is_object() && file["draft"]["accepted"] != true
}

/// The lists of the draft block, least certain first: (key, what its items are called).
const LISTS: &[(&str, &str)] = &[("undecided", "Undecided"), ("unread", "Not read"), ("not_carried", "Not carried")];

/// How many items a review would list.
pub fn open_items(file: &Value) -> usize {
    marks_of(file).len() + LISTS.iter().map(|(k, _)| file["draft"][*k].as_array().map_or(0, Vec::len)).sum::<usize>()
}

/// "Draft: from printer.cfg, not reviewed (12 items)" - None for a file that is no draft.
pub fn status_line(file: &Value) -> Option<String> {
    if !is_draft(file) {
        return None;
    }
    let n = open_items(file);
    let from = file["draft"]["from"].as_str().unwrap_or("printer.cfg");
    Some(match n {
        0 => format!("Draft: from {from}, nothing left to review (`accept` ends the draft)"),
        1 => format!("Draft: from {from}, not reviewed (1 item)"),
        n => format!("Draft: from {from}, not reviewed ({n} items)"),
    })
}

/// One item of a review.
#[derive(Debug, Clone, PartialEq)]
pub struct Item {
    /// what `confirm` takes: "parts.hotend.watts", "draft.unread[0]"
    pub path: String,
    /// "guessed", "inferred", "from-config"; "undecided", "unread", "not_carried"
    pub mark: String,
    /// the item in a line
    pub what: String,
    /// its line in hardware.json
    pub line: Option<usize>,
    /// "printer.cfg:45 [stepper_x] rotation_distance"
    pub from: Option<String>,
}

/// The items of a review, least certain first.
pub fn items(text: &str) -> anyhow::Result<Vec<Item>> {
    let doc = jsonc::parse(text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))?;
    let file = &doc.value;
    let mut out = Vec::new();
    for (key, _) in LISTS {
        for (n, it) in file["draft"][*key].as_array().into_iter().flatten().enumerate() {
            let path = format!("draft.{key}[{n}]");
            let (what, from) = match *key {
                "undecided" => {
                    (it["what"].as_str().unwrap_or("").to_string(), it["at"].as_str().filter(|a| a.contains(':')).map(str::to_string))
                }
                "unread" => (
                    format!(
                        "[{}]: {} ({})",
                        it["section"].as_str().unwrap_or(""),
                        it["why"].as_str().unwrap_or(""),
                        it["pins"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join("; ")
                    ),
                    it["at"].as_str().map(str::to_string),
                ),
                _ => (
                    format!(
                        "{} (\"{}\"): printer.cfg has it and today's runtime simulates it, but the draft's parts do not say it yet",
                        it["what"].as_str().unwrap_or(""),
                        it["key"].as_str().unwrap_or("")
                    ),
                    None,
                ),
            };
            out.push(Item { line: doc.line(&path), path, mark: key.to_string(), what, from });
        }
    }
    let marked = marks_of(file);
    let lines = &file["draft"]["lines"];
    for mark in draft::MARKS
        .iter()
        .map(|m| m.to_string())
        .chain(marked.iter().map(|(_, m)| m.clone()).filter(|m| !draft::MARKS.contains(&m.as_str())))
    {
        for (path, _) in marked.iter().filter(|(_, m)| *m == mark) {
            if out.iter().any(|i| &i.path == path) {
                continue;
            }
            let at = value_path(file, path);
            let value = jsonc::at(file, &at);
            // the line of printer.cfg: the item's own, else its part's or joint's
            let owner = path.rsplit_once('.').map(|(o, _)| o).unwrap_or(path);
            let from = lines[path.as_str()].as_str().or(lines[owner].as_str()).map(str::to_string);
            let what = if value.is_null() { path.clone() } else { format!("{path} = {}", jsonc::compact(value)) };
            out.push(Item { line: doc.line(&at), path: path.clone(), mark: mark.clone(), what, from });
        }
    }
    Ok(out)
}

fn heading(mark: &str) -> &'static str {
    match mark {
        "undecided" => "Undecided - the import could not tell",
        "unread" => "Not read - sections of printer.cfg with pins that became no part",
        "not_carried" => "Not carried - read from printer.cfg, but not in this file's parts yet",
        "guessed" => "Guessed - a default; nothing in printer.cfg says",
        "inferred" => "Inferred - from a rule or a name, not stated",
        "from-config" => "From the firmware's configuration - tuning taken as hardware",
        _ => "Marked",
    }
}

/// `scribbler hw ID review`: the items by mark, numbered.
pub fn review(dir: &Path) -> anyhow::Result<Vec<String>> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    let file = jsonc::parse(&text).map(|d| d.value).unwrap_or_default();
    let all = items(&text)?;
    let mut out = Vec::new();
    match status_line(&file) {
        Some(s) => out.push(s),
        None if file["draft"]["accepted"] == true => {
            out.push(format!("Accepted draft (from {}).", file["draft"]["from"].as_str().unwrap_or("printer.cfg")))
        }
        None => out.push("Not a draft.".to_string()),
    }
    if all.is_empty() {
        out.push("Nothing to review.".to_string());
        return Ok(out);
    }
    let mut last = String::new();
    for (n, i) in all.iter().enumerate() {
        if i.mark != last {
            out.push(String::new());
            out.push(format!("{}:", heading(&i.mark)));
            last = i.mark.clone();
        }
        out.push(format!("{:>3}. {}", n + 1, i.what));
        let mut at = Vec::new();
        if let Some(l) = i.line {
            at.push(format!("{}:{l}", crate::hw::FILE));
        }
        if let Some(f) = &i.from {
            at.push(f.clone());
        }
        if i.mark == "undecided" || i.mark == "unread" || i.mark == "not_carried" {
            at.push(i.path.clone());
        }
        out.push(format!("     {}", at.join("   <-   ")));
    }
    out.push(String::new());
    out.push("Settle an item with `confirm N`, `confirm PATH` or `confirm --all MARK`; changing a marked value (`set`, `plug`) settles it too. `accept` ends the draft.".to_string());
    Ok(out)
}

/// The text without one item's mark (and without the "marks" object once it is empty), in place.
fn unmarked(text: &str, item: &str) -> Result<String, String> {
    let path = mark_path(item).ok_or_else(|| format!("\"{item}\" is not a marked value"))?;
    let text = jsonc::remove_member(text, &path)?;
    let owner = path.rsplit_once('.').map(|(o, _)| o).unwrap_or("");
    let doc = jsonc::parse(&text).map_err(|e| e.what)?;
    if jsonc::at(&doc.value, owner).as_object().is_some_and(|m| m.is_empty()) {
        return jsonc::remove_member(&text, owner);
    }
    Ok(text)
}

/// A value was changed by hand or by command: its mark goes (`edit::set`, `edit::plug`). `owner`: "parts.hotend";
/// `key`: the parameter or key changed. The text as it was where there is no such mark.
pub fn edited(text: &str, owner: &str, key: &str) -> String {
    // (only a draft's marks are a list of things to settle; a template's stay, as the template has them)
    if !super::jsonc::parse(text).is_ok_and(|f| f.value["draft"].is_object()) {
        return text.to_string();
    }
    let key = key.strip_prefix("set.").unwrap_or(key);
    let Ok(doc) = jsonc::parse(text) else { return text.to_string() };
    if jsonc::at(&doc.value, &format!("{owner}.marks.{key}")).is_null() {
        return text.to_string();
    }
    unmarked(text, &format!("{owner}.{key}")).unwrap_or_else(|_| text.to_string())
}

/// `scribbler hw ID confirm N|PATH... | --all [MARK]`: the items' marks go (an undecided, unread or not-carried item
/// leaves its list), in place. The new text and what to say.
pub fn confirmed(text: &str, words: &[String]) -> anyhow::Result<(String, Vec<String>)> {
    let all = items(text)?;
    let mut chosen: Vec<Item> = Vec::new();
    let mut i = 0;
    if words.is_empty() {
        anyhow::bail!("confirm what? An item's number or path from `review`, or --all [guessed|inferred|from-config]");
    }
    while i < words.len() {
        let w = &words[i];
        if w == "--all" {
            let mark = words.get(i + 1).filter(|m| !m.starts_with('-'));
            match mark {
                Some(m) => {
                    let m = m.replace('_', "-");
                    let m = if m == "not-carried" { "not_carried".to_string() } else { m };
                    if !all.iter().any(|it| it.mark == m) {
                        anyhow::bail!("no item is marked \"{m}\" (the marks here: {})", {
                            let mut ms: Vec<&str> = all.iter().map(|it| it.mark.as_str()).collect();
                            ms.dedup();
                            if ms.is_empty() {
                                "none".to_string()
                            } else {
                                ms.join(", ")
                            }
                        });
                    }
                    chosen.extend(all.iter().filter(|it| it.mark == m).cloned());
                    i += 1;
                }
                None => chosen.extend(all.iter().cloned()),
            }
        } else if let Ok(n) = w.parse::<usize>() {
            let Some(it) = n.checked_sub(1).and_then(|n| all.get(n)) else {
                anyhow::bail!("no item {n}: `review` lists {} item(s)", all.len())
            };
            chosen.push(it.clone());
        } else {
            let Some(it) = all.iter().find(|it| &it.path == w) else {
                anyhow::bail!("\"{w}\" is not an item of the review (`scribbler hw ID review` lists them with their paths)")
            };
            chosen.push(it.clone());
        }
        i += 1;
    }
    let mut text = text.to_string();
    let mut said = Vec::new();
    // items of the draft's lists: the last first, so that the others keep their places
    let mut listed: Vec<&Item> = chosen.iter().filter(|it| it.path.starts_with("draft.")).collect();
    listed.sort_by_key(|it| {
        std::cmp::Reverse((
            it.path.split('[').next().unwrap_or("").to_string(),
            it.path.rsplit('[').next().and_then(|n| n.trim_end_matches(']').parse::<usize>().ok()).unwrap_or(0),
        ))
    });
    listed.dedup_by_key(|it| it.path.clone());
    for it in listed {
        text = jsonc::remove_item(&text, &it.path).map_err(|e| anyhow::anyhow!("{e}"))?;
        said.push(format!("settled: {}", it.what));
    }
    let mut done: Vec<&str> = Vec::new();
    for it in chosen.iter().filter(|it| !it.path.starts_with("draft.")) {
        if done.contains(&it.path.as_str()) {
            continue;
        }
        done.push(&it.path);
        text = unmarked(&text, &it.path).map_err(|e| anyhow::anyhow!("{e}"))?;
        said.push(format!("confirmed: {} (it was {})", it.what, it.mark));
    }
    let left = jsonc::parse(&text).map(|d| open_items(&d.value)).unwrap_or(0);
    said.push(match left {
        0 => "Nothing left to review. `accept` ends the draft.".to_string(),
        1 => "1 item left to review.".to_string(),
        n => format!("{n} items left to review."),
    });
    Ok((text, said))
}

/// `scribbler hw ID confirm ...` on a printer's file.
pub fn confirm(dir: &Path, words: &[String]) -> anyhow::Result<Vec<String>> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    let (new, said) = confirmed(&text, words)?;
    super::read_text(&new, &super::defs_of(dir))?;
    super::run::save(dir, &new)?;
    Ok(said)
}

/// The text with the draft accepted, in place: its block stays (what it was made from, what was not read), with
/// `"accepted": true`.
pub fn accepted(text: &str) -> anyhow::Result<(String, Vec<String>)> {
    let doc = jsonc::parse(text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))?;
    if !doc.value["draft"].is_object() {
        anyhow::bail!("this hardware file is not a draft (it was not made by `scribbler hw import`)");
    }
    if doc.value["draft"]["accepted"] == true {
        return Ok((text.to_string(), vec!["Already accepted.".to_string()]));
    }
    let new = jsonc::set(text, "draft.accepted", &Value::Bool(true)).map_err(|e| anyhow::anyhow!("{e}"))?;
    let left = open_items(&doc.value);
    let mut said = vec!["Accepted: this hardware file is no longer a draft.".to_string()];
    if left > 0 {
        said.push(format!(
            "{left} item{} still marked or listed; `review` shows {}.",
            if left == 1 { " is" } else { "s are" },
            if left == 1 { "it" } else { "them" }
        ));
    }
    Ok((new, said))
}

/// `scribbler hw ID accept` on a printer's file.
pub fn accept(dir: &Path) -> anyhow::Result<Vec<String>> {
    let text = std::fs::read_to_string(dir.join(crate::hw::FILE))?;
    let (new, said) = accepted(&text)?;
    super::run::save(dir, &new)?;
    Ok(said)
}
