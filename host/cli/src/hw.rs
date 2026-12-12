//! `scribbler hw ID ...`: a printer's hardware file (hardware.json, format 3) - shown, checked, and
//! changed; and the lines its printer.cfg would need, exported to this computer for the user to
//! apply (nothing here writes the printer's configuration).

use anyhow::{bail, Result};
use scribbler_core::hw;
use scribbler_core::machine::Machine;
use serde_json::{json, Value};

const NO_WRITE: &str = "scribbler does not write the printer's configuration (printer.cfg stays the printer's own): \
                        `scribbler hw ID export-config [--out FILE] [--diff]` gives the lines to apply yourself";

fn show(v: &Value) {
    println!("{}", serde_json::to_string_pretty(v).unwrap_or_default());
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
            bail!("{}", hw::no_file(&m.id));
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
        // gives a printer that has no hardware file of its own yet one, now (a start does the same): its model's
        // template where that is the same machine, else a file drafted from its printer.cfg - what differs is listed
        if let Some(other) = args[1..].iter().find(|a| *a != "--dry-run" && *a != "--anyway") {
            bail!("hw ID adopt [--dry-run]: not \"{other}\"  (--dry-run: say what would be done and what differs, change nothing)");
        }
        let dry = args.iter().any(|a| a == "--dry-run");
        let done = hw::netlist::adopt::adopt(m, dry)?;
        for l in &done.lines {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("unadopt") {
        bail!("`hw ID unadopt` has been removed: every printer now runs from its hardware file. To take back a change to the file, use `scribbler hw {} undo` (`scribbler hw {} history` lists the changes)", m.id, m.id);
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
    if args.len() == 1 && args[0] == "moves" {
        // how the printer came to its hardware file (and went back, if it ever did)
        let said = hw::netlist::adopt::moves_said(m);
        if said.is_empty() && hw::netlist::adopted(&m.dir) {
            println!("this printer was made on its hardware file: it never moved to it from a printer.cfg");
        } else if said.is_empty() {
            println!("{}", hw::no_file(&m.id));
        }
        for l in said {
            println!("{l}");
        }
        return Ok(());
    }
    if args.first().map(String::as_str) == Some("history") && args.len() == 1 && !hw::netlist::adopted(&m.dir) {
        // a printer with no hardware file: how it came to one and went back, if it ever did
        let said = hw::netlist::adopt::moves_said(m);
        if said.is_empty() {
            println!("{}", hw::no_file(&m.id));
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
            // the hardware update (`hw::netlist::update`): what the library has improved since the printer took it, offered
            // and taken only when asked; --dry-run shows it, --check says whether there is one (exit 100: there is, as
            // dnf check-update), --undo puts the file and lock back as the last update found them; PATH, boards.NAME or
            // all: the new value where the user's own was left
            Some("update") => {
                let rest: Vec<&str> = args[1..].iter().map(String::as_str).collect();
                let json_out = rest.contains(&"--json");
                let words: Vec<&str> = rest.iter().copied().filter(|a| *a != "--json").collect();
                match words.as_slice() {
                    [] => {
                        for l in hw::netlist::update::apply(m)? {
                            println!("{l}");
                        }
                    }
                    ["--dry-run"] => {
                        if json_out {
                            show(&hw::netlist::update::plan(&m.dir).json());
                        } else {
                            for l in hw::netlist::update::dry_run(m) {
                                println!("{l}");
                            }
                        }
                    }
                    ["--check"] => {
                        let (v, line) = hw::netlist::update::check(m);
                        if json_out {
                            show(&v);
                        } else {
                            println!("{line}");
                        }
                        if v["available"] == true {
                            std::process::exit(100);
                        }
                    }
                    ["--undo"] => {
                        for l in hw::netlist::update::undo(m)? {
                            println!("{l}");
                        }
                    }
                    [word] if !word.starts_with('-') => {
                        for l in hw::netlist::update::update(m, word)? {
                            println!("{l}");
                        }
                    }
                    _ => bail!(
                        "usage: hw ID update [--dry-run | --check | --undo] [--json]   or   hw ID update PATH|boards.NAME|all\n  \
                         (no option: applies the update; --dry-run: shows it; --check: exit 100 when one is available, 0 when up to date;\n  \
                         --undo: puts back the file as the last update found it; PATH: takes the new value where yours was kept)"
                    ),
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
            Some(op @ ("set" | "plug" | "ams-order" | "add" | "remove" | "rename" | "replace" | "board" | "history" | "undo" | "revert")) => {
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
                    ("ams-order", 1) => edit::ams_order(m, &rest[0].split(',').map(str::to_string).collect::<Vec<_>>())?,
                    ("ams-order", _) => bail!("hw ID ams-order ams2,ams1   (the Cortex Bridge's AMS units, cabled again in this order from the buffer)"),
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
            Some("backups") => {
                backups(m);
                Ok(())
            }
            Some(op @ ("topology" | "pins" | "templates" | "config")) => bail!("{}", retired(op)),
            Some(other) => bail!("there is no `hw ID {other}`. There are: hw ID (the machine), check, json, --json, \
                                  lint, ack, unack, fix, set, plug, add, remove, rename, replace, board, export-config, kits, add-kit, remove-kit, holder, disable, enable, run, history, undo, revert, update, moves, backups; or edit the file by hand (checked at each start)"),
        };
    }
    // a printer with no hardware file (made by an earlier version and not started since): nothing describes its
    // hardware until it has one
    match args.first().map(String::as_str) {
        Some("backups") => backups(m),
        Some(op @ ("topology" | "pins" | "templates" | "config")) => bail!("{}", retired(op)),
        Some("restore-config") => bail!("restore-config is gone: {NO_WRITE}. The original files, from before earlier versions wrote to them, are on this computer (`scribbler hw ID backups` names the folders): put them back yourself"),
        _ => bail!("{}", hw::no_file(&m.id)),
    }
    Ok(())
}

/// What a command of the retired format 1 machine file is answered with.
fn retired(op: &str) -> String {
    let now = match op {
        "topology" => "`scribbler hw ID` shows the boards and chips, `scribbler chips ID` each chip's line",
        "pins" => "`scribbler hw ID` shows each part with its pins, `scribbler hw ID --json` everything the file says",
        "templates" => "`scribbler parts devices` lists the part types, and `scribbler hw ID add NAME = TYPE on WHERE` adds one",
        _ => "`scribbler hw ID export-config [PART ...|--all]` gives a part's printer.cfg lines, `scribbler hw ID lint` compares the file with printer.cfg",
    };
    format!("`hw ID {op}` belonged to the format 1 machine file, which is retired: {now}")
}

/// `hw ID backups`: the files as they were before each write of an earlier version, kept on this computer.
fn backups(m: &Machine) {
    let all = hw::config_now::backups(m);
    if all.is_empty() {
        println!("no backups: no earlier version of scribbler wrote to this printer's configuration");
    }
    for b in all {
        println!(
            "{}  {}  ({})  {}",
            b["backup"].as_str().unwrap_or(""),
            b["files"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join(", "),
            b["changes"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join("; "),
            b["folder"].as_str().unwrap_or("")
        );
    }
}
