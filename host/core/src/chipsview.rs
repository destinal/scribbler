//! A printer's controller chips, one by one, for the window's Chips view and `scribbler chips ID`:
//! what each is, how it runs (emulated or simulated), the program it runs - its file, where
//! that came from, the version in it - and, while the printer runs, what the chip is doing.
//! And what a hand at the board could do to one: press its reset button, take its power away
//! and give it back, start it into its boot loader.
//!
//! Nothing here is guessed: a field that cannot be known is `{"unknown": "why"}`.
//!
//! Where the facts come from: the printer's description (`mcus`), `simchips` (the run kind, a
//! simulated chip's own word), `flashhist` (the programs flashed into the chip; its store is
//! read, not copied), the chip's emulator (QMP: `sim-state`, `status`, and `chip-ctl` -
//! qemu/hw/arm/gd32f303.c `gd32_ctl`, which emulators built before it do not have), and
//! Klipper through Moonraker where the printer has it (`mcu` objects, `webhooks`).
//!
//! The actions are a user's own, faithful to the board: Klipper loses the chip and says so.
//! Each is written to the printer's `chip-actions.log` and kept for the run in
//! `<run>/chip-actions.json` (the last reset and its cause).
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::Duration;

use crate::machine::Machine;
use crate::qmp::{Endpoint, Endpoints};
use crate::simchips::{self, SIMULATED};

/// The log of what was done to the printer's chips from here, in the printer's folder.
pub const LOG: &str = "chip-actions.log";
/// The same for the run, in its folder: {"CHIP": {"time", "action", "resets"}}.
pub const ACTIONS: &str = "chip-actions.json";
/// What a simulated chip is, in a line.
pub const SIMULATED_NOTE: &str =
    "Simulated: scribbler's own model speaks Klipper's protocol by this program's dictionary; the program's code is not run.";
pub const EMULATED_NOTE: &str = "Emulated: the program itself runs in an emulated processor.";
const OLD_EMULATOR: &str = "not reported by this emulator build (it is older than the Chips view)";

fn unknown(why: impl Into<String>) -> Value {
    json!({"unknown": why.into()})
}

fn word(said: &str, key: &str) -> Option<String> {
    said.split_whitespace().find_map(|w| w.strip_prefix(&format!("{key}=")).map(str::to_string))
}

fn number(said: &str, key: &str) -> Option<u64> {
    word(said, key).and_then(|v| v.parse().ok())
}

/// Klipper's name for the chip ("mcu", "nozzle_mcu") and its section ("mcu", "mcu nozzle_mcu").
fn klipper_name(chip: &Value) -> (String, String) {
    let name = chip["name"].as_str().unwrap_or("mcu");
    let cfg = chip["cfg_name"]
        .as_str()
        .unwrap_or(match name {
            "nozzle" => "nozzle_mcu",
            "bed" => "leveling_mcu",
            n => n,
        })
        .to_string();
    let section = if cfg == "mcu" { "mcu".to_string() } else { format!("mcu {cfg}") };
    (cfg, section)
}

/// How the chip is connected to the printer's computer, from the description's "serial".
fn link(chip: &Value) -> Value {
    let serial = chip["serial"].as_str().unwrap_or("");
    let (kind, to) = if let Some(n) = serial.strip_prefix("/dev/ttyS") {
        ("serial", format!("the printer computer's serial port {n}"))
    } else if serial.starts_with("/dev/ttyACM") || serial.contains("usb") {
        ("usb", "a USB port of the printer's computer".to_string())
    } else if serial.starts_with("can") || !chip["can"].is_null() || !chip["canbus_uuid"].is_null() {
        ("can", "the printer's CAN bus".to_string())
    } else if serial.is_empty() {
        return unknown("the printer's description names no line for this chip");
    } else {
        ("serial", "the printer's computer".to_string())
    };
    let mut l = json!({"kind": kind, "device": serial, "to": to});
    if !chip["behind"].is_null() {
        l["behind"] = chip["behind"].clone();
    }
    l
}

/// What shares the chip's supply on the real board: the switch of the board's computer where
/// there is one (boards.json "chips": "supply", "reset" - the K1 family's PB28 and PA07), modelled.
fn shares_power(m: &Machine, chip: &str) -> Value {
    let Ok(board) = m.board() else {
        return unknown("the printer's board is unknown");
    };
    let reset = board
        .chip_reset_pin(chip)
        .map(|p| format!(" Its reset line is the computer's pin {p}: held low, the chip waits."))
        .unwrap_or_default();
    match board.chip_supply_pin(chip) {
        Some(pin) => {
            let (all, by) = board.supply_chips();
            let others: Vec<&str> = all.into_iter().filter(|c| *c != chip).collect();
            json!(format!("The printer's computer switches this chip's supply with its pin {pin}{}{}: modelled - switched off, they lose power together; \
                           on again, they start from nothing in their boot loaders.{reset} Power cycle here is a hand at this chip's supply alone.",
                          if others.is_empty() { String::new() } else { format!(", the same supply as {}'s", others.join(" and ")) },
                          by.map(|b| format!(" ({b})")).unwrap_or_default()))
        }
        None if !reset.is_empty() => json!(format!("Not modelled: what shares this chip's supply on the real board is not recorded. Only this chip is cycled.{reset}")),
        None => json!("Not modelled: the emulator has no power nets, and what shares this chip's supply on the real board is not recorded. Only this chip is cycled."),
    }
}

/// The facts of a program file that cost time to find (its SHA-256, its Klipper dictionary's
/// words), kept per file, size and time: the window asks every few seconds.
fn file_facts(file: &Path) -> Value {
    use std::collections::HashMap;
    use std::sync::Mutex;
    type Key = (PathBuf, u64, Option<std::time::SystemTime>);
    static SEEN: Mutex<Option<HashMap<Key, Value>>> = Mutex::new(None);
    let meta = std::fs::metadata(file).ok();
    let size = meta.as_ref().map_or(0, |m| m.len());
    let key = (file.to_path_buf(), size, meta.and_then(|m| m.modified().ok()));
    if let Some(known) = SEEN.lock().ok().and_then(|s| s.as_ref().and_then(|s| s.get(&key).cloned())) {
        return known;
    }
    let mut f = json!({"size": size});
    f["sha256"] =
        crate::firmware::file_sha256(file).map(|s| json!(s)).unwrap_or_else(|e| unknown(format!("the file could not be read: {e}")));
    // (the program in the file, where it is shorter: as long as it says, after it what the flash kept of an older one -
    // the flash history keeps the program alone)
    if let Some(data) = crate::flashhist::image(file) {
        let program = crate::flashhist::program_of(&data);
        if program.len() < data.len() {
            f["program_size"] = json!(program.len());
            f["program_sha256"] = json!(crate::flashhist::sha256(program));
        }
    }
    match crate::firmware::dictionary(file) {
        Some(d) => {
            f["version"] = json!({"app": d["app"].as_str().unwrap_or("Klipper"), "version": d["version"], "build": d["build_versions"],
                                  "mcu": d["config"]["MCU"], "clock_hz": d["config"]["CLOCK_FREQ"]});
        }
        None => f["version"] = unknown("no Klipper dictionary was found in the file: it is not Klipper or Kalico, or not a whole program"),
    }
    if let Ok(mut s) = SEEN.lock() {
        s.get_or_insert_with(HashMap::new).insert(key, f.clone());
    }
    f
}

fn relative(m: &Machine, p: &Path) -> String {
    p.strip_prefix(&m.dir).map(|r| r.to_string_lossy().replace('\\', "/")).unwrap_or_else(|_| p.to_string_lossy().to_string())
}

/// The chip's program: its file, what is in it, where it came from.
fn program(m: &Machine, chip: &Value) -> Value {
    let name = chip["name"].as_str().unwrap_or("");
    let package_file = chip["firmware"].as_str().unwrap_or("");
    let Some(file) = simchips::firmware_file(&m.dir, chip) else {
        return unknown(if package_file.is_empty() {
            "the printer's description names no firmware file for this chip".to_string()
        } else {
            format!("the chip's firmware file is not in the printer's folder (fw/{package_file})")
        });
    };
    let mut p = file_facts(&file);
    p["file"] = json!(file.to_string_lossy());
    p["file_in_printer"] = json!(relative(m, &file));
    p["folder"] = json!(file.parent().map(|d| d.to_string_lossy().to_string()));
    let index = crate::flashhist::read(&m.dir, name);
    let entries = index["entries"].as_array().cloned().unwrap_or_default();
    let package = json!({"file": package_file, "package": m.meta["firmware"], "version": m.meta["firmware_version"], "says": m.meta["firmware_says"]});
    let flashed = file.starts_with(m.dir.join(crate::runner::CHIP_FLASH));
    // (the newest entry is what the chip runs: flashhist's rule; one whose SHA-256 is the file's is looked for all the same)
    let entry = entries
        .iter()
        .enumerate()
        .rev()
        .find(|(_, e)| e["sha256"] == p["sha256"] || (p["program_sha256"].is_string() && e["sha256"] == p["program_sha256"]));
    p["origin"] = if flashed {
        match entry {
            Some((i, e)) => {
                json!({"kind": "flashed", "date": e["date"], "time": e["time"], "how": e["how"], "entry": i + 1, "entries": entries.len(), "stamp": e["stamp"],
                                   "package": package,
                                   "words": format!("Flashed into the chip on {} ({}; history entry {} of {}).", e["date"].as_str().unwrap_or("?"),
                                                    e["how"].as_str().unwrap_or("how is not recorded"), i + 1, entries.len())})
            }
            None => {
                json!({"kind": "flashed", "package": package, "date": unknown("the flash history has no entry for this program yet (it is looked at once a second while the printer runs)"),
                           "words": "Written into the chip through its boot loader; the flash history has no entry for it yet."})
            }
        }
    } else if let Some(given) = m.meta["chip_programs"][name].as_object() {
        // a program the firmware package does not carry, taken from a file at `create` (`machine::chip_programs`: the Ender-3 V3 SE's mainboard)
        json!({"kind": "given", "package": package, "entry": entry.map(|(i, _)| i + 1), "entries": entries.len(),
               "words": format!("Not the firmware package's (it carries none for this chip): the file {} given when the printer was made (SHA-256 {}){}.",
                                given.get("from").and_then(Value::as_str).unwrap_or(package_file), given.get("sha256").and_then(Value::as_str).unwrap_or("not recorded"),
                                given.get("at").and_then(Value::as_str).map(|a| format!(", at {a}")).unwrap_or_default())})
    } else {
        let of = match (m.meta["firmware"].as_str(), m.meta["firmware_version"].as_str()) {
            (Some(f), Some(v)) if !f.is_empty() => format!(" of package {f}, version {v}"),
            (Some(f), _) if !f.is_empty() => format!(" of package {f}"),
            _ => " (which package the printer was made from is not recorded)".to_string(),
        };
        json!({"kind": "package", "package": package, "entry": entry.map(|(i, _)| i + 1), "entries": entries.len(),
               "words": format!("The firmware package's own: file {package_file}{of}.")})
    };
    // Creality's name for the program (what its loader reports): the history's word, else the package's file name where it is one
    let stem = Path::new(package_file).file_stem().map(|s| s.to_string_lossy().to_string()).unwrap_or_default();
    p["loader_name"] = match entry.and_then(|(_, e)| e["reports"].as_str()) {
        Some(r) => json!(r),
        // (a loader that calls itself otherwise than the package's file does - models.json "chips": "loader" - says
        // its own half first, then the program's)
        None if !flashed && stem.contains("_G") && stem.contains('-') => {
            let loaders = crate::cfg::Hints::of_model(&m.model()).loaders;
            let own = loaders.iter().find(|(n, _)| n.as_str() == name || simchips::short_name(n) == name).map(|(_, id)| id.as_str());
            match (own, stem.split_once('-')) {
                (Some(id), Some((_, program))) => json!(format!("{id}-{program}")),
                _ => json!(stem),
            }
        }
        None => unknown("this chip's loader gives no name of its own for the program, or none is recorded"),
    };
    p
}

/// What was done to the run's chips from here.
fn actions(m: &Machine) -> Value {
    std::fs::read(m.run_dir().join(ACTIONS)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_else(|| json!({}))
}

fn qom(e: &Endpoint, property: &str) -> Result<String> {
    let v = crate::qmp::ask(e, "qom-get", json!({"path": "/machine", "property": property}))?;
    v.as_str().map(str::to_string).ok_or_else(|| anyhow!("{property}: not a string"))
}

/// What the chip is doing, while the printer runs.
fn live(m: &Machine, index: usize, chip: &Value, sim: &Value, klipper: &Result<Value, String>, done: &Value, others: &[String]) -> Value {
    let name = chip["name"].as_str().unwrap_or("");
    let Some(q) = Endpoints::load(&m.run_dir()).find(&format!("{name}-qmp")) else {
        return unknown("this chip has no emulator of its own in this run");
    };
    let mut l = json!({});
    // -- the emulator's word
    let ctl = qom(&q, "chip-ctl").ok();
    let ctl_text = ctl.as_deref().unwrap_or("");
    let get = |k: &str| number(ctl_text, k).map(|v| json!(v)).unwrap_or_else(|| unknown(OLD_EMULATOR));
    l["power"] = word(ctl_text, "power").map(|v| json!(v)).unwrap_or_else(|| unknown(OLD_EMULATOR));
    l["in_loader"] = word(ctl_text, "loader").map(|v| json!(v != "none")).unwrap_or_else(|| unknown(OLD_EMULATOR));
    l["loader"] = word(ctl_text, "loader").map(|v| json!(v)).unwrap_or_else(|| unknown(OLD_EMULATOR));
    // (the chip's processor locked up - a broken program: "dead=lockup pc=0x08003f10", gd32f303.c's chip-ctl)
    if let Some(how) = word(ctl_text, "dead") {
        l["dead"] = json!({"how": how, "pc": word(ctl_text, "pc")});
    }
    // the run's record of its crash (crash.rs): the diagnosis and the fault's facts
    let crash = crate::crash::read(&m.run_dir())["chips"][name].clone();
    let crash = crash.is_object().then_some(crash).filter(|c| c["over"].is_null());
    if let Some(c) = &crash {
        l["crash"] = crate::crash::live_crash(c);
    }
    if link(chip)["kind"] == "serial" || ctl.is_none() {
        l["bytes_in"] = get("rx");
        l["bytes_out"] = get("tx");
    } else {
        l["bytes_in"] = unknown(
            "the emulator counts a serial line's bytes only; this chip's line is USB or CAN (Klipper's own count is under Klipper)",
        );
        l["bytes_out"] = l["bytes_in"].clone();
    }
    l["baud"] = match number(ctl_text, "baud") {
        Some(0) => unknown("the chip's program has not set its line's rate (it is not started, or the line is USB or CAN)"),
        Some(b) => json!(b),
        None => unknown(OLD_EMULATOR),
    };
    l["clock_hz"] = get("hz");
    let status: Value = qom(&q, "status").ok().and_then(|s| serde_json::from_str(&s).ok()).unwrap_or(Value::Null);
    l["behind_ms"] = status["behind_ms"][index].as_f64().map(|v| json!(v)).unwrap_or_else(|| unknown("the chip's emulator did not say"));
    l["time_slowed"] = status["slow"].as_f64().map(|v| json!(v)).unwrap_or_else(|| unknown("the chip's emulator did not say"));
    if let Some(why) = status["slow_for"].as_str().filter(|w| !w.is_empty()) {
        l["slowed_for"] = json!(why);
    }
    // -- the last reset
    let resets = number(ctl_text, "resets");
    let last = &done[name];
    l["resets"] = resets.map(|r| json!(r.saturating_sub(1))).unwrap_or_else(|| unknown(OLD_EMULATOR));
    l["last_reset"] = match (resets, last["resets"].as_u64()) {
        (None, _) if last.is_object() => {
            json!({"time": last["time"], "cause": format!("{} from here; whether the chip was reset again since is {OLD_EMULATOR}", last["action"].as_str().unwrap_or("an action"))})
        }
        (None, _) => unknown(OLD_EMULATOR),
        (Some(1), None) => json!({"time": m.meta["started"], "cause": "the printer's start"}),
        (Some(r), Some(at)) if r == at => {
            json!({"time": last["time"], "cause": format!("{} from here", last["action"].as_str().unwrap_or("an action"))})
        }
        (Some(r), at) => json!({"time": unknown("the emulator does not keep the time of a reset"),
                                "cause": format!("not from here: the chip's own program (Klipper's FIRMWARE_RESTART, a loader starting a new program) or the printer's computer reset it; {} reset(s) since {}",
                                                 r - at.unwrap_or(1), if at.is_some() { "the last action from here" } else { "the printer's start" })}),
    };
    // -- a simulated chip's own word
    if sim["running_as"] == SIMULATED {
        l["simulated"] = json!({"state": sim["state"], "commands": sim["commands"], "steps": sim["steps"], "late": sim["late"],
                                "commands_without_model": sim["unmodelled"], "error": sim["error"], "flashed": sim["flashed"]});
        if word(ctl_text, "loadfail").is_some() {
            l["simulated"]["chosen_failed"] = json!(
                "The chosen program has no Klipper dictionary; the simulated chip carries on as before (with the dictionary of the program it had)."
            );
        }
    }
    // -- Klipper's view
    let (cfg, _) = klipper_name(chip);
    let object = if cfg == "mcu" { "mcu".to_string() } else { format!("mcu {cfg}") };
    let mut shutdown = Value::Null;
    match klipper {
        Ok(k) => {
            let o = &k[&object];
            let state = k["webhooks"]["state"].as_str().unwrap_or("");
            let message = k["webhooks"]["state_message"].as_str().unwrap_or("").trim();
            if o.is_object() {
                let stats = &o["last_stats"];
                l["klipper"] = json!({"state": state, "message": message, "reports_version": o["mcu_version"], "reports_build": o["mcu_build_versions"],
                                      "bytes_read": stats["bytes_read"], "bytes_write": stats["bytes_write"], "bytes_retransmit": stats["bytes_retransmit"],
                                      "bytes_invalid": stats["bytes_invalid"], "awake": stats["mcu_awake"], "freq": stats["freq"],
                                      "connected": state == "ready" || (o["mcu_version"].is_string() && state != "disconnected")});
            } else {
                l["klipper"] = json!({"state": state, "message": message, "connected": unknown(format!("Klipper has no [{object}] object now (it is starting, or its configuration names the chip otherwise)"))});
            }
            // Klipper's reason when it is shut down or in error; this chip's where its message names it
            if matches!(state, "shutdown" | "error") && !message.is_empty() {
                let names_it = message.contains(&format!("'{cfg}'")) || message.contains(&format!("\"{cfg}\""));
                // (a message that names another chip and not this one is that chip's: this one is not shown as shut down)
                let other =
                    others.iter().find(|o| *o != &cfg && (message.contains(&format!("'{o}'")) || message.contains(&format!("\"{o}\""))));
                match other {
                    Some(o) if !names_it => l["klipper"]["over"] = json!(o),
                    _ => shutdown = json!({"state": state, "reason": message, "names_this_chip": names_it}),
                }
            }
        }
        Err(why) => l["klipper"] = unknown(why.clone()),
    }
    if sim["error"].is_string() {
        shutdown = json!({"state": "shutdown", "reason": sim["error"], "names_this_chip": true, "from": "the simulated chip"});
    }
    l["shutdown"] = shutdown.clone();
    // -- the state in a word, the strongest first
    // (who took its power: "off=board" - the printer's computer switched the chips' supply off, the K1 family's PB28)
    let off_by = word(ctl_text, "off");
    if let Some(by) = &off_by {
        l["power_off_by"] = json!(by);
    }
    let board = m.board().ok();
    let supply_pin = board.as_ref().and_then(|b| b.chip_supply_pin(name).map(|p| format!(" (its pin {p} low)"))).unwrap_or_default();
    let (state, words) = if l["power"] == "off" {
        (
            "unpowered",
            match off_by.as_deref() {
                Some("board") => format!("Without power: the printer's computer has switched the chips' supply off{supply_pin}"),
                Some("hand+board") => format!(
                    "Without power (switched off from here; and the printer's computer has switched the chips' supply off{supply_pin})"
                ),
                _ => "Without power (switched off from here)".to_string(),
            },
        )
    } else if l["power"] == "held" {
        (
            "held",
            format!(
                "Held in reset by the printer's computer{}",
                board.as_ref().and_then(|b| b.chip_reset_pin(name).map(|p| format!(" (its pin {p} low)"))).unwrap_or_default()
            ),
        )
    } else if l["dead"].is_object() && l["in_loader"] != true {
        // (the state key stays "dead": scripts read it; the words say what happened and why)
        ("dead", crate::crash::dead_words(crash.as_ref().filter(|c| c["kind"] == "dead"), l["dead"]["pc"].as_str()))
    } else if l["in_loader"] == true {
        (
            "loader",
            match l["loader"].as_str() {
                Some("rom") => "In the chip's ROM boot loader",
                Some("stage") => {
                    "In FlashForge's boot stage (it says \"Ready\" until the printer's system starts the program or sends a new one)"
                }
                Some("listening") => {
                    "In Creality's boot loader (it starts the program when the printer's system says so, or after 16 s without a handshake)"
                }
                _ => "In its boot loader",
            }
            .to_string(),
        )
    } else if shutdown["names_this_chip"] == true {
        ("shutdown", format!("Shut down: {}", shutdown["reason"].as_str().unwrap_or("")))
    } else if shutdown.is_object() {
        (
            "shutdown",
            format!("Klipper is in {}: {}", shutdown["state"].as_str().unwrap_or("shutdown"), shutdown["reason"].as_str().unwrap_or("")),
        )
    } else if sim["running_as"] == SIMULATED && sim["state"] == "waiting" {
        ("waiting", "Started; Klipper has not configured it (yet)".to_string())
    } else if let Some(c) = crash.as_ref().filter(|c| c["kind"] == "loop") {
        ("running", format!("Keeps resetting: {}. {}", c["words"].as_str().unwrap_or(""), c["more"].as_str().unwrap_or("")))
    } else if l["klipper"]["connected"] == true {
        ("running", "Running; Klipper is connected".to_string())
    } else if l["klipper"]["state"].is_string() {
        (
            "running",
            format!(
                "Running; Klipper is {}{}",
                l["klipper"]["state"].as_str().filter(|s| !s.is_empty()).unwrap_or("not answering"),
                l["klipper"]["over"].as_str().map(|o| format!(" over another chip ({o})")).unwrap_or_default()
            ),
        )
    } else {
        ("running", "Running; unknown whether Klipper is talking to it".to_string())
    };
    // a debugger on the chip (chipdebug.rs): asked only where one was put on; halted by it, that is its state
    let (state, words) = match crate::chipdebug::live(&m.run_dir(), name, &q) {
        Some(d) => {
            let halted = d["halted"] == true && !matches!(state, "unpowered" | "held" | "dead");
            let words = if halted { d["words"].as_str().unwrap_or("").to_string() } else { words };
            l["debug"] = d;
            (if halted { "halted" } else { state }, words)
        }
        None => (state, words),
    };
    l["state"] = json!(state);
    l["state_words"] = json!(words);
    l
}

/// Klipper's objects for the chips, or why they cannot be had.
fn klipper(m: &Machine, chips: &[Value]) -> Result<Value, String> {
    let Some(moon) = crate::tools::moonraker(m) else {
        return Err("this printer has no Moonraker answering (Klipper's own view of its chips is asked there)".into());
    };
    let mut names = vec!["webhooks".to_string()];
    for c in chips {
        let (cfg, _) = klipper_name(c);
        names.push(if cfg == "mcu" { "mcu".into() } else { format!("mcu%20{cfg}") });
    }
    let refs: Vec<&str> = names.iter().map(String::as_str).collect();
    match moon.objects(&refs) {
        Ok(v) => Ok(v),
        // (one name Klipper does not have fails the whole query: Klipper's state alone then)
        Err(_) => moon.objects(&["webhooks"]).map_err(|e| format!("Moonraker did not answer: {e}")),
    }
}

/// What each action would do to this chip, or why it cannot be done: for the buttons.
fn can(m: &Machine, chip: &Value, sim: &Value, running: bool) -> Value {
    let off = "The printer is off: a chip that is not running cannot be reset.";
    if !running {
        return json!({"reset": {"ok": false, "why": off}, "power_cycle": {"ok": false, "why": off}, "boot": {"ok": false, "why": off},
                      "use": {"now": false, "words": "The printer is off: the chosen program runs from its next start."}});
    }
    let name = chip["name"].as_str().unwrap_or("");
    let ctl = Endpoints::load(&m.run_dir()).find(&format!("{name}-qmp")).and_then(|q| qom(&q, "chip-ctl").ok());
    let load = ctl.as_deref().and_then(|c| word(c, "load"));
    // the printer's computer has the chips' supply off (the K1 family's PB28): nothing a hand does here brings this one back
    if ctl.as_deref().and_then(|c| word(c, "off")).is_some_and(|by| by.contains("board")) {
        let why = format!(
            "The printer's computer has switched the chips' supply off{}: the chip has no power until it switches it on again.",
            m.board().ok().and_then(|b| b.chip_supply_pin(name).map(|p| format!(" (its pin {p} low)"))).unwrap_or_default()
        );
        return json!({"reset": {"ok": false, "why": why}, "power_cycle": {"ok": false, "why": why}, "boot": {"ok": false, "why": why},
                      "use": {"now": false, "words": format!("{why} The chosen program runs from the printer's next start (stop, start).")}});
    }
    let family = chip["family"].as_str().unwrap_or("");
    let simulated = sim["running_as"] == SIMULATED;
    let kind = link(chip)["kind"].as_str().unwrap_or("").to_string();
    let reset = json!({"ok": true, "words": "The chip's reset button: its pins are released (heaters off), its program starts again. Klipper loses the chip and reports it; FIRMWARE_RESTART brings it back."});
    let power = if family == "rp2040" {
        json!({"ok": false, "why": "An RP2040's power cannot be switched in the emulator yet; Reset can."})
    } else if simulated && kind != "serial" {
        json!({"ok": false, "why": format!("A simulated chip on {} cannot be switched off yet (it would come back on the bus on its own); Reset can, or set the chip to emulated.", if kind == "usb" { "USB" } else { "CAN" })})
    } else {
        json!({"ok": true, "words": format!("Power off for a second, then on: the chip loses its memory and starts from nothing. {}", shares_power(m, name).as_str().unwrap_or(""))})
    };
    let boot = match family {
        "gd32f303" | "gd32e230" if chip["board"] != "creator5" => {
            json!({"ok": true, "same_as_reset": true, "words": "This chip's boot loader (Creality's) runs at every reset and hands over to the program on its own: the same as Reset."})
        }
        "gd32h737" if chip["board"] == "creator5" => {
            json!({"ok": true, "words": "Reset with the BOOT0 pin high: the chip's ROM loader has the serial line until a flasher starts a program or the chip is reset again."})
        }
        "n32g455" | "n32g430" => {
            json!({"ok": true, "words": "Reset into FlashForge's boot stage, which stays (\"Ready\") until the printer's system starts the program or sends a new one - at the printer's next start at the latest."})
        }
        _ => json!({"ok": false, "why": format!("No way into a boot loader of this chip ({family}) from its board is modelled.")}),
    };
    // "Run this one" while the printer runs: in place where the chip's emulator can take another program at a reset
    let next =
        |why: &str| json!({"now": false, "words": format!("{why} The chosen program runs from the printer's next start (stop, start).")});
    let now = |how: &str| json!({"now": true, "words": format!("In place: the chip is held, {how}, and released - it starts the chosen program. Klipper loses the chip and reports it; FIRMWARE_RESTART brings it back on the new program.")});
    let using = if family == "rp2040" {
        next("An RP2040's flash cannot be replaced while the printer runs yet.")
    } else if simulated && kind != "serial" {
        next(&format!(
            "A simulated chip on {} is made from its program's dictionary once, at the printer's start.",
            if kind == "usb" { "USB" } else { "CAN" }
        ))
    } else {
        match load.as_deref() {
            Some("flash") => now("its flash replaced by the chosen program"),
            Some("model") => now("its model rebuilt from the chosen program's dictionary (a simulated chip runs no code)"),
            Some("flash-file") => json!({"now": true, "not_factory": true,
                "words": "In place for a flashed program: the chip is reset and its model rebuilt from the program's dictionary (a simulated chip runs no code). \
                          The firmware package's own program (factory): from the printer's next start with this emulator build."}),
            Some(_) => next("This chip was started without a program file of its own."),
            None => next("This emulator build cannot put another program into a running chip (it is older than the Chips view)."),
        }
    };
    json!({"reset": reset, "power_cycle": power, "boot": boot, "use": using})
}

/// Every chip of the printer: {"printer", "running", "chips": [...]}.
pub fn status(m: &Machine) -> Value {
    let desc = m.desc();
    let chips: Vec<Value> = desc["mcus"].as_array().cloned().unwrap_or_default();
    let running = m.running();
    let sims = simchips::status(m);
    let klipper = if running && !chips.is_empty() { klipper(m, &chips) } else { Err("the printer is off".into()) };
    let done = if running { actions(m) } else { json!({}) };
    let hw = crate::hw::netlist::view::of_printer(&m.dir);
    let mut list = Vec::new();
    let names: Vec<String> = chips.iter().map(|c| klipper_name(c).0).collect();
    for (index, c) in chips.iter().enumerate() {
        let Some(name) = c["name"].as_str() else { continue };
        let sim = sims.as_array().into_iter().flatten().find(|s| s["name"] == name).cloned().unwrap_or(Value::Null);
        let (cfg, section) = klipper_name(c);
        let board = hw["boards"]
            .as_array()
            .into_iter()
            .flatten()
            .find(|b| b["chips"].as_array().into_iter().flatten().any(|k| k["id"] == name))
            .and_then(|b| b["name"].as_str().or(b["id"].as_str()).or(b["part"].as_str()))
            .map(|b| json!(b))
            .unwrap_or_else(|| unknown("this printer has no hardware file (hardware.json) yet to say which board the chip is on: it gets one at its next start"));
        let program = program(m, c);
        let set = sim["kind"].as_str().unwrap_or(simchips::EMULATED);
        let now = sim["running_as"].as_str().unwrap_or(set);
        let mut e = json!({
            "name": name, "index": index, "board": board, "family": c["family"],
            "part": program["version"]["mcu"].as_str().map(|p| json!(p)).unwrap_or_else(|| unknown("the program's dictionary would name it, and there is none")),
            "klipper_name": cfg, "klipper_section": section, "link": link(c),
            "run": {"set": set, "now": if running { json!(now) } else { Value::Null },
                    // (simulated: with what this chip's model leaves out, simchips::model_gaps)
                    "note": match (now == SIMULATED, sim["gaps"].as_str()) {
                        (true, Some(gaps)) => format!("{SIMULATED_NOTE} {gaps}"),
                        (true, None) => SIMULATED_NOTE.to_string(),
                        _ => EMULATED_NOTE.to_string(),
                    },
                    "change": sim["note"], "emulated_only": sim["emulated_only"], "gaps": sim["gaps"]},
            "program": program,
            "shares_power": shares_power(m, name),
            "can": can(m, c, &sim, running),
        });
        e["can"]["debug"] = crate::chipdebug::can(c, &sim, running);
        e["live"] = if running { live(m, index, c, &sim, &klipper, &done, &names) } else { unknown("the printer is off") };
        // the version the running chip reports, where it is not the file's
        let file_version = e["program"]["version"]["version"].as_str().map(str::to_string);
        let reports = e["live"]["klipper"]["reports_version"].as_str().map(str::to_string);
        e["reports"] = match (&reports, &file_version) {
            (Some(r), Some(f)) if r == f => json!({"version": r, "same": true}),
            (Some(r), _) => json!({"version": r, "same": false}),
            (None, _) if !running => unknown("the printer is off"),
            (None, _) => unknown("Klipper has not said which version this chip reported (no Moonraker, or the chip is not connected)"),
        };
        list.push(e);
    }
    json!({"printer": m.id, "name": m.meta["name"], "running": running, "chips": list})
}

// ---- the actions

pub(crate) fn chip_of(m: &Machine, name: &str) -> Result<(Value, Endpoint)> {
    let desc = m.desc();
    let Some(known) = simchips::chip_named(&desc, name) else {
        bail!("this printer's chips are {}", simchips::names(&desc).join(", "));
    };
    if !m.running() {
        bail!(
            "The printer is off: a chip that is not running cannot be reset. Its program and history can be looked at (chips {} status).",
            m.id
        );
    }
    let chip = desc["mcus"].as_array().into_iter().flatten().find(|c| c["name"] == known.as_str()).cloned().unwrap_or(Value::Null);
    let q = Endpoints::load(&m.run_dir())
        .find(&format!("{known}-qmp"))
        .ok_or_else(|| anyhow!("chip \"{known}\" has no emulator of its own in this run"))?;
    Ok((chip, q))
}

fn ctl(q: &Endpoint, what: &str) -> Result<()> {
    crate::qmp::ask(q, "qom-set", json!({"path": "/machine", "property": "chip-ctl", "value": what})).map(|_| ()).map_err(|e| {
        let text = format!("{e:#}");
        if text.contains("not found") {
            anyhow!("this emulator build cannot do that (it is older than the Chips view); Reset works with it")
        } else {
            anyhow!("{text}")
        }
    })
}

/// The action into the log and the run's record (also `liveswap`'s switch).
pub(crate) fn record(m: &Machine, chip: &str, action: &str, said: &str, q: &Endpoint) {
    use std::io::Write;
    let now = crate::tools::unix_now();
    let resets = qom(q, "chip-ctl").ok().and_then(|c| number(&c, "resets"));
    let mut all = actions(m);
    all[chip] = json!({"time": now, "action": action, "resets": resets});
    let _ = std::fs::write(m.run_dir().join(ACTIONS), all.to_string());
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(m.dir.join(LOG)) {
        let _ = writeln!(f, "{now:.0} chip \"{chip}\": {action} - {said}");
    }
}

fn klipper_will(m: &Machine) -> &'static str {
    let _ = m;
    "Klipper will lose the chip and report it (FIRMWARE_RESTART, or RESTART after a shutdown, brings it back)."
}

/// The chip's reset button.
pub fn reset(m: &Machine, name: &str) -> Result<String> {
    let (chip, q) = chip_of(m, name)?;
    let known = chip["name"].as_str().unwrap_or(name).to_string();
    crate::qmp::ask(&q, "system_reset", json!({}))?;
    let said =
        format!("chip \"{known}\" was reset (its reset button): its pins are released, its program starts again. {}", klipper_will(m));
    record(m, &known, "Reset", &said, &q);
    Ok(said)
}

/// Its power taken away for `off` and given back.
pub fn power_cycle(m: &Machine, name: &str, off: Duration) -> Result<String> {
    let (chip, q) = chip_of(m, name)?;
    let known = chip["name"].as_str().unwrap_or(name).to_string();
    let sim = simchips::status(m).as_array().into_iter().flatten().find(|s| s["name"] == known.as_str()).cloned().unwrap_or(Value::Null);
    let can = can(m, &chip, &sim, true);
    if can["power_cycle"]["ok"] != true {
        bail!("{}", can["power_cycle"]["why"].as_str().unwrap_or("this chip's power cannot be switched"));
    }
    ctl(&q, "off")?;
    std::thread::sleep(off);
    ctl(&q, "on")?;
    let said = format!(
        "chip \"{known}\" was without power for {} ms and has it again: it starts from nothing. Shared supply: {} {}",
        off.as_millis(),
        shares_power(m, &known).as_str().unwrap_or(""),
        klipper_will(m)
    );
    record(m, &known, "Power cycle", &said, &q);
    Ok(said)
}

/// Reset into its boot loader, where it has one that stays.
pub fn boot_loader(m: &Machine, name: &str) -> Result<String> {
    let (chip, q) = chip_of(m, name)?;
    let known = chip["name"].as_str().unwrap_or(name).to_string();
    let sim = simchips::status(m).as_array().into_iter().flatten().find(|s| s["name"] == known.as_str()).cloned().unwrap_or(Value::Null);
    let can = can(m, &chip, &sim, true);
    let boot = &can["boot"];
    if boot["ok"] != true {
        bail!("{}", boot["why"].as_str().unwrap_or("this chip has no boot loader to start into"));
    }
    if boot["same_as_reset"] == true {
        crate::qmp::ask(&q, "system_reset", json!({}))?;
    } else {
        ctl(&q, "boot")?;
    }
    let said = format!("chip \"{known}\": {} {}", boot["words"].as_str().unwrap_or(""), klipper_will(m));
    record(m, &known, "Boot loader", &said, &q);
    Ok(said)
}

/// "Run this one": an entry of the chip's flash history (a stamp, "factory") becomes its program -
/// flashhist's `use`, its record by its own rule - and, while the printer runs and where the
/// chip's emulator can, at once: the chip held, its flash replaced, the chip let go. Else from
/// the printer's next start, as flashhist has it. What was done.
pub fn use_program(m: &Machine, name: &str, which: &str, now: bool) -> Result<String> {
    if !now || !m.running() {
        return crate::flashhist::use_on(m, name, which);
    }
    let (chip, q) = chip_of(m, name)?;
    let known = chip["name"].as_str().unwrap_or(name).to_string();
    let sim = simchips::status(m).as_array().into_iter().flatten().find(|s| s["name"] == known.as_str()).cloned().unwrap_or(Value::Null);
    let using = can(m, &chip, &sim, true)["use"].clone();
    if using["now"] != true {
        bail!(
            "{} (Without --now: chips {} use {known} {which}, with the printer off.)",
            using["words"].as_str().unwrap_or("Not while the printer runs."),
            m.id
        );
    }
    let before = simchips::firmware_file(&m.dir, &chip);
    // a simulated chip speaks by the program's dictionary: a program without one cannot be chosen for it (nothing is changed)
    if sim["running_as"] == SIMULATED {
        let all = crate::flashhist::summary(&m.dir);
        let entry = all
            .as_array()
            .into_iter()
            .flatten()
            .find(|c| c["chip"] == known.as_str())
            .and_then(|c| c["entries"].as_array())
            .into_iter()
            .flatten()
            .find(|e| {
                which == "factory" && e["stamp"] == "factory"
                    || e["stamp"].as_str().is_some_and(|s| which != "factory" && s.starts_with(which))
            })
            .cloned();
        if entry.as_ref().is_some_and(|e| e["version"].is_null()) {
            bail!("The chosen program has no Klipper dictionary, and a simulated chip speaks by its program's dictionary: nothing was changed. Set the chip to emulated to run that program (set {} chip.{known}=emulated, from the printer's next start).", m.id);
        }
    }
    let said = crate::flashhist::use_version(&m.dir, &known, which)?;
    let file = simchips::firmware_file(&m.dir, &chip).ok_or_else(|| anyhow!("chip \"{known}\": the chosen program's file is not there"))?;
    let flashed = file.starts_with(m.dir.join(crate::runner::CHIP_FLASH));
    if using["not_factory"] == true && !flashed {
        let said = format!("{said}. With this emulator build a simulated chip takes the firmware package's own program only at the printer's start: stop and start the printer.");
        record(m, &known, "Run this one (from the next start)", &said, &q);
        return Ok(said);
    }
    let done = match ctl(&q, &format!("load={}", file.display())) {
        Ok(()) => Ok(()),
        // (a simulated chip of an emulator without the model's own taking: it reads its flash file again at a reset)
        Err(_) if using["not_factory"] == true => crate::qmp::ask(&q, "system_reset", json!({})).map(|_| ()),
        Err(e) => Err(e),
    };
    if let Err(e) = done {
        let said = format!("{said} - but the running chip did not take it ({e:#}): it runs it from the printer's next start");
        record(m, &known, "Run this one (from the next start)", &said, &q);
        bail!("{said}");
    }
    let said = format!(
        "{} now: the chip was held, its program replaced{} and the chip released. {}",
        said.trim_end_matches(" from its next start")
            .replace(" already: nothing changed", " (it was the chip's program already; loaded again)"),
        if before.as_deref() == Some(file.as_path()) { "" } else { " (another file)" },
        klipper_will(m)
    );
    record(m, &known, "Run this one", &said, &q);
    Ok(said)
}

/// "Another file": a program file that is not in the chip's history becomes its program - written
/// into its flash as a programmer on its debug pins would (the printer's own updater is not run),
/// then an entry of its history as any whole program. While the printer runs and `now`, at once
/// where the chip's emulator can take it (the chip held, its flash replaced, let go), as `use_program`;
/// else from the printer's next start (the printer off). A binary image or an Intel HEX file.
pub fn use_file(m: &Machine, name: &str, file: &Path, now: bool) -> Result<String> {
    let desc = m.desc();
    let Some(known) = simchips::chip_named(&desc, name) else {
        bail!("this printer's chips are {}", simchips::names(&desc).join(", "));
    };
    let data = crate::flashhist::image(file).ok_or_else(|| anyhow!("{} cannot be read", file.display()))?;
    if crate::flashhist::written_len(&data) == 0 {
        bail!("{} holds no program (it is empty or all 0xFF)", file.display());
    }
    let chip = desc["mcus"].as_array().into_iter().flatten().find(|c| c["name"] == known.as_str()).cloned().unwrap_or(Value::Null);
    let running = m.running();
    let q = if now && running {
        let (_, q) = chip_of(m, &known)?;
        let sim =
            simchips::status(m).as_array().into_iter().flatten().find(|s| s["name"] == known.as_str()).cloned().unwrap_or(Value::Null);
        let using = can(m, &chip, &sim, true)["use"].clone();
        if using["now"] != true || using["not_factory"] == true {
            bail!(
                "{} (Without \"now\": with the printer off, from its next start.)",
                using["words"].as_str().unwrap_or("Not while the printer runs.")
            );
        }
        Some(q)
    } else {
        if running {
            bail!("Switch the printer off first (scribbler stop {}), or put the program in at once (now): a chip's program is chosen for its next start.", m.id);
        }
        None
    };
    let flash = m.dir.join(crate::runner::CHIP_FLASH);
    std::fs::create_dir_all(&flash)?;
    let target = flash.join(format!("{known}.bin"));
    let tmp = flash.join(format!("{known}.bin.new"));
    std::fs::write(&tmp, &data)?;
    std::fs::rename(&tmp, &target)?;
    let _ = std::fs::remove_file(PathBuf::from(format!("{}.partial", target.display())));
    // (an ELF with the program's symbols beside the file: kept in mind for a debugger, chipdebug.rs)
    crate::chipdebug::remember_beside(&m.dir, file, &data, chip["family"].as_str().unwrap_or(""));
    let shown = file.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
    let Some(q) = q else {
        let package = chip["firmware"].as_str().filter(|f| !f.is_empty()).map(|f| m.dir.join("fw").join(f));
        crate::flashhist::look(&m.dir, &known, package.as_deref(), "", crate::flashhist::HOW_USE, None)?;
        return Ok(format!("chip \"{known}\" runs {shown} ({} bytes) from its next start; it is in the chip's flash history", data.len()));
    };
    ctl(&q, &format!("load={}", target.display()))?;
    let said = format!("chip \"{known}\" runs {shown} ({} bytes) now: the chip was held, the file written into its flash as a programmer on its debug pins would, \
                        and the chip let go; it goes into the chip's flash history. {}", data.len(), klipper_will(m));
    record(m, &known, "Run a file", &said, &q);
    Ok(said)
}

/// The status as text, for `scribbler chips ID` and the window's "Copy all": no path outside
/// the printer's folder in it.
pub fn text(status: &Value, only: Option<&str>) -> String {
    let say = |v: &Value| -> String {
        match v {
            Value::Object(o) if o.contains_key("unknown") => format!("unknown - {}", o["unknown"].as_str().unwrap_or("")),
            Value::String(s) => s.clone(),
            Value::Null => "unknown".into(),
            v => v.to_string(),
        }
    };
    let mut lines: Vec<String> = Vec::new();
    let mut line = |k: &str, v: String| lines.push(if k.is_empty() { v } else { format!("  {k:<16}{v}") });
    for c in status["chips"].as_array().into_iter().flatten().filter(|c| only.is_none_or(|o| c["name"] == o)) {
        let l = &c["live"];
        line("chip", format!("{} ({}, part {}), board: {}", say(&c["name"]), say(&c["family"]), say(&c["part"]), say(&c["board"])));
        line("Klipper's", format!("[{}]", say(&c["klipper_section"])));
        line(
            "line",
            if c["link"]["kind"].is_string() {
                format!("{} {}, to {}", say(&c["link"]["kind"]), say(&c["link"]["device"]), say(&c["link"]["to"]))
            } else {
                say(&c["link"])
            },
        );
        line(
            "runs as",
            format!("{}{}", say(&c["run"]["note"]), c["run"]["change"].as_str().map(|n| format!(" ({n})")).unwrap_or_default()),
        );
        let p = &c["program"];
        if p["file"].is_string() {
            let v = &p["version"];
            line(
                "version",
                if v["version"].is_string() {
                    format!("{} {} (build: {})", say(&v["app"]), say(&v["version"]), say(&v["build"]))
                } else {
                    say(v)
                },
            );
            line("loader's name", say(&p["loader_name"]));
            line("file", format!("{} ({} bytes)", say(&p["file_in_printer"]), p["size"]));
            line("sha256", say(&p["sha256"]));
            if let Some(n) = p["program_size"].as_u64() {
                line("program", format!("its first {n} bytes, SHA-256 {} (as long as the program says; the rest is erased flash or what an earlier program left)", say(&p["program_sha256"])));
            }
            line("where from", say(&p["origin"]["words"]));
        } else {
            line("program", say(p));
        }
        line(
            "chip reports",
            match &c["reports"] {
                r if r["same"] == true => "the same version".to_string(),
                r if r["version"].is_string() => format!("{} - NOT the file's version", say(&r["version"])),
                r => say(r),
            },
        );
        if l["state"].is_string() {
            line("state", say(&l["state_words"]));
            if l["crash"].is_object() {
                line(
                    "crash",
                    format!(
                        "{} ({}) - report {}",
                        say(&l["crash"]["diagnosis"]),
                        l["crash"]["evidence"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join(", "),
                        say(&l["crash"]["report"])
                    ),
                );
            }
            if l["shutdown"].is_object() {
                line("shutdown", say(&l["shutdown"]["reason"]));
            }
            if l["debug"].is_object() {
                line("debugger", say(&l["debug"]["words"]));
            }
            let k = &l["klipper"];
            line(
                "Klipper",
                if k["state"].is_string() {
                    format!(
                        "{}; read {} / wrote {} bytes, {} retransmitted",
                        say(&k["state"]),
                        say(&k["bytes_read"]),
                        say(&k["bytes_write"]),
                        say(&k["bytes_retransmit"])
                    )
                } else {
                    say(k)
                },
            );
            line("baud", say(&l["baud"]));
            line("clock", format!("{} Hz", say(&l["clock_hz"])));
            line(
                "behind by",
                format!(
                    "{} ms; time slowed {}x{}",
                    say(&l["behind_ms"]),
                    say(&l["time_slowed"]),
                    l["slowed_for"].as_str().map(|w| format!(" ({w})")).unwrap_or_default()
                ),
            );
            line("last reset", if l["last_reset"]["cause"].is_string() { say(&l["last_reset"]["cause"]) } else { say(&l["last_reset"]) });
            line("bytes", format!("in {}, out {}", say(&l["bytes_in"]), say(&l["bytes_out"])));
            if l["simulated"].is_object() {
                let s = &l["simulated"];
                line("simulated", format!("{}; {} commands, {} steps, {} late; {} command(s) of its dictionary have no model (met, one stops the chip with an error that names it)", say(&s["state"]), say(&s["commands"]), say(&s["steps"]), say(&s["late"]), say(&s["commands_without_model"])));
            }
        } else {
            line("state", say(l));
        }
        line("shares power", say(&c["shares_power"]));
        line("", String::new());
    }
    let out = lines.join("\n");
    format!(
        "{} - {}\n{}\n",
        status["name"].as_str().unwrap_or(status["printer"].as_str().unwrap_or("")),
        if status["running"] == true { "running" } else { "off" },
        out
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_chips_names_and_line() {
        assert_eq!(klipper_name(&json!({"name": "nozzle"})), ("nozzle_mcu".to_string(), "mcu nozzle_mcu".to_string()));
        assert_eq!(klipper_name(&json!({"name": "mcu"})).1, "mcu");
        assert_eq!(klipper_name(&json!({"name": "eboard", "cfg_name": "eBoard"})).1, "mcu eBoard");
        assert_eq!(
            link(&json!({"serial": "/dev/ttyS7"})),
            json!({"kind": "serial", "device": "/dev/ttyS7", "to": "the printer computer's serial port 7"})
        );
        assert_eq!(link(&json!({"serial": "/dev/serial/by-id/usb-Klipper_stm32f103xe-if00"}))["kind"], "usb");
        assert!(link(&json!({}))["unknown"].is_string());
    }

    #[test]
    fn the_emulators_words() {
        let said = "power=on loader=none resets=3 rx=120 tx=4400 baud=230400 hz=72000000";
        assert_eq!((word(said, "power").as_deref(), number(said, "resets"), number(said, "baud")), (Some("on"), Some(3), Some(230400)));
        assert_eq!(number("", "rx"), None);
        // a chip whose processor locked up (a broken program) says where
        let said = "power=on loader=none resets=1 rx=0 tx=0 baud=0 hz=600000000 load=flash dead=lockup pc=0x80045c0";
        assert_eq!((word(said, "dead").as_deref(), word(said, "pc").as_deref()), (Some("lockup"), Some("0x80045c0")));
    }

    /// What cannot be known is said with its reason, in the text too; no home path in the text.
    #[test]
    fn the_text_says_what_is_not_known() {
        let s = json!({"printer": "p-1", "name": "test", "running": false, "chips": [{
            "name": "mcu", "family": "gd32f303", "part": unknown("no dictionary"), "board": "mainboard", "klipper_section": "mcu",
            "link": link(&json!({"serial": "/dev/ttyS7"})), "run": {"note": EMULATED_NOTE},
            "program": {"file": "/home/someone/printers/p-1/fw/a.bin", "file_in_printer": "fw/a.bin", "size": 10, "sha256": "ab", "version": unknown("no Klipper dictionary"),
                        "loader_name": "mcu0_120_G32-mcu0_004_000", "origin": {"words": "The firmware package's own: file a.bin."}},
            "reports": unknown("the printer is off"), "live": unknown("the printer is off"), "shares_power": "Not modelled."}]});
        let t = text(&s, None);
        assert!(
            t.contains("unknown - no Klipper dictionary")
                && t.contains("fw/a.bin (10 bytes)")
                && t.contains("unknown - the printer is off"),
            "{t}"
        );
        assert!(!t.contains("/home/"), "{t}");
        assert!(text(&s, Some("nozzle")).lines().count() <= 2);
    }
}
