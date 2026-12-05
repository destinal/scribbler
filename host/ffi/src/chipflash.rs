//! The window's chip detail: the programs flashed into a printer's chips, a history of each
//! (scribbler_core::flashhist, `scribbler chips ID ...`).

use super::{guarded, text};
use scribbler_core::flashhist;
use scribbler_core::machine::Machine;
use serde_json::{json, Value};
use std::ffi::c_char;

/// {"op": "history"} -> {"chips": flashhist::summary, "running"} | {"op": "use", "chip", "which"}
/// (a stamp or "factory"; only while the printer is off) -> {"lines": [what it says]}.
#[no_mangle]
pub unsafe extern "C" fn nvm_chip_flash_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let m = Machine::open(&id)?;
        let word = |k: &str| op[k].as_str().unwrap_or("").to_string();
        match op["op"].as_str().unwrap_or("history") {
            "history" => Ok(json!({"chips": flashhist::summary(&m.dir), "running": m.running()})),
            "use" => Ok(json!({"lines": [flashhist::use_on(&m, &word("chip"), &word("which"))?]})),
            o => anyhow::bail!("no such chip-flash operation \"{o}\""),
        }
    })
}
