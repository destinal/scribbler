//! The printer report, for the window's Export printer report (scribbler_core::report): the
//! preview, one file as it will be saved, the zip written. Nothing is written until "write".

use super::{guarded, text};
use scribbler_core::machine::Machine;
use scribbler_core::report;
use serde_json::Value;
use std::ffi::c_char;

/// {"op": "preview", "groups", "refresh", "client"} | {"op": "file", "name"} | {"op": "write", "to"} (crashvis FORMAT.md).
#[no_mangle]
pub unsafe extern "C" fn nvm_report_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        report::op(&Machine::open(&id)?, &op)
    })
}
