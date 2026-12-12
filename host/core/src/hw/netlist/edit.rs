//! Editing a printer's hardware file by command (hw-netlist-design.md 9.1, phase 4): a value of a
//! part set, a part plugged elsewhere, added in the one-line form, removed, renamed - each
//! written IN PLACE (`jsonc`: comments, spacing and order of a hand-written file stay), each
//! only if the file then still reads and today's runtime can run the machine, each kept in the
//! save history - and the history's own commands: `history`, `undo`, `revert STAMP|template`.
//!
//! Nothing here touches printer.cfg: after a change the config check says in one line whether
//! the firmware's configuration still agrees.

use super::{adopt, adopted, defs_of, jsonc, lint, run, Defs, HISTORY};
use crate::machine::Machine;
use serde_json::{json, Map, Value};

pub(super) fn file(m: &Machine) -> anyhow::Result<String> {
    if !adopted(&m.dir) {
        anyhow::bail!("{}", crate::hw::no_file(&m.id));
    }
    Ok(std::fs::read_to_string(m.dir.join(crate::hw::FILE))?)
}

fn at(e: String) -> anyhow::Error {
    anyhow::anyhow!("{}: {e}", crate::hw::FILE)
}

/// Writes a changed text - only if it reads and today's runtime can run it - and says when it
/// takes effect and what the config check now finds.
pub(super) fn write(m: &Machine, old: &str, new: &str, mut said: Vec<String>) -> anyhow::Result<Vec<String>> {
    if new == old {
        said.push("nothing to change: the file already has this".to_string());
        return Ok(said);
    }
    let l = super::lowered_text(&m.dir, &m.dir.join("cfg-now"), new).map_err(|e| anyhow::anyhow!("NOT done - {e:#}"))?;
    // a file from before the strict check keeps the findings it had, and a change may not add one
    if l.issues.iter().any(|i| i.strict) {
        let had: Vec<(String, String)> = super::read_text(old, &super::defs_of(&m.dir))
            .map(|(_, issues)| issues.into_iter().filter(|i| i.strict).map(|i| (i.path, i.what)).collect())
            .unwrap_or_default();
        let added: Vec<String> =
            l.issues.iter().filter(|i| i.strict && !had.contains(&(i.path.clone(), i.what.clone()))).map(|i| i.say()).collect();
        if !added.is_empty() {
            anyhow::bail!(
                "NOT done - the hardware file would have {} error(s) more; nothing was changed:\n{}",
                added.len(),
                added.join("\n")
            );
        }
    }
    for i in l.issues.iter().filter(|i| i.level == super::Level::Warning) {
        said.push(format!("{}: {}", if i.strict { "error (it was there before)" } else { "warning" }, i.say()));
    }
    run::save(&m.dir, new)?;
    if !l.issues.iter().any(|i| i.strict) {
        super::hold_strict(&m.dir);
    }
    // OpenAMS's bridge and the AMS at the end of its chain: plugged in or out of the running printer now
    let live = if m.running() { crate::openams::sync(m, old, new) } else { None };
    match live {
        Some((lines, true)) => {
            said.extend(lines);
            said.push(format!("`scribbler hw {} undo` takes it back (at the printer's next start)", m.id));
        }
        _ => {
            said.push(if m.running() { format!("from the printer's next start: stop it and start it whole (scribbler stop {0}; scribbler start {0}); `scribbler hw {0} undo` takes it back", m.id) }
                      else { format!("from the printer's next start; `scribbler hw {} undo` takes it back", m.id) });
            said.extend(live.map(|(l, _)| l).unwrap_or_default());
        }
    }
    if let Ok(report) = lint::of_printer(m, false) {
        said.push(report.line(&m.id));
    }
    Ok(said)
}

/// A value as its parameter's declaration wants it: one of its `values`, a number, else a text.
fn typed(decl: &Value, text: &str) -> Value {
    // a list (a window "from, to"): its items by commas
    if decl["default"].is_array() {
        let item = json!({"default": decl["default"][0].clone()});
        return Value::Array(text.split(',').map(|t| typed(&item, t.trim())).collect());
    }
    if let Some(allowed) = decl["values"].as_array() {
        #[expect(clippy::cmp_owned, reason = "to_string is a number's or a bool's JSON text; `*v == text` would match strings only")]
        if let Some(v) = allowed.iter().find(|v| v.as_str() == Some(text) || v.to_string() == text) {
            return v.clone();
        }
    }
    if decl["default"].is_number() || decl.is_null() {
        if let Ok(n) = text.parse::<i64>() {
            return json!(n);
        }
        if let Ok(n) = text.parse::<f64>() {
            return json!(n);
        }
    }
    json!(text)
}

/// Where a key of the one-line form goes in a part: (path under the part, the value).
/// A parameter of the part's type goes under "set"; the part's own keys stay at its top.
pub(super) fn placed(defs: &Defs, is: &str, key: &str, text: &str) -> anyhow::Result<(String, Value)> {
    let params = &defs.get("devices", is).map(|t| t["netlist"]["params"].clone()).unwrap_or(Value::Null);
    Ok(match key {
        "drives" | "senses" | "cfg" | "note" | "label" | "is" | "feeds_from" | "run" | "kit" => (key.to_string(), json!(text)),
        "on" => (key.to_string(), on_value(text)),
        "shared" | "enabled" => (
            key.to_string(),
            match text {
                "true" | "on" | "yes" => json!(true),
                "false" | "off" | "no" => json!(false),
                _ => anyhow::bail!("{key}: true or false, not \"{text}\""),
            },
        ),
        // at=x:-12 (the joint and the place along it), or at.pos=-12
        "at" => {
            let (joint, pos) = text.split_once(':').ok_or_else(|| anyhow::anyhow!("at=JOINT:POSITION, such as at=x:-12"))?;
            ("at".to_string(), json!({"joint": joint, "pos": typed(&Value::Null, pos)}))
        }
        k if k.starts_with("at.") || k.starts_with("mount.") => (k.to_string(), typed(&Value::Null, text)),
        k if !params[k].is_null() => (format!("set.{k}"), typed(&params[k], text)),
        k => {
            let names: Vec<String> = params.as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
            anyhow::bail!("a {is} has no parameter \"{k}\"{}. Its parameters: {}; of every part: on, drives, senses, cfg (Klipper's section for it), label (its plain name), note, at=JOINT:POS, mount.body",
                          super::meant(k, names.iter()), if names.is_empty() { "none".to_string() } else { names.join(", ") })
        }
    })
}

/// "main.X_MOTOR", "main.mcu.PA8", or signal by signal "step=main.mcu.PA1,dir=main.mcu.PA2".
fn on_value(text: &str) -> Value {
    if text.contains('=') {
        Value::Object(text.split(',').filter_map(|w| w.split_once('=')).map(|(k, v)| (k.trim().to_string(), json!(v.trim()))).collect())
    } else {
        json!(text)
    }
}

fn part<'a>(doc: &'a jsonc::Doc, name: &str) -> anyhow::Result<&'a Value> {
    doc.value["parts"].get(name).ok_or_else(|| {
        let names: Vec<String> = doc.value["parts"].as_object().map(|p| p.keys().cloned().collect()).unwrap_or_default();
        anyhow::anyhow!("the hardware file has no part \"{name}\"{}: {}", super::meant(name, names.iter()), names.join(", "))
    })
}

fn parsed(text: &str) -> anyhow::Result<jsonc::Doc> {
    jsonc::parse(text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))
}

/// `hw ID set PART key=value ...`: a parameter, where it is plugged, what it drives or senses,
/// Klipper's section, a note. `key=` with nothing after it takes the key out (the type's default again).
pub fn set(m: &Machine, name: &str, pairs: &[(String, String)]) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let defs = defs_of(&m.dir);
    let mut text = old.clone();
    let mut said = Vec::new();
    for (key, value) in pairs {
        let doc = parsed(&text)?;
        let p = part(&doc, name)?;
        let is = p["is"].as_str().unwrap_or("");
        if value.is_empty() {
            let path = match key.as_str() {
                k if !defs.get("devices", is).map(|t| t["netlist"]["params"][k].is_null()).unwrap_or(true) => {
                    format!("parts.{name}.set.{k}")
                }
                k => format!("parts.{name}.{k}"),
            };
            if jsonc::at(&doc.value, &path).is_null() {
                said.push(format!("{name}: {key} is not set"));
                continue;
            }
            text = jsonc::remove_member(&text, &path).map_err(at)?;
            said.push(format!("{name}: {key} taken out (it was {})", jsonc::compact(jsonc::at(&doc.value, &path))));
            continue;
        }
        let (sub, new) = placed(&defs, is, key, value)?;
        let path = format!("parts.{name}.{sub}");
        let was = jsonc::at(&doc.value, &path).clone();
        text = jsonc::set(&text, &path, &new).map_err(at)?;
        // (a value of a draft that was marked uncertain: changed by hand, it is settled - `review`)
        text = super::review::edited(&text, &format!("parts.{name}"), &sub);
        let line = parsed(&text).ok().and_then(|d| d.line(&path)).map(|l| format!("   ({}:{l})", crate::hw::FILE)).unwrap_or_default();
        said.push(if was.is_null() {
            format!("{name}: {key} = {}{line}", jsonc::compact(&new))
        } else {
            format!("{name}: {key} = {} (it was {}){line}", jsonc::compact(&new), jsonc::compact(&was))
        });
        // a value nothing of today's simulated machine uses is kept all the same - and said to be so
        if let (Some(param), Ok((machine, _))) = (sub.strip_prefix("set."), super::read_text(&text, &defs)) {
            if let Some((_, why)) =
                machine.part(name).map(|p| super::bridge::not_used(&machine, p)).unwrap_or_default().into_iter().find(|(k, _)| k == param)
            {
                said.push(format!("{name}: saved; today's simulated machine does not use this value ({why})"));
            }
        }
    }
    write(m, &old, &text, said)
}

/// `hw ID plug PART WHERE`: the part moved to another connector or pin.
pub fn plug(m: &Machine, name: &str, to: &str) -> anyhow::Result<Vec<String>> {
    set(m, name, &[("on".to_string(), to.to_string())])
}

/// The AMS units of the printer's Cortex Bridge plugged in again in this order, in one change: the first into the
/// buffer's AMS port, each other into the OUT port of the one before (the Hardware page's "Change order").
pub fn ams_order(m: &Machine, order: &[String]) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let f = crate::openams::fitted(m).ok_or_else(|| anyhow::anyhow!("Nothing was changed: this printer has no Cortex Bridge"))?;
    let buffer =
        f.buffer.clone().ok_or_else(|| anyhow::anyhow!("Nothing was changed: {} has no filament buffer on its BUFFER port", f.name))?;
    let mut have: Vec<&str> = f.units.iter().map(|u| u.name.as_str()).collect();
    let mut want: Vec<&str> = order.iter().map(String::as_str).collect();
    have.sort_unstable();
    want.sort_unstable();
    if have != want {
        anyhow::bail!("Nothing was changed: the new order names each AMS of the chain once ({})", have.join(", "));
    }
    let mut text = old.clone();
    let mut said = Vec::new();
    for (i, name) in order.iter().enumerate() {
        let on = if i == 0 { format!("{buffer}.AMS") } else { format!("{}.OUT", order[i - 1]) };
        if f.units.iter().position(|u| u.name == *name) != Some(i) {
            said.push(format!("{name}: on {on}"));
        }
        text = jsonc::set(&text, &format!("parts.{name}.on"), &serde_json::json!(on)).map_err(at)?;
    }
    write(m, &old, &text, said)
}

/// `hw ID add NAME = TYPE on WHERE [key=value ...]`: a part in the one-line form, written as a
/// line of its own after the last part.
pub fn add(m: &Machine, words: &[String]) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let defs = defs_of(&m.dir);
    // the short forms of OpenAMS's parts (`hw ID add ams-2-pro`): the long ones they stand for
    let forms: Vec<Vec<String>> = match crate::openams::short_add(m, words) {
        Some(parts) => parts?,
        None => vec![words.to_vec()],
    };
    let mut text = old.clone();
    let mut said = Vec::new();
    for w in &forms {
        let (t, line) = add_text(&text, &defs, w)?;
        text = t;
        said.push(line);
    }
    // (an AMS its serial number, from the printer and its name)
    let text = crate::openams::with_serials(&m.id, &text, &defs)?;
    let mut said = write(m, &old, &text, said)?;
    for w in &forms {
        if let Some(l) = w.first().and_then(|name| crate::openams::added_line(m, name.split('=').next().unwrap_or("").trim())) {
            said.push(l);
        }
    }
    Ok(said)
}

/// One part added to a file's text in the one-line form: (the new text, what was added).
fn add_text(old: &str, defs: &Defs, words: &[String]) -> anyhow::Result<(String, String)> {
    const HOW: &str = "hw ID add NAME = TYPE on WHERE [key=value ...]   such as: add case_fan = fan/fan on main.mcu.PA8 cfg=\"fan_generic case\"   (`scribbler parts devices` lists the types; WHERE: board.CONNECTOR, board.chip.PIN, or signal=pin,signal=pin)";
    // NAME = TYPE, NAME=TYPE, NAME =TYPE ...
    let joined = words.join(" ");
    let (name, rest) = joined.split_once('=').ok_or_else(|| anyhow::anyhow!("{HOW}"))?;
    let name = name.trim();
    let mut rest = rest.split_whitespace().peekable();
    let is = rest.next().ok_or_else(|| anyhow::anyhow!("{HOW}"))?;
    // (a part that plugs into nothing and has no signal - a lever on the head, a region of the frame - has no "on")
    let mounted_only = defs
        .get("devices", is)
        .is_some_and(|t| t["netlist"]["plugs"].is_null() && t["netlist"]["signals"].as_array().is_none_or(Vec::is_empty));
    let on = if mounted_only && rest.peek() != Some(&"on") {
        None
    } else {
        if rest.next() != Some("on") {
            anyhow::bail!("{HOW}");
        }
        Some(rest.next().ok_or_else(|| anyhow::anyhow!("{HOW}"))?)
    };
    let doc = parsed(old)?;
    if doc.value["parts"].get(name).is_some() {
        anyhow::bail!("the hardware file has a part \"{name}\" already (`scribbler hw ID set {name} ...` changes it)");
    }
    if defs.get("devices", is).is_none() {
        let all: Vec<String> =
            crate::hw::library::list("devices").into_iter().filter(|(_, d)| d["netlist"]["rule"].is_string()).map(|(id, _)| id).collect();
        anyhow::bail!(
            "no part type \"{is}\" in the library{}. Types a format 3 machine can have: {}",
            super::meant(is, all.iter()),
            all.join(", ")
        );
    }
    let mut p = Map::new();
    p.insert("is".into(), json!(is));
    if let Some(on) = on {
        p.insert("on".into(), on_value(on));
    }
    let mut set = Map::new();
    // (key=value words; a value with blanks in it comes as one word from the shell)
    let tail: Vec<&str> = if on.is_some() {
        joined
            .split_once(" on ")
            .map(|(_, t)| t)
            .unwrap_or("")
            .split_once(char::is_whitespace)
            .map(|x| x.1)
            .unwrap_or("")
            .split_whitespace()
            .collect()
    } else {
        rest.collect()
    };
    let mut pairs: Vec<(String, String)> = Vec::new();
    for w in tail {
        match w.split_once('=') {
            Some((k, v)) => pairs.push((k.to_string(), v.to_string())),
            // a word without "=": more of the value before it (cfg=fan_generic case)
            None => match pairs.last_mut() {
                Some(last) => last.1 = format!("{} {w}", last.1),
                None => anyhow::bail!("\"{w}\": {HOW}"),
            },
        }
    }
    for (k, v) in &pairs {
        let (sub, value) = placed(defs, is, k, v.trim_matches('"'))?;
        match sub.split_once('.') {
            Some(("set", param)) => {
                set.insert(param.to_string(), value);
            }
            Some((group, key)) => {
                let entry = p.entry(group.to_string()).or_insert_with(|| json!({}));
                entry[key] = value;
            }
            None => {
                p.insert(sub, value);
            }
        }
    }
    if !set.is_empty() {
        p.insert("set".into(), Value::Object(set));
    }
    let text = jsonc::add_member(old, &format!("parts.{name}"), &Value::Object(p)).map_err(at)?;
    let line = parsed(&text)
        .ok()
        .and_then(|d| d.line(&format!("parts.{name}")))
        .map(|l| format!("   ({}:{l})", crate::hw::FILE))
        .unwrap_or_default();
    let form = super::read_text(&text, defs)
        .ok()
        .and_then(|(mm, _)| mm.part(name).map(lint::part_form))
        .unwrap_or_else(|| format!("{name} = {is}{}", on.map(|o| format!(" on {o}")).unwrap_or_default()));
    Ok((text, format!("added: {form}{line}")))
}

/// A part of another type in the same place (`hw ID replace PART TYPE [key=value ...]`): what the part says
/// of itself - where it is, what it drives or senses, its section, label and note - stays; of its values those
/// the new type has too are kept, the others go, each said. The new type must fit the place (checked as the
/// file is read).
pub fn replaced(old: &str, defs: &Defs, name: &str, is: &str, pairs: &[(String, String)]) -> anyhow::Result<(String, Vec<String>)> {
    let doc = parsed(old)?;
    let p = part(&doc, name)?;
    let was = p["is"].as_str().unwrap_or("?").to_string();
    let Some(ty) = defs.get("devices", is) else {
        let all: Vec<String> =
            crate::hw::library::list("devices").into_iter().filter(|(_, d)| d["netlist"]["rule"].is_string()).map(|(id, _)| id).collect();
        anyhow::bail!("no part type \"{is}\" in the library{}", super::meant(is, all.iter()));
    };
    if was == is {
        anyhow::bail!("{name} is a {is} already (`set {name} key=value` changes its values)");
    }
    let mut said = vec![format!("{name}: {was} -> {is}")];
    let mut t = jsonc::set(old, &format!("parts.{name}.is"), &json!(is)).map_err(at)?;
    let params = ty["netlist"]["params"].as_object().cloned().unwrap_or_default();
    for (k, v) in p["set"].as_object().into_iter().flatten() {
        if params.contains_key(k) {
            said.push(format!("kept: {k}={}", jsonc::compact(v)));
        } else {
            t = jsonc::remove_member(&t, &format!("parts.{name}.set.{k}")).map_err(at)?;
            said.push(format!("dropped: {k}={} (a {is} has no such value)", jsonc::compact(v)));
        }
    }
    if p["set"].as_object().is_some_and(|o| o.keys().all(|k| !params.contains_key(k)) && !o.is_empty()) {
        t = jsonc::remove_member(&t, &format!("parts.{name}.set")).map_err(at)?;
    }
    for (k, v) in pairs {
        let (path, value) = placed(defs, is, k, v)?;
        t = jsonc::set(&t, &format!("parts.{name}.{path}"), &value).map_err(at)?;
        said.push(format!("{k}={v}"));
    }
    let (_, issues) =
        super::read_text(&t, defs).map_err(|e| anyhow::anyhow!("NOT replaced - a {is} does not fit where {name} is: {e:#}"))?;
    let _ = issues;
    Ok((t, said))
}

/// `hw ID replace PART TYPE [key=value ...]`
pub fn replace(m: &Machine, name: &str, is: &str, pairs: &[(String, String)]) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let (t, said) = replaced(&old, &defs_of(&m.dir), name, is, pairs)?;
    write(m, &old, &t, said)
}

/// Another board in a board's place (`hw ID board ROLE TYPE`): the parts plugged into it stay plugged into the
/// connectors of the same names, its lines to other boards on its connectors of the same names; where the new
/// board has no such connector, or one of another type, nothing is changed and each is said with its line.
pub fn board_swapped(old: &str, defs: &Defs, role: &str, is: &str) -> anyhow::Result<(String, Vec<String>)> {
    let doc = parsed(old)?;
    let Some(b) = doc.value["boards"].get(role) else {
        let roles: Vec<String> = doc.value["boards"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
        anyhow::bail!("no board \"{role}\" in the hardware file{} (its boards: {})", super::meant(role, roles.iter()), roles.join(", "));
    };
    let was = b["is"].as_str().unwrap_or("?").to_string();
    let Some(new) = defs.get("boards", is) else {
        let all: Vec<String> = crate::hw::library::list("boards").into_iter().map(|(id, _)| id).collect();
        anyhow::bail!("no board \"{is}\" in the library{}", super::meant(is, all.iter()));
    };
    if was == is {
        anyhow::bail!("{role} is a {is} already");
    }
    let old_def = defs.get("boards", &was).cloned().unwrap_or(Value::Null);
    // what is plugged into it, by connector: parts ("on") and lines ("join")
    let prefix = format!("{role}.");
    let mut uses: Vec<(String, String)> = Vec::new();
    for (id, p) in doc.value["parts"].as_object().into_iter().flatten() {
        let ons: Vec<String> = match &p["on"] {
            Value::String(s) => vec![s.clone()],
            Value::Object(o) => o.values().filter_map(|v| v.as_str().map(str::to_string)).collect(),
            _ => vec![],
        };
        for on in ons.iter().filter(|o| o.starts_with(&prefix)) {
            uses.push((format!("parts.{id}"), on[prefix.len()..].split('.').next().unwrap_or("").to_string()));
        }
    }
    for (i, n) in doc.value["nets"].as_array().into_iter().flatten().enumerate() {
        for end in n["join"].as_array().into_iter().flatten().filter_map(Value::as_str).filter(|e| e.starts_with(&prefix)) {
            uses.push((format!("nets[{i}]"), end[prefix.len()..].split('.').next().unwrap_or("").to_string()));
        }
    }
    let mut wrong = Vec::new();
    let mut follows = Vec::new();
    for (at, conn) in &uses {
        let line = doc.line(at).map(|l| format!(" ({}:{l})", crate::hw::FILE)).unwrap_or_default();
        let (o, n) = (&old_def["connectors"][conn], &new["connectors"][conn]);
        if o.is_null() {
            // a chip's pin ("main.mcu.PA8"): the read below says whether the new board's chip has it
            follows.push(format!("{at}: {role}.{conn}{line}"));
        } else if n.is_null() {
            wrong.push(format!("{at}{line}: {is} has no connector {conn}"));
        } else if n["type"] != o["type"] {
            wrong.push(format!(
                "{at}{line}: {is}'s {conn} is a {} connector, not a {} one",
                n["type"].as_str().unwrap_or("?"),
                o["type"].as_str().unwrap_or("?")
            ));
        } else {
            follows.push(format!("{at}: {role}.{conn}{line}"));
        }
    }
    if !wrong.is_empty() {
        anyhow::bail!(
            "NOT swapped - what is plugged into {role} has no place on a {is}:\n  {}\nMove those parts first (`plug PART WHERE`) or remove them; then swap the board",
            wrong.join("\n  ")
        );
    }
    let t = jsonc::set(old, &format!("boards.{role}.is"), &json!(is)).map_err(at)?;
    super::read_text(&t, defs).map_err(|e| anyhow::anyhow!("NOT swapped - with a {is} as {role}, the file does not read: {e:#}"))?;
    let mut said = vec![format!("board {role}: {was} -> {is}; {} connection(s) follow by connector name", follows.len())];
    said.extend(follows.into_iter().map(|f| format!("  {f}")));
    Ok((t, said))
}

/// `hw ID board ROLE TYPE`
pub fn board(m: &Machine, role: &str, is: &str) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let (t, said) = board_swapped(&old, &defs_of(&m.dir), role, is)?;
    write(m, &old, &t, said)
}

/// `hw ID remove NAME`: the part out of the file, with its line. Refused while something still
/// refers to it (a thermistor that senses it, the kinematics): said with the line.
pub fn remove(m: &Machine, name: &str) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let doc = parsed(&old)?;
    let p = part(&doc, name)?;
    // a part with another plugged into it (a box on a cable, an AMS behind another): that one first
    if let Some((other, on)) = doc.value["parts"]
        .as_object()
        .into_iter()
        .flatten()
        .find_map(|(o, q)| q["on"].as_str().filter(|on| on.split('.').next() == Some(name)).map(|on| (o.clone(), on.to_string())))
        .filter(|_| doc.value["boards"].get(name).is_none())
    {
        anyhow::bail!("Nothing was changed: {other} is plugged into {on}. Re-plug or remove {other} first.");
    }
    let was = format!(
        "{name} = {} on {}",
        p["is"].as_str().unwrap_or("?"),
        match &p["on"] {
            Value::String(s) => s.clone(),
            other => jsonc::compact(other),
        }
    );
    let text = jsonc::remove_member(&old, &format!("parts.{name}")).map_err(at)?;
    write(
        m,
        &old,
        &text,
        vec![format!(
            "removed: {was}   (to keep it in the file and only take it out of the machine: `scribbler hw {} disable {name}`)",
            m.id
        )],
    )
}

/// `hw ID rename NAME NEW`: the part's name in the machine, and everywhere the file refers to
/// it. Klipper's section for it stays what it was ("cfg" is written where the old name was it).
pub fn rename(m: &Machine, name: &str, new: &str) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let doc = parsed(&old)?;
    let p = part(&doc, name)?;
    if !super::is_id(new) {
        anyhow::bail!("a part's name is lower-case letters, digits and _: not \"{new}\"");
    }
    let mut text = jsonc::rename_member(&old, &format!("parts.{name}"), new).map_err(at)?;
    let mut said = vec![format!("renamed: {name} -> {new}")];
    if p["cfg"].is_null() {
        text = jsonc::set(&text, &format!("parts.{new}.cfg"), &json!(name)).map_err(at)?;
        said.push(format!("  Klipper's section for it stays [{name}] (\"cfg\")"));
    }
    // what refers to it: thermistors that sense it, the kinematics' motors, the tools' heaters
    let mut refs: Vec<String> = doc.value["parts"]
        .as_object()
        .into_iter()
        .flatten()
        .filter(|(_, q)| q["senses"] == name)
        .map(|(id, _)| format!("parts.{id}.senses"))
        .collect();
    refs.extend(
        doc.value["mechanics"]["kinematics"]["motors"]
            .as_object()
            .into_iter()
            .flatten()
            .filter(|(_, v)| *v == name)
            .map(|(axis, _)| format!("mechanics.kinematics.motors.{axis}")),
    );
    refs.extend(
        doc.value["mechanics"]["tools"]
            .as_array()
            .into_iter()
            .flatten()
            .enumerate()
            .filter(|(_, t)| t["heater"] == name)
            .map(|(i, _)| format!("mechanics.tools[{i}].heater")),
    );
    for path in refs {
        text = jsonc::set(&text, &path, &json!(new)).map_err(at)?;
        said.push(format!("  {path} follows"));
    }
    write(m, &old, &text, said)
}

/// When a history file was saved, from its name (milliseconds since 1970): "2026-12-05 14:03:21 UTC".
pub(crate) fn when(stamp: &str) -> String {
    let Ok(ms) = stamp.parse::<u64>() else { return stamp.to_string() };
    let (days, secs) = (ms / 86_400_000, (ms / 1000) % 86_400);
    // (days since 1970 -> a date: the civil-from-days arithmetic)
    let z = days as i64 + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let (d, mo) = (doy - (153 * mp + 2) / 5 + 1, if mp < 10 { mp + 3 } else { mp - 9 });
    let y = yoe + era * 400 + i64::from(mo <= 2);
    format!("{y:04}-{mo:02}-{d:02} {:02}:{:02}:{:02} UTC", secs / 3600, (secs / 60) % 60, secs % 60)
}

/// What differs between two texts of the file, by name: "parts.bed_temp, ack".
fn changed(a: &str, b: &str) -> String {
    let (Ok(a), Ok(b)) = (jsonc::parse(a), jsonc::parse(b)) else { return "the text".to_string() };
    let mut out = Vec::new();
    for group in ["boards", "parts"] {
        let (x, y) = (a.value[group].as_object().cloned().unwrap_or_default(), b.value[group].as_object().cloned().unwrap_or_default());
        for k in x.keys().chain(y.keys().filter(|k| !x.contains_key(*k))) {
            if x.get(k) != y.get(k) {
                out.push(format!(
                    "{group}.{k}{}",
                    if !y.contains_key(k) {
                        " (removed)"
                    } else if !x.contains_key(k) {
                        " (added)"
                    } else {
                        ""
                    }
                ));
            }
        }
    }
    for (k, v) in a.value.as_object().into_iter().flatten().filter(|(k, _)| !["boards", "parts"].contains(&k.as_str())) {
        if b.value.get(k) != Some(v) {
            out.push(k.clone());
        }
    }
    out.extend(b.value.as_object().into_iter().flatten().filter(|(k, _)| a.value.get(k.as_str()).is_none()).map(|(k, _)| k.clone()));
    if out.is_empty() {
        "comments or layout only".to_string()
    } else {
        out.join(", ")
    }
}

/// The saves of the file, oldest first: (stamp, text).
fn saves(m: &Machine) -> Vec<(String, String)> {
    run::history_files(&m.dir)
        .into_iter()
        .filter_map(|f| Some((f.file_stem()?.to_string_lossy().to_string(), std::fs::read_to_string(&f).ok()?)))
        .collect()
}

/// `hw ID history`: the saves of the hardware file (the newest 20), each with what it changed.
pub fn history(m: &Machine) -> anyhow::Result<Vec<String>> {
    let now = file(m)?;
    run::notice_hand_edit(&m.dir);
    let saves = saves(m);
    let mut out = vec![format!(
        "{} save(s) of {} kept in {} (the newest 20), oldest first:",
        saves.len(),
        crate::hw::FILE,
        m.dir.join(HISTORY).display()
    )];
    for (i, (stamp, text)) in saves.iter().enumerate() {
        let what = match i {
            0 => "the first one kept".to_string(),
            _ => format!("changed: {}", changed(&saves[i - 1].1, text)),
        };
        out.push(format!("  {stamp}  {}  {what}{}", when(stamp), if *text == now { "   <- the file now" } else { "" }));
    }
    out.push(format!("`scribbler hw {0} undo`: back one save; `scribbler hw {0} revert STAMP`: the file as it was then; `revert template`: the model's template again", m.id));
    // (how the printer came to run from the file: by itself at a start, by hand, ...)
    out.extend(adopt::moves_said(m));
    // (and the corrections of its template and boards that starts took by themselves)
    out.extend(super::update::history_lines(&m.dir));
    Ok(out)
}

/// `hw ID undo`: the file as it was before its last change (by command or by hand). The text
/// undone is moved to hw-history/undone/, so that a second undo goes one further back.
pub fn undo(m: &Machine) -> anyhow::Result<Vec<String>> {
    // the last save was a hardware update's: undone whole, its lock too (`update --undo`)
    if let Some(done) = super::update::undo_if_last(m) {
        return done;
    }
    let now = file(m)?;
    run::notice_hand_edit(&m.dir);
    let files = run::history_files(&m.dir);
    let texts: Vec<String> = files.iter().map(|f| std::fs::read_to_string(f).unwrap_or_default()).collect();
    let Some(back) = texts.iter().rposition(|t| *t != now) else {
        anyhow::bail!("nothing to undo: the history has no earlier text of the file");
    };
    super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &texts[back])
        .map_err(|e| anyhow::anyhow!("NOT undone: the earlier text does not make a machine any more - {e:#}"))?;
    // the saves after the one gone back to: out of the history, kept beside it
    let undone = m.dir.join(HISTORY).join("undone");
    std::fs::create_dir_all(&undone)?;
    for f in &files[back + 1..] {
        if let Some(name) = f.file_name() {
            std::fs::rename(f, undone.join(name))?;
        }
    }
    let tmp = m.dir.join(format!("{}.new", crate::hw::FILE));
    std::fs::write(&tmp, &texts[back])?;
    std::fs::rename(&tmp, m.dir.join(crate::hw::FILE))?;
    let mut said = vec![
        format!("undone: {}", changed(&texts[back], &now)),
        format!(
            "the file is as it was at {} (what was undone is kept in {})",
            when(&files[back].file_stem().unwrap_or_default().to_string_lossy()),
            undone.display()
        ),
        if m.running() {
            format!("from the printer's next start: stop it and start it whole (scribbler stop {0}; scribbler start {0})", m.id)
        } else {
            "from the printer's next start".to_string()
        },
    ];
    if let Ok(report) = lint::of_printer(m, false) {
        said.push(report.line(&m.id));
    }
    Ok(said)
}

/// `hw ID revert STAMP|template`: the file as a save of the history has it, or made anew from
/// the model's template (its chips running as they do now). A new save: `undo` takes it back.
pub fn revert(m: &Machine, to: &str) -> anyhow::Result<Vec<String>> {
    let old = file(m)?;
    let (text, what) = if to == "template" {
        let doc = parsed(&old)?;
        let defs = defs_of(&m.dir);
        let Some(from) = doc.value["from"].as_str() else { anyhow::bail!("this printer's hardware file names no template (\"from\")") };
        let Some(t) = defs.get("printers", from) else {
            anyhow::bail!("the template {from} is neither in this printer's lock file nor in the library")
        };
        let mut text = adopt::text_of(
            &adopt::machine_from(from, t, doc.value["title"].as_str()),
            &[format!("{}'s hardware, from the template {from} again (scribbler hw {} revert template)", m.name(), m.id)],
        );
        // (how each chip runs is the printer's own, not the template's)
        for (path, v) in doc
            .spans
            .keys()
            .filter(|p| p.starts_with("boards.") && (p.ends_with(".run") || p.ends_with(".unproven")))
            .map(|p| (p.clone(), jsonc::at(&doc.value, p).clone()))
        {
            text = jsonc::set(&text, &path, &v).map_err(at)?;
        }
        (text, format!("the template {from} again; the chips run as before"))
    } else {
        let saves = saves(m);
        let Some((stamp, text)) = saves.iter().find(|(s, _)| s == to || s.trim_start_matches('0') == to.trim_start_matches('0')) else {
            anyhow::bail!("the history has no save \"{to}\" (`scribbler hw {} history` lists them; or: revert template)", m.id);
        };
        (text.clone(), format!("the file as it was at {}", when(stamp)))
    };
    let changes = changed(&old, &text);
    write(m, &old, &text, vec![format!("reverted: {what}"), format!("  changed: {changes}")])
}

#[cfg(test)]
mod tests;
