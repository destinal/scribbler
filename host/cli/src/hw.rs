//! `scribbler hw ID ...`: a printer's machine file (printers from parts) - shown, checked, and
//! changed; and the lines its printer.cfg would need, exported to this computer for the user to
//! apply (nothing here writes the printer's configuration).

use anyhow::{bail, Result};
use scribbler_core::hw;
use scribbler_core::machine::Machine;
use serde_json::{json, Value};

pub const USAGE: &str = "hw ID [check|json|--json|set PART key=value...|plug PART WHERE|add NAME = TYPE on WHERE [key=value...]|remove PART|rename PART NEW|replace PART TYPE [key=value...]|board ROLE TYPE|disable PART|enable PART|run CHIP|all emulated|simulated [dict=FILE] [--unproven] [--now [--restart-klipper] [--during-print]]|kits|add-kit KIT [key=value...] [--dry-run]|remove-kit KIT|lint [--strict] [--all] [--json]|ack KEY|N|all|unack KEY|all|fix KEY|N|--all-from-config|export-config [PART...|--all] [--out FILE]|update PATH|all|history|undo|revert STAMP|template|review|confirm N|PATH|--all [MARK]|accept|adopt [--dry-run] [--anyway]|unadopt]; format 1 (being retired): hw ID [topology|pins|templates|add TEMPLATE key=value...|remove PART|set PART key=value...|export-config [--out FILE] [--diff]|backups]";

const NO_WRITE: &str = "scribbler does not write the printer's configuration (printer.cfg stays the printer's own): \
                        `scribbler hw ID export-config [--out FILE] [--diff]` gives the lines to apply yourself";

fn show(v: &Value) {
    println!("{}", serde_json::to_string_pretty(v).unwrap_or_default());
}

/// key=value words as text (pins and thermistor types are text, whatever they look like).
fn words(args: &[String]) -> serde_json::Map<String, Value> {
    args.iter().filter_map(|a| a.split_once('=')).map(|(k, v)| (k.to_string(), json!(v))).collect()
}

/// What printer.cfg would need, in words (the export's summary).
fn say_export(m: &Machine, p: &Value) {
    if let Some(w) = p["why_not"].as_str() {
        println!("could not read printer.cfg to work out what it needs: {w}");
        return;
    }
    let changes: Vec<&str> = p["changes"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    if changes.is_empty() {
        println!("printer.cfg: already matches the hardware");
    } else {
        println!("printer.cfg does not have this yet (scribbler does not write it):");
        for c in &changes {
            println!("  {c}");
        }
        println!("the lines to apply yourself: scribbler hw {} export-config [--out FILE] [--diff]", m.id);
    }
    let left: Vec<&str> = p["left"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    if !left.is_empty() {
        println!("nothing exported for ({}): {}", left.len(), left.join("; "));
    }
}

/// `hw ID export-config [--out FILE] [--diff]`: the lines (or a unified diff against the
/// configuration as it is) to a file on this computer, or to the screen.
fn export_config(m: &Machine, args: &[String]) -> Result<()> {
    let mut out = None;
    let mut diff = false;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--diff" => diff = true,
            "--out" => {
                i += 1;
                out = Some(args.get(i).cloned().ok_or_else(|| anyhow::anyhow!("--out FILE"))?);
            }
            other => bail!("hw ID export-config [--out FILE] [--diff]: not \"{other}\""),
        }
        i += 1;
    }
    let e = hw::config::export(m)?;
    let title = hw::config::printer_title(m);
    let text = if diff { e.diff(&title) } else { e.lines(&title) };
    match out {
        Some(file) => {
            std::fs::write(&file, &text).map_err(|err| anyhow::anyhow!("{file}: {err}"))?;
            eprintln!(
                "{}: {} ({} change(s) in {}; configuration {})",
                file,
                if diff { "a unified diff" } else { "the lines" },
                e.changes.len(),
                if e.is_empty() { "no file".to_string() } else { e.after.keys().cloned().collect::<Vec<_>>().join(", ") },
                e.source
            );
            eprintln!("written on this computer only: nothing was changed on the printer");
        }
        None => print!("{text}"),
    }
    Ok(())
}

pub fn run(m: &mut Machine, args: &[String]) -> Result<()> {
    // (--config yes|no was the answer to "update printer.cfg?" until 2026-12-04)
    let mut args: Vec<String> = args.to_vec();
    if let Some(i) = args.iter().position(|a| a == "--config") {
        if args.get(i + 1).map(String::as_str) != Some("no") {
            bail!("--config: {NO_WRITE}");
        }
        args.drain(i..(i + 2).min(args.len()));
    }
    // a draft's review (a hardware file made by `hw import`): what the import was unsure of, settled item by item
    if let Some(word @ ("review" | "confirm" | "accept")) = args.first().map(String::as_str) {
        if !hw::netlist::adopted(&m.dir) {
            bail!("{} follows its printer.cfg: there is no draft hardware file to {word} (`scribbler hw import` makes one)", m.id);
        }
        let said = match word {
            "review" => hw::netlist::review::review(&m.dir)?,
            "confirm" => hw::netlist::review::confirm(&m.dir, &args[1..])?,
            _ => hw::netlist::review::accept(&m.dir)?,
        };
        for l in said {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("adopt") {
        // to its model's template (a format 3 hardware.json), only if printer.json then stays byte for byte what it is;
        // --anyway: all the same, the template's machine with the differences listed (undone by `unadopt`)
        if let Some(other) = args[1..].iter().find(|a| *a != "--dry-run" && *a != "--anyway") {
            bail!("hw ID adopt [--dry-run] [--anyway]: not \"{other}\"  (--dry-run: say what would be done and what differs, change nothing; \
                   --anyway: move to the template even where it differs from what printer.cfg gives - the differences are listed and kept in the printer's history)");
        }
        let (dry, anyway) = (args.iter().any(|a| a == "--dry-run"), args.iter().any(|a| a == "--anyway"));
        let done = hw::netlist::adopt::adopt_with(m, dry, anyway)?;
        for l in &done.lines {
            println!("{l}");
        }
        if !done.identical && !anyway {
            std::process::exit(1);
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("unadopt") {
        // back to following its printer.cfg, as before `adopt`; its hardware file is kept beside
        if let Some(other) = args.get(1) {
            bail!("hw ID unadopt: not \"{other}\"");
        }
        for l in hw::netlist::adopt::unadopt(m)? {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("run") {
        // how a controller chip runs, written into the printer's hardware file in place; with --now also switched while it runs
        let flag = |f: &str| args[1..].iter().any(|a| a == f);
        let (unproven, now, restart, during_print) = (flag("--unproven"), flag("--now"), flag("--restart-klipper"), flag("--during-print"));
        let rest: Vec<&str> = args[1..].iter().map(String::as_str).filter(|a| !a.starts_with("--") && !a.starts_with("dict=")).collect();
        let unknown: Vec<&str> = args[1..]
            .iter()
            .map(String::as_str)
            .filter(|a| a.starts_with("--") && !["--unproven", "--now", "--restart-klipper", "--during-print"].contains(a))
            .collect();
        // simulated with the dictionary of a firmware file of the user's choice (as this shell names it: made whole here)
        let dict = args[1..].iter().find_map(|a| a.strip_prefix("dict=")).map(crate::whole_path);
        let kind = rest.get(1).and_then(|k| hw::netlist::run::kind_of(&json!(k)));
        let (Some(which), Some(kind), 2, true) = (rest.first(), kind, rest.len(), unknown.is_empty()) else {
            bail!("hw ID run CHIP|all emulated|simulated [dict=FILE] [--unproven] [--now [--restart-klipper] [--during-print]]  (emulated: the device's actual firmware in an emulated processor - most accurate, about a core per chip; simulated: our own translation of the firmware into scribbler's engine - fast, only as accurate as our translation; dict=FILE: one chip simulated, speaking by the dictionary of that firmware file - .bin, .hex or .uf2 - in place of its own program's; --now: switch it while the printer runs - Klipper loses the chip, as when a real one is reset, until FIRMWARE_RESTART; --restart-klipper: do that FIRMWARE_RESTART afterwards; --during-print: switch even though a print is running, which stops the print)");
        };
        if (restart || during_print) && !now {
            bail!("--restart-klipper and --during-print go with --now");
        }
        let which = (*which != "all").then_some(*which);
        if now && m.running() && !during_print && scribbler_core::liveswap::printing(m) {
            bail!("A print is running: switching a chip now stops it, as Klipper loses the chip. Nothing was changed. Add --during-print to switch anyway, or leave out --now to make the change from the printer's next start.");
        }
        for l in hw::netlist::run::set(m, which, kind, unproven, dict.as_deref())? {
            // (the switch says when it takes effect)
            if !(now && m.running() && l.starts_with("from the printer's next start")) {
                println!("{l}");
            }
        }
        if now && m.running() {
            let (lines, switched) = scribbler_core::liveswap::now(m, which, true)?;
            for l in lines {
                println!("{l}");
            }
            if switched && restart {
                println!("{}", scribbler_core::liveswap::restart_klipper(m)?);
            } else if switched {
                println!("{}", scribbler_core::liveswap::klipper_lost(which.is_none()));
            }
        }
        return Ok(());
    }
    if let Some(op @ ("enable" | "disable")) = args.first().map(String::as_str) {
        // a part - or a board, or one chip of a board, with everything on it - kept in the hardware file but not
        // built into the machine ("enabled": false), and back
        let (Some(part), 2) = (args.get(1), args.len()) else {
            bail!("hw ID {op} PART|BOARD|BOARD.CHIP   (a board or a chip takes everything on it with it; the printer's own computer cannot be disabled)")
        };
        for l in hw::netlist::run::enable(m, part, op == "enable")? {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("lint") {
        // the config check: what printer.cfg (read, never written) expects on each pin against what the hardware file has there
        let mut flags = (false, false, false);
        for a in &args[1..] {
            match a.as_str() {
                "--strict" => flags.0 = true,
                "--all" => flags.1 = true,
                "--json" => flags.2 = true,
                other => bail!("hw ID lint [--strict] [--all] [--json]: not \"{other}\"  (--strict: exit 1 on a finding that would keep Klipper from starting or make the printer misbehave; --all: the acknowledged ones too)"),
            }
        }
        let report = hw::netlist::lint::of_printer(m, true)?;
        if flags.2 {
            show(&report.json(&m.id));
        } else {
            for l in report.lines(&m.name(), &m.id, flags.1) {
                println!("{l}");
            }
        }
        if flags.0 && !report.blocking().is_empty() {
            std::process::exit(1);
        }
        return Ok(());
    }
    if let Some(op @ ("ack" | "unack")) = args.first().map(String::as_str) {
        // a finding of the config check that is known and meant: kept in the hardware file's "ack" list, in place
        let (Some(key), 2) = (args.get(1), args.len()) else {
            bail!("hw ID {op} KEY{}|all   (the keys: `scribbler hw ID lint`)", if op == "ack" { "|NUMBER" } else { "" })
        };
        let lines = if op == "ack" { hw::netlist::lint::ack(m, key)? } else { hw::netlist::lint::unack(m, key)? };
        for l in lines {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("fix") {
        // the hardware file takes what printer.cfg expects, for one finding or for all that have a one-step cure
        let (Some(key), 2) = (args.get(1), args.len()) else {
            bail!(
                "hw ID fix KEY|NUMBER|--all-from-config   (changes the hardware file, never printer.cfg; the keys: `scribbler hw ID lint`)"
            )
        };
        for l in hw::netlist::lint::fix(m, (key != "--all-from-config").then_some(key.as_str()))? {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("history") && args.len() == 1 && !hw::netlist::adopted(&m.dir) {
        // a printer that follows its printer.cfg: its moves to a hardware file of its own and back, if any
        let said = hw::netlist::adopt::moves_said(m);
        if said.is_empty() {
            println!("this printer follows its printer.cfg (Legacy) and has never run from a hardware file of its own");
        }
        for l in said {
            println!("{l}");
        }
        return Ok(());
    }
    if hw::netlist::adopted(&m.dir) {
        // a printer that runs from its hardware file (hw-netlist-design.md, format 3)
        return match args.first().map(String::as_str) {
            None | Some("check") => {
                for l in hw::netlist::show(m)? {
                    println!("{l}");
                }
                // (`check` fails on what a start still accepts in a file from before the strict check)
                let found = hw::netlist::strict_findings(&m.dir).len();
                if found > 0 && !args.is_empty() {
                    bail!("{found} error(s) in {}", hw::FILE);
                }
                Ok(())
            }
            Some("json") => {
                // the description its file gives (printer.json before what a start adds from the settings)
                show(&hw::netlist::checked(m, &m.dir.join("cfg-now"))?.out.description);
                Ok(())
            }
            // the machine as the window's Hardware page reads it: boards, chips, parts with their values, the config check
            Some("--json") => {
                show(&hw::netlist::status(m).unwrap_or(Value::Null));
                Ok(())
            }
            // editing the file by command, in place (comments and layout stay); each change is kept in the history
            // the template's corrected value, where the printer's own was left at a start (`hw::netlist::update`)
            Some("update") => {
                let Some(word) = args.get(1).filter(|_| args.len() == 2) else { bail!("hw ID update PATH|boards.NAME|all   (`scribbler hw ID` lists the template's and the boards' corrections that were left)") };
                for l in hw::netlist::update::update(m, word)? {
                    println!("{l}");
                }
                Ok(())
            }
            // a Creator 5's tool holder somewhere else now (a bracket replaced or bumped): its firmware is not told
            Some("holder") => {
                let n = args.get(1).and_then(|a| a.trim_start_matches(['T', 't']).parse::<usize>().ok());
                let (x, y) = (args.get(2).and_then(|a| a.parse::<f64>().ok()), args.get(3).and_then(|a| a.parse::<f64>().ok()));
                let (Some(n), Some(x), Some(y), 4) = (n, x, y, args.len()) else {
                    bail!("usage: hw ID holder N X Y   (tool holder N's new position in mm; the firmware keeps its own until its holder calibration runs)")
                };
                for l in hw::netlist::holders::set(m, n, x, y)? {
                    println!("{l}");
                }
                Ok(())
            }
            // the printer.cfg lines of its parts (all of them, or those named), made from the config check's table:
            // printed, or written to a file of the user's - never into the printer's configuration
            Some("export-config") => {
                let mut out = None;
                let mut only = Vec::new();
                let mut i = 1;
                while i < args.len() {
                    match args[i].as_str() {
                        "--out" => {
                            i += 1;
                            out = Some(args.get(i).cloned().ok_or_else(|| anyhow::anyhow!("--out FILE"))?);
                        }
                        "--whole" | "--all" => {}
                        w if w.starts_with('-') => bail!("hw ID export-config [PART ...|--all] [--out FILE]: not \"{w}\""),
                        w => only.push(w.to_string()),
                    }
                    i += 1;
                }
                let text = hw::netlist::export::text(m, (!only.is_empty()).then_some(&only[..]))?;
                match out {
                    Some(file) => {
                        std::fs::write(&file, &text).map_err(|err| anyhow::anyhow!("{file}: {err}"))?;
                        eprintln!("{file}: the lines (put them into printer.cfg yourself; nothing of the printer was written)");
                    }
                    None => print!("{text}"),
                }
                Ok(())
            }
            // kits: parts added together (the K1 Series CFS Upgrade Kit), each an ordinary part afterwards
            Some("kits") => {
                for l in hw::netlist::kit::list(m) {
                    println!("{l}");
                }
                Ok(())
            }
            Some(op @ ("add-kit" | "remove-kit")) => {
                let dry = args.iter().any(|a| a == "--dry-run");
                let rest: Vec<&String> = args[1..].iter().filter(|a| *a != "--dry-run").collect();
                let Some(kit) = rest.first() else {
                    bail!("hw ID {op} KIT{}   (`scribbler hw ID kits` lists them)", if op == "add-kit" { " [ROLE=BOARD] [as=PREFIX] [boxes=N] [PART.KEY=VALUE ...] [--dry-run]" } else { "" })
                };
                let lines = if op == "add-kit" {
                    let words: Vec<(String, String)> = rest[1..]
                        .iter()
                        .map(|w| w.split_once('=').map(|(k, v)| (k.to_string(), v.to_string())).ok_or_else(|| anyhow::anyhow!("\"{w}\": KEY=VALUE")))
                        .collect::<Result<_>>()?;
                    hw::netlist::kit::add_kit(m, kit, &words, dry)?
                } else {
                    hw::netlist::kit::remove_kit(m, kit)?
                };
                for l in lines {
                    println!("{l}");
                }
                Ok(())
            }
            Some(op @ ("set" | "plug" | "add" | "remove" | "rename" | "replace" | "board" | "history" | "undo" | "revert")) => {
                use hw::netlist::edit;
                let rest = &args[1..];
                let lines = match (op, rest.len()) {
                    ("set", n) if n >= 2 && rest[1..].iter().all(|a| a.contains('=')) => {
                        let pairs: Vec<(String, String)> = rest[1..].iter().filter_map(|a| a.split_once('=')).map(|(k, v)| (k.to_string(), v.to_string())).collect();
                        edit::set(m, &rest[0], &pairs)?
                    }
                    ("set", _) => bail!("hw ID set PART key=value ...   (a parameter of the part's type, on=WHERE, drives=, senses=, cfg=\"KLIPPER SECTION\", note=, at=JOINT:POS; key= with nothing after it takes the key out)"),
                    ("plug", 2) => edit::plug(m, &rest[0], &rest[1])?,
                    ("plug", _) => bail!("hw ID plug PART WHERE   (WHERE: board.CONNECTOR, board.chip.PIN, or signal=pin,signal=pin)"),
                    ("replace", n) if n >= 2 && rest[2..].iter().all(|a| a.contains('=')) => {
                        let pairs: Vec<(String, String)> = rest[2..].iter().filter_map(|a| a.split_once('=')).map(|(k, v)| (k.to_string(), v.to_string())).collect();
                        edit::replace(m, &rest[0], &rest[1], &pairs)?
                    }
                    ("replace", _) => bail!("hw ID replace PART TYPE [key=value ...]   (another type in the same place: `scribbler parts devices` lists the types)"),
                    ("board", 2) => edit::board(m, &rest[0], &rest[1])?,
                    ("board", _) => bail!("hw ID board ROLE TYPE   (another board in its place, the parts on its connectors of the same names: `scribbler parts boards` lists them)"),
                    ("add", _) => edit::add(m, rest)?,
                    ("remove", 1) => edit::remove(m, &rest[0])?,
                    ("remove", _) => bail!("hw ID remove PART"),
                    ("rename", 2) => edit::rename(m, &rest[0], &rest[1])?,
                    ("rename", _) => bail!("hw ID rename PART NEWNAME"),
                    ("history", 0) => edit::history(m)?,
                    ("undo", 0) => edit::undo(m)?,
                    ("revert", 1) => edit::revert(m, &rest[0])?,
                    ("revert", _) => bail!("hw ID revert STAMP|template   (`scribbler hw ID history` lists the saves)"),
                    _ => bail!("hw ID {op} takes no further arguments"),
                };
                for l in lines {
                    println!("{l}");
                }
                Ok(())
            }
            Some(other) => bail!("`hw ID {other}` is not available for a printer that runs from its hardware.json (format 3). There are: hw ID (the machine), check, json, --json, \
                                  lint, ack, unack, fix, set, plug, add, remove, rename, replace, board, export-config, kits, add-kit, remove-kit, holder, disable, enable, run, history, undo, revert, update, unadopt; or edit the file by hand (checked at each start)"),
        };
    }
    if args.first().map(String::as_str) == Some("export-config") {
        return export_config(m, &args[1..]);
    }
    let (file, own) = hw::of_printer(m)?;
    match args.first().map(String::as_str) {
        None => {
            if !own {
                println!("(no machine file yet: this one is made from the printer's printer.json, not saved)");
            }
            for l in hw::show::tree(&file) {
                println!("{l}");
            }
            for n in hw::config::notices(m) {
                println!("note: {n}");
            }
        }
        Some("check") => {
            let issues = hw::check::check(&file);
            for i in &issues {
                println!("{:7} {}: {}", i.level, i.at, i.what);
            }
            let errors = issues.iter().filter(|i| i.level == "error").count();
            println!("{} error(s), {} warning(s){}", errors, issues.iter().filter(|i| i.level == "warning").count(),
                     if own { "" } else { " (a machine file made from printer.json, not the printer's own)" });
            if errors > 0 {
                std::process::exit(1);
            }
        }
        Some("json") => show(&file),
        Some("topology") => show(&hw::compile::topology(&file)?),
        Some("pins") => {
            for c in hw::show::pin_table(&file) {
                println!("{} ({}, on {})", c["chip"].as_str().unwrap_or(""), c["family"].as_str().unwrap_or(""), c["board"].as_str().unwrap_or(""));
                for p in c["pins"].as_array().into_iter().flatten() {
                    let on: Vec<&str> = p["parts"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
                    println!("  {:5} {:28} {}", p["pin"].as_str().unwrap_or(""), p["function"].as_str().unwrap_or(""), on.join(", "));
                }
            }
        }
        Some("templates") => {
            for t in hw::edit::TEMPLATES {
                println!("{:20} {} - {}", t.id, t.name, t.about);
                for p in t.params {
                    println!("    {}={}  {}{}", p.key, if p.default.is_empty() { "?" } else { p.default }, p.label,
                             if p.what.contains('|') { format!(" ({})", p.what.replace('|', ", ")) } else { String::new() });
                }
            }
            println!("thermistor types: {}", hw::edit::thermistor_types().join(", "));
        }
        Some(op @ ("add" | "remove" | "set")) => {
            let what = match op {
                "add" => {
                    let Some(t) = args.get(1) else { bail!("hw ID add TEMPLATE key=value ... (hw ID templates lists them)") };
                    json!({"op": "add", "template": t, "values": words(&args[2..])})
                }
                "remove" => {
                    let Some(p) = args.get(1) else { bail!("hw ID remove PART") };
                    json!({"op": "remove", "part": p})
                }
                _ => {
                    let Some(p) = args.get(1) else { bail!("hw ID set PART key=value ...") };
                    let kv = words(&args[2..]);
                    if kv.is_empty() {
                        bail!("hw ID set PART key=value ...");
                    }
                    let mut last = Value::Null;
                    for (k, v) in kv {
                        last = hw::config::change(m, &json!({"op": "set", "part": p, "key": k, "value": v}))?;
                    }
                    last
                }
            };
            let r = if what["op"].is_null() { what } else { hw::config::change(m, &what)? };
            println!("{}", r["did"].as_str().unwrap_or(""));
            for n in r["notes"].as_array().into_iter().flatten().filter_map(Value::as_str) {
                println!("note: {n}");
            }
            for i in r["issues"].as_array().into_iter().flatten() {
                println!("{}: {}: {}", i["level"].as_str().unwrap_or(""), i["at"].as_str().unwrap_or(""), i["what"].as_str().unwrap_or(""));
            }
            say_export(m, &r["printer_cfg"]);
        }
        Some("config") => {
            if args.get(1).is_some() {
                bail!("{NO_WRITE}");
            }
            let e = hw::config::export(m)?;
            say_export(m, &e.json(&hw::config::printer_title(m)));
        }
        Some("backups") => {
            // the files as they were before each write of an earlier version, kept on this computer
            for b in hw::config::backups(m) {
                println!("{}  {}  ({})  {}", b["backup"].as_str().unwrap_or(""),
                         b["files"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join(", "),
                         b["changes"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join("; "),
                         b["folder"].as_str().unwrap_or(""));
            }
        }
        Some("restore-config") => bail!("restore-config is gone: {NO_WRITE}. The original files, from before earlier versions wrote to them, are on this computer (`scribbler hw ID backups` names the folders): put them back yourself"),
        Some(other) => bail!("{USAGE}: not \"{other}\""),
    }
    Ok(())
}
