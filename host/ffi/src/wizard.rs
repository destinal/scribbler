//! The first-run wizard (gui/wizard.h): this computer's checks (scribbler_core::doctor), a model's
//! firmware planned and fetched with progress (scribbler_core::fetch), and the cancel of a fetch.

use super::{guarded, text, LineCb};
use scribbler_core::{doctor, fetch, machine, making};
use serde_json::{json, Value};
use std::ffi::{c_char, c_void, CString};
use std::path::Path;

/// {"op": "check", "quick", "offline", "model", "graphics", "notifications"} -> the result (doctor::run);
/// {"op": "timing", "emulators", "table"} -> {"check", "timing_table"} ("table": `scribbler timing --emulators`
/// as the window ran it, read instead of measuring here); {"op": "kept"} -> {"result"} (or null);
/// {"op": "text", "result"} -> {"text"}.
///
/// # Safety
///
/// `op` is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_doctor_json(op: *const c_char) -> *mut c_char {
    let op = text(op);
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        match op["op"].as_str().unwrap_or("") {
            "check" => doctor::run(&doctor::Options {
                quick: op["quick"] != false,
                offline: op["offline"] == true,
                model: op["model"].as_str().filter(|m| !m.is_empty()).map(str::to_string),
                graphics: op["graphics"].as_str().map(str::to_string),
                notifications: op["notifications"].as_bool(),
            }),
            "timing" => Ok(doctor::run_timing(op["emulators"] != false, op["table"].as_str().map(str::to_string))),
            "kept" => Ok(json!({ "result": doctor::kept() })),
            "text" => Ok(json!({ "text": doctor::text_of(&op["result"]) })),
            o => anyhow::bail!("nvm_doctor_json: unknown op \"{o}\""),
        }
    })
}

/// A model's firmware. {"op": "plan", "online"} -> fetch::plan; {"op": "fetch"} -> {"files"}, its
/// lines and progress going to cb as JSON, one object a line: {"kind": "line", "text"} or
/// {"kind": "progress", "file", "done", "total", "rate", "left_s", "resumed_at", "end"};
/// {"op": "check_own", "path"} -> fetch::check_own.
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs. `cb`,
/// if not NULL, must be safe to call from any thread with `user` and a line (valid only during that
/// call) while this call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_fetch_json(model: *const c_char, op: *const c_char, cb: LineCb, user: *mut c_void) -> *mut c_char {
    let (model, op) = (text(model), text(op));
    let user = user as usize;
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let m = machine::model(&model).ok_or_else(|| anyhow::anyhow!("unknown model {model}"))?;
        let send = move |v: &Value| {
            if let (Some(cb), Ok(c)) = (cb, CString::new(v.to_string().replace('\0', ""))) {
                unsafe { cb(c.as_ptr(), user as *mut c_void) };
            }
        };
        match op["op"].as_str().unwrap_or("") {
            "plan" => fetch::plan(&m, op["online"] == true),
            "check_own" => fetch::check_own(&m, Path::new(op["path"].as_str().unwrap_or(""))),
            "fetch" => {
                fetch::reset_cancel();
                fetch::set_sink(Some(std::sync::Arc::new(send)));
                scribbler_core::firmware::on_progress(move |l| send(&json!({"kind": "line", "text": l})));
                let r = fetch::fetch_model(&m, &|l| send(&json!({"kind": "line", "text": l})));
                fetch::set_sink(None);
                let files = r?;
                Ok(json!({"files": files.iter().map(|p| p.display().to_string()).collect::<Vec<_>>()}))
            }
            o => anyhow::bail!("nvm_fetch_json: unknown op \"{o}\""),
        }
    })
}

/// {"op": "offers"} -> making::offers (the models with their recipes); {"op": "jobs"} -> {"jobs"}
/// (golden printers being made, making::jobs); {"op": "forget", "snapshot"} -> {} (a job that ended).
///
/// # Safety
///
/// `op` is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_wizard_json(op: *const c_char) -> *mut c_char {
    let op = text(op);
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        match op["op"].as_str().unwrap_or("") {
            "offers" => Ok(making::offers()),
            "jobs" => Ok(json!({ "jobs": making::jobs() })),
            "forget" => {
                making::forget(op["snapshot"].as_str().unwrap_or(""));
                Ok(json!({}))
            }
            o => anyhow::bail!("nvm_wizard_json: unknown op \"{o}\""),
        }
    })
}

/// Asks the running fetch, or the printer being made, to stop at its next safe point (the
/// download's `.part` is kept, and goes on at the next try).
#[no_mangle]
pub extern "C" fn nvm_cancel() {
    fetch::cancel();
}
