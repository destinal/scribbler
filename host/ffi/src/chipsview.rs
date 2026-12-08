//! The window's Chips view: each controller chip of a printer - what it is, the program it
//! runs and where that came from, what it is doing - and a hand's actions at its board
//! (scribbler_core::chipsview, `scribbler chips ID ...`).

use super::{guarded, text};
use scribbler_core::chipsview;
use scribbler_core::machine::Machine;
use serde_json::{json, Value};
use std::ffi::c_char;

/// {"op": "status"} -> chipsview::status, with "text" (the whole as text, for "Copy all": no
/// path outside the printer's folder in it) | {"op": "reset" | "power-cycle" | "boot", "chip",
/// "off_ms" (power-cycle; 1000)} | {"op": "use", "chip", "which" (a stamp, "factory"), "now": true (in place while
/// the printer runs, where the chip's "can"."use"."now" says so)} | {"op": "use-file", "chip", "file" (a program file not
/// in the history: written into the flash as a programmer would), "now"} -> {"lines": [what was done]} |
/// {"op": "debug", "chip", "port", "wait", "elf" | "off": true} -> chipdebug::on / off.
#[no_mangle]
pub unsafe extern "C" fn nvm_chips_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let m = Machine::open(&id)?;
        let chip = op["chip"].as_str().unwrap_or("").to_string();
        match op["op"].as_str().unwrap_or("status") {
            "status" => {
                let mut s = chipsview::status(&m);
                let texts: Vec<Value> =
                    s["chips"].as_array().into_iter().flatten().map(|c| json!(chipsview::text(&s, c["name"].as_str()))).collect();
                for (c, t) in s["chips"].as_array_mut().into_iter().flatten().zip(texts) {
                    c["text"] = t;
                }
                Ok(s)
            }
            "reset" => Ok(json!({"lines": [chipsview::reset(&m, &chip)?]})),
            "power-cycle" => Ok(
                json!({"lines": [chipsview::power_cycle(&m, &chip, std::time::Duration::from_millis(op["off_ms"].as_u64().unwrap_or(1000)))?]}),
            ),
            "boot" => Ok(json!({"lines": [chipsview::boot_loader(&m, &chip)?]})),
            "use" => Ok(json!({"lines": [chipsview::use_program(&m, &chip, op["which"].as_str().unwrap_or(""), op["now"] == true)?]})),
            "use-file" => Ok(
                json!({"lines": [chipsview::use_file(&m, &chip, std::path::Path::new(op["file"].as_str().unwrap_or("")), op["now"] == true)?]}),
            ),
            // a debugger on the chip (chipdebug.rs): {"chip", "off": true | "port", "wait"} -> {"lines", "command", "port", ...}
            "debug" => {
                let ask = scribbler_core::chipdebug::Ask {
                    chip: chip.clone(),
                    off: op["off"] == true,
                    port: op["port"].as_u64().map(|p| p as u16),
                    wait: op["wait"] == true,
                    elf: op["elf"].as_str().filter(|e| !e.is_empty()).map(std::path::PathBuf::from),
                };
                if ask.off {
                    scribbler_core::chipdebug::off(&m, &chip)
                } else {
                    scribbler_core::chipdebug::on(&m, &ask)
                }
            }
            // switched while the printer runs to how each is set now (liveswap): {"chip": NAME | "all", "during_print"} ->
            // {"lines", "switched"}; "can-switch" -> {"printing", "chips": [{"name", "differs", "why_not"}]}; "printing"
            "switch" => {
                let which = (!chip.is_empty() && chip != "all").then_some(chip.as_str());
                let (lines, switched) = scribbler_core::liveswap::now(&m, which, op["during_print"] == true)?;
                Ok(json!({"lines": lines, "switched": switched}))
            }
            "can-switch" => {
                let desc = m.desc();
                let differ = scribbler_core::liveswap::differing(&m, None);
                let chips: Vec<Value> = desc["mcus"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .filter_map(|c| {
                        let name = c["name"].as_str()?;
                        Some(json!({"name": name, "differs": differ.iter().any(|d| d == name), "why_not": scribbler_core::liveswap::why_not(&m, c)}))
                    })
                    .collect();
                Ok(json!({"running": m.running(), "printing": m.running() && scribbler_core::liveswap::printing(&m), "chips": chips}))
            }
            // whether a print runs (the shared Restart Klipper asks first then: gui/klipperrestart.h)
            "printing" => Ok(json!({"printing": m.running() && scribbler_core::liveswap::printing(&m)})),
            o => anyhow::bail!("no such chips operation \"{o}\""),
        }
    })
}
