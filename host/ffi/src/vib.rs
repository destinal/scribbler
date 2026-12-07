//! The vibration recorder and the input-shaper comparison for the window (core: vib,
//! shaper_ab): the printer window's Vibration pane and the A/B dialog. See include/scribbler.h.

use crate::{guarded, text};
use scribbler_core::machine::Machine;
use scribbler_core::{shaper_ab, vib};
use serde_json::{json, Value};
use std::ffi::c_char;
use std::path::Path;

#[no_mangle]
pub unsafe extern "C" fn nvm_vib_json(id: *const c_char, args_json: *const c_char) -> *mut c_char {
    let (id, args) = (text(id), text(args_json));
    guarded(move || {
        let words: Vec<String> = match serde_json::from_str::<Value>(&args) {
            Ok(Value::Array(a)) => a.iter().map(|w| w.as_str().map(str::to_string).unwrap_or_else(|| w.to_string())).collect(),
            _ => args.split_whitespace().map(str::to_string).collect(),
        };
        if words.first().map(String::as_str) == Some("summary") && words.len() > 1 {
            // (a file of its own: no printer needed)
            let p = Path::new(&words[1]);
            let s = vib::summary(p)?;
            std::fs::write(p.with_extension("json"), serde_json::to_vec_pretty(&s)?)?;
            return Ok(
                json!({"path": p, "summary": p.with_extension("json"), "run": s["run"], "sensors": s["sensors"], "moves": s["moves"]}),
            );
        }
        vib::cli(&Machine::open(&id)?, &words)
    })
}

#[no_mangle]
pub unsafe extern "C" fn nvm_vib_rows_json(path: *const c_char, offset: u64, max: u32) -> *mut c_char {
    let path = text(path);
    guarded(move || vib::rows_json(Path::new(&path), offset, max.max(1) as usize))
}

#[no_mangle]
pub unsafe extern "C" fn nvm_shaper_ab_json(what: *const c_char) -> *mut c_char {
    let what = text(what);
    guarded(move || match what.as_str() {
        "leftovers" => Ok(json!({"leftovers": shaper_ab::leftovers(), "running": shaper_ab::running()})),
        "delete-leftovers" => Ok(json!({"deleted": shaper_ab::delete_leftovers(&mut |_| {})?})),
        "default-out" => Ok(json!({"out": shaper_ab::default_out()})),
        other => anyhow::bail!("shaper-ab: leftovers, delete-leftovers or default-out, not \"{other}\""),
    })
}
