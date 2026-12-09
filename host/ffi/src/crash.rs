//! A crashed chip, for the window: the run's records, a crash report's text, and the words under
//! Klipper's lines that a crash explains (scribbler_core::crash). Nothing here asks an emulator.

use super::{guarded, text};
use scribbler_core::crash;
use scribbler_core::machine::Machine;
use serde_json::{json, Value};
use std::ffi::c_char;

/// {"op": "current"} -> {"run_started", "chips": {name: record}, "current": [records not over]} |
/// {"op": "report", "chip"} -> {"file", "text"} (the chip's latest crash report; without "chip": any chip's) |
/// {"op": "annotate", "lines": ["text" | {"text", "time"}]} -> {"notes": [null | note]} (crashvis FORMAT.md) |
/// {"op": "dismiss", "chip"} -> {"dismissed": [keys]} (the chip's current alert - and that of chips the printer's computer
/// resets together with it - is quiet until its crash is over; without "chip": all).
#[no_mangle]
pub unsafe extern "C" fn nvm_crash_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let m = Machine::open(&id)?;
        match op["op"].as_str().unwrap_or("current") {
            "current" => {
                let all = if m.running() { crash::read(&m.run_dir()) } else { json!({"chips": {}}) };
                Ok(json!({"run_started": all["run_started"], "chips": all["chips"], "current": crash::current_in(&all)}))
            }
            "report" => match crash::latest_report(&m, op["chip"].as_str()) {
                Some((file, text)) => Ok(json!({"file": file, "text": text})),
                None => anyhow::bail!(
                    "no crash report of {} in the printer's folder",
                    op["chip"].as_str().map(|c| format!("chip \"{c}\"")).unwrap_or_else(|| "any chip".into())
                ),
            },
            "annotate" => {
                let lines = op["lines"].as_array().cloned().unwrap_or_default();
                Ok(json!({"notes": crash::annotate_values(&m, &lines)}))
            }
            // (the alert only - the banner, the window's state, the list's red row - until that crash is over; the record stays)
            "dismiss" => {
                anyhow::ensure!(m.running(), "the printer is off");
                Ok(json!({"dismissed": crash::dismiss(&m.run_dir(), op["chip"].as_str())?}))
            }
            o => anyhow::bail!("no such crash operation \"{o}\""),
        }
    })
}
