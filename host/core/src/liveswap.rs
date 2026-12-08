//! A controller chip switched between emulated and simulated while the printer runs.
//!
//! On a real printer, putting another program into a controller chip resets it: the chip starts
//! from nothing, its pins let go (heaters off), and Klipper, which was talking to it, sees a chip
//! that went away and shuts down until FIRMWARE_RESTART. The printer around it - its computer,
//! where the head is, how warm the bed is - stays as it was. A switch here is that: the chip's
//! emulator (its firmware in an emulated processor, or scribbler's model of it) is stopped and
//! one of the other kind started on the same line, with the same flash, while the printer's
//! computer keeps running. The new emulator takes up the printer as the other chips' emulators
//! share it (QEMU's `rejoin=on`, qemu/hw/arm/chip_rejoin.c.inc), not as at a start.
//!
//! The run (`scribbler run`, runner.rs) owns the emulators, so the switch is asked of it: the ask
//! goes into the run's folder (`ASK`), the run starts the chips anew as their settings say now
//! (the hardware file, or the printer's settings on a printer that follows its printer.cfg) and
//! answers in `DONE`. Klipper is not restarted unless that is asked for (`restart_klipper`).
//!
//! Not live (the change then applies from the printer's next start, as before): a chip on a CAN
//! bus, a chip on USB, a chip whose attachment says how it runs, a chip being debugged.
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::path::Path;
use std::time::{Duration, Instant};

use crate::machine::Machine;

/// The ask, in the run's folder: {"id": N, "chips": ["mcu", ...]}.
pub const ASK: &str = "chip-switch.json";
/// The run's answer to it: {"id": N, "ok": bool, "lines": [...], "error": "..."}.
pub const DONE: &str = "chip-switch-done.json";
/// How long a switch may take: each chip's emulator stopped and the new one answering.
const WAIT: Duration = Duration::from_secs(120);

/// Why this chip (an entry of the description's "mcus") cannot be switched while the printer
/// runs, or None.
pub fn why_not(m: &Machine, chip: &Value) -> Option<String> {
    let name = chip["name"].as_str().unwrap_or("?");
    if chip["attached"].is_string() {
        return Some(format!("Chip \"{name}\" belongs to an attachment, which decides how it runs."));
    }
    if crate::simchips::on_can(chip) {
        return Some(format!("Chip \"{name}\" is on a CAN bus, which can't be switched while the printer runs yet."));
    }
    let serial = chip["serial"].as_str().unwrap_or("");
    if !serial.starts_with("/dev/ttyS") {
        return Some(format!("Chip \"{name}\" is connected over USB, which can't be switched while the printer runs yet."));
    }
    if let Ok(board) = m.board() {
        if board.usb_also().iter().any(|(c, _, _)| *c == name) {
            return Some(format!(
                "Chip \"{name}\" also has a USB cable to the printer's computer, which can't be switched while the printer runs yet."
            ));
        }
    }
    if crate::chipdebug::debugged(&m.run_dir(), name) {
        return Some(format!("A debugger is attached to chip \"{name}\". Stop debugging it first."));
    }
    None
}

/// Whether a print is running or paused (Klipper says so), as far as can be told.
pub fn printing(m: &Machine) -> bool {
    let s = crate::tools::look(m);
    matches!(s.print.as_deref(), Some("printing" | "paused"))
}

/// The chips (by the description's names) whose running kind differs from the kind they are set
/// to now, of `which` (None: all). A chip set to the kind it runs as is left out.
pub fn differing(m: &Machine, which: Option<&[String]>) -> Vec<String> {
    crate::simchips::status(m)
        .as_array()
        .into_iter()
        .flatten()
        .filter(|s| which.is_none_or(|w| w.iter().any(|n| s["name"] == n.as_str())))
        .filter(|s| s["running_as"].is_string() && s["running_as"] != s["kind"])
        .filter_map(|s| s["name"].as_str().map(str::to_string))
        .collect()
}

/// Switches the chips (the description's names) to how they are set now, while the printer
/// runs: checks each, asks the run, waits for its answer. What was done, a line a chip.
/// `during_print`: go on even though a print is running (it stops: Klipper loses the chip).
pub fn switch(m: &Machine, chips: &[String], during_print: bool) -> Result<Vec<String>> {
    if !m.running() {
        bail!("The printer is off: the change applies when it starts.");
    }
    if chips.is_empty() {
        return Ok(vec!["Nothing to switch: every chip already runs as it is set.".to_string()]);
    }
    let desc = m.desc();
    for name in chips {
        let chip = desc["mcus"].as_array().into_iter().flatten().find(|c| c["name"] == name.as_str()).cloned();
        let Some(chip) = chip else {
            bail!("This printer has no chip \"{name}\" ({}).", crate::simchips::names(&desc).join(", "));
        };
        if let Some(why) = why_not(m, &chip) {
            bail!("{why} The change applies from the printer's next start.");
        }
    }
    if !during_print && printing(m) {
        bail!(
            "A print is running: switching a chip now stops it, as Klipper loses the chip. Nothing was switched; \
             the change applies from the printer's next start (or switch anyway with --during-print)."
        );
    }
    let run = m.run_dir();
    let id = (crate::tools::unix_now() * 1000.0) as u64;
    let _ = std::fs::remove_file(run.join(DONE));
    let tmp = run.join(format!("{ASK}.new"));
    std::fs::write(&tmp, json!({"id": id, "chips": chips}).to_string())?;
    std::fs::rename(&tmp, run.join(ASK))?;
    let began = Instant::now();
    loop {
        if let Some(done) = read(&run.join(DONE)).filter(|d| d["id"] == id) {
            let lines: Vec<String> =
                done["lines"].as_array().into_iter().flatten().filter_map(|l| l.as_str().map(str::to_string)).collect();
            if done["ok"] != true {
                bail!("{}", done["error"].as_str().unwrap_or("the switch failed"));
            }
            // (the Chips view's last reset and the printer's chip-actions.log, as its own actions)
            let ends = crate::qmp::Endpoints::load(&run);
            let now = crate::simchips::status(m);
            for (name, line) in chips.iter().zip(&lines) {
                let kind = now.as_array().into_iter().flatten().find(|s| s["name"] == name.as_str()).and_then(|s| s["running_as"].as_str());
                if let (Some(q), Some(kind)) = (ends.find(&format!("{name}-qmp")), kind) {
                    crate::chipsview::record(m, name, &format!("Switched to {kind}"), line, &q);
                }
            }
            return Ok(lines);
        }
        if !m.running() {
            bail!("The printer stopped while the chips were being switched.");
        }
        if began.elapsed() > WAIT {
            let _ = std::fs::remove_file(run.join(ASK));
            bail!("The printer's run did not answer within {} s (a run started by an older scribbler can't switch chips while it runs; stop and start the printer).", WAIT.as_secs());
        }
        std::thread::sleep(Duration::from_millis(200));
    }
}

/// After a change of how chips run (`hw ID run`, the printer's settings): the chips of `which` (a
/// chip as the printer or Klipper names it; None: every chip) that run otherwise than they are set
/// now, switched while the printer runs where they can be. A line for each chip, and whether any
/// was switched (Klipper then has lost it: `restart_klipper`). A chip that can't be switched
/// live keeps its change for the printer's next start, and its line says why.
pub fn now(m: &Machine, which: Option<&str>, during_print: bool) -> Result<(Vec<String>, bool)> {
    if !m.running() {
        return Ok((vec!["The printer is off: the change applies when it starts.".to_string()], false));
    }
    let desc = m.desc();
    let targets: Vec<String> = match which {
        Some(w) => vec![crate::simchips::chip_named(&desc, w)
            .ok_or_else(|| anyhow!("This printer has no chip \"{w}\" ({}).", crate::simchips::names(&desc).join(", ")))?],
        None => crate::simchips::names(&desc),
    };
    let differ = differing(m, Some(&targets));
    if differ.is_empty() {
        let what = if targets.len() == 1 {
            format!("Chip \"{}\" already runs as it is set", targets[0])
        } else {
            "Every chip already runs as it is set".into()
        };
        return Ok((vec![format!("{what}: nothing to switch.")], false));
    }
    let mut can = Vec::new();
    let mut lines = Vec::new();
    for name in &differ {
        let chip = desc["mcus"].as_array().into_iter().flatten().find(|c| c["name"] == name.as_str()).cloned().unwrap_or(Value::Null);
        match why_not(m, &chip) {
            Some(why) => lines.push(format!("chip \"{name}\": from the printer's next start. {why}")),
            None => can.push(name.clone()),
        }
    }
    if can.is_empty() {
        return Ok((lines, false));
    }
    let mut done = switch(m, &can, during_print)?;
    done.append(&mut lines);
    Ok((done, true))
}

/// What to tell the user after chips were switched and Klipper was not restarted (`several`: more
/// than one chip may have been).
pub fn klipper_lost(several: bool) -> String {
    let what = if several { "the switched chips" } else { "the switched chip" };
    format!(
        "Klipper has lost {what}: it reports an error once it notices (an idle Klipper may not at once), until it is restarted \
         (`scribbler gcode ID FIRMWARE_RESTART`, --restart-klipper, or Restart Klipper in the app)."
    )
}

/// Klipper restarted with its chips (FIRMWARE_RESTART), and waited for until it is ready again.
pub fn restart_klipper(m: &Machine) -> Result<String> {
    // (Klipper restarts while answering: the request may be reported as lost)
    let sent = m.gcode("FIRMWARE_RESTART");
    let via = match &sent {
        Ok(v) => match v["via"].as_str() {
            Some("moonraker") => " through Moonraker",
            Some("creality") => " through Creality's service",
            Some("adb") => " through the adb link",
            _ => "",
        },
        Err(e) => return Err(anyhow!("{e:#}")),
    };
    // Klipper took it (klippy_socket::firmware_restart): a moment for it to leave "ready" - an idle Klipper may
    // not have noticed the lost chip yet, and a restart can be over before it is seen - then ready again
    let began = Instant::now();
    while began.elapsed() < Duration::from_secs(5) && crate::tools::look(m).klippy.as_deref() == Some("ready") {
        std::thread::sleep(Duration::from_millis(300));
    }
    let w = crate::tools::Waiting { timeout: Duration::from_secs(180), grace: Duration::from_secs(45) };
    let out = crate::tools::wait(&m.id, crate::tools::Want::Ready, w, &mut |_| {})?;
    match out {
        crate::tools::Outcome::Reached(_) => Ok(format!("Klipper restarted (FIRMWARE_RESTART, sent{via}) and is ready.")),
        crate::tools::Outcome::TimedOut(s) | crate::tools::Outcome::Failed(_, s) => {
            let why = if s.klippy_message.trim().is_empty() {
                s.klippy.clone().unwrap_or_else(|| "no answer".into())
            } else {
                s.klippy_message.trim().to_string()
            };
            Err(anyhow!("Klipper is not ready after FIRMWARE_RESTART{via}: {why}"))
        }
    }
}

fn read(file: &Path) -> Option<Value> {
    std::fs::read(file).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok())
}

// ---- the run's side (runner.rs)

/// An ask the run has not answered yet: (its id, the chips). Taken: the file goes.
pub fn asked(run: &Path) -> Option<(u64, Vec<String>)> {
    let file = run.join(ASK);
    if !file.is_file() {
        return None;
    }
    let v = read(&file);
    let _ = std::fs::remove_file(&file);
    let v = v?;
    let chips = v["chips"].as_array()?.iter().filter_map(|c| c.as_str().map(str::to_string)).collect();
    Some((v["id"].as_u64()?, chips))
}

/// The run's answer to the ask `id`.
pub fn answer(run: &Path, id: u64, result: &Result<Vec<String>>) {
    let v = match result {
        Ok(lines) => json!({"id": id, "ok": true, "lines": lines}),
        Err(e) => json!({"id": id, "ok": false, "error": format!("{e:#}")}),
    };
    let tmp = run.join(format!("{DONE}.new"));
    if std::fs::write(&tmp, v.to_string()).is_ok() {
        let _ = std::fs::rename(&tmp, run.join(DONE));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_ask_is_taken_once_and_answered() {
        let dir = std::env::temp_dir().join(format!("liveswap-ask-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        assert!(asked(&dir).is_none());
        std::fs::write(dir.join(ASK), json!({"id": 7, "chips": ["mcu", "nozzle"]}).to_string()).unwrap();
        assert_eq!(asked(&dir), Some((7, vec!["mcu".to_string(), "nozzle".to_string()])));
        assert!(asked(&dir).is_none(), "taken: the file goes");
        answer(&dir, 7, &Ok(vec!["chip \"mcu\": simulated now (it was emulated)".into()]));
        let done = read(&dir.join(DONE)).unwrap();
        assert_eq!(done["id"], 7);
        assert_eq!(done["ok"], true);
        answer(&dir, 8, &Err(anyhow!("no")));
        let done = read(&dir.join(DONE)).unwrap();
        assert_eq!((done["id"].as_u64(), done["ok"].as_bool(), done["error"].as_str()), (Some(8), Some(false), Some("no")));
        let _ = std::fs::remove_dir_all(&dir);
    }
}
