//! The simulated plastic for the window (core: plastic): the recorder's commands, and the model
//! (plastic.bin) read as it grows. See include/scribbler.h.

use crate::{guarded, text};
use scribbler_core::machine::Machine;
use scribbler_core::plastic::{self, Reader};
use serde_json::Value;
use std::ffi::{c_char, c_int};
use std::path::PathBuf;

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_json(id: *const c_char, args_json: *const c_char) -> *mut c_char {
    let (id, args) = (text(id), text(args_json));
    guarded(move || {
        let words: Vec<String> = match serde_json::from_str::<Value>(&args) {
            Ok(Value::Array(a)) => a.iter().map(|w| w.as_str().map(str::to_string).unwrap_or_else(|| w.to_string())).collect(),
            _ => args.split_whitespace().map(str::to_string).collect(),
        };
        let m = Machine::open(&id).ok();
        plastic::cli(m.as_ref(), &words)
    })
}

#[allow(non_camel_case_types)]
pub struct nvm_plastic {
    id: String,
    raw: Option<PathBuf>,
    reader: Option<Reader>,
    /// counts the recordings read: one more each time the printer's last recording is another
    epoch: u32,
    /// the recording read was taken off the bed ("Clear the bed": bedclear.rs)
    cleared: bool,
}

/// # Safety
///
/// `id` is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_open(id: *const c_char) -> *mut nvm_plastic {
    Box::into_raw(Box::new(nvm_plastic { id: text(id), raw: None, reader: None, epoch: 0, cleared: false }))
}

/// # Safety
///
/// `p` is NULL or a handle from `nvm_plastic_open` that has not been closed before; it must not be used after this call.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_close(p: *mut nvm_plastic) {
    if !p.is_null() {
        drop(Box::from_raw(p));
    }
}

/// # Safety
///
/// `p` is a handle from `nvm_plastic_open` that has not been closed, and no other thread uses it during the call.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_poll(p: *mut nvm_plastic) -> i64 {
    let p = &mut *p;
    let m = Machine::open(&p.id).ok();
    let raw = m.as_ref().and_then(plastic::last);
    p.cleared = raw.is_some() && m.as_ref().and_then(scribbler_core::bedclear::plastic_cleared) == raw;
    if raw != p.raw {
        p.reader = raw.as_ref().map(|r| Reader::new(&plastic::bin_path(r)));
        p.raw = raw;
        p.epoch = p.epoch.wrapping_add(1);
    }
    match p.reader.as_mut() {
        Some(r) => {
            let _ = r.poll();
            r.verts.len() as i64
        }
        None => -1,
    }
}

/// # Safety
///
/// `p` is a handle from `nvm_plastic_open` that has not been closed, and no other thread uses it during the call;
/// `to` points to writable memory for 12 floats a vertex, `count` vertices.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_vertices(p: *const nvm_plastic, from: u64, count: u64, to: *mut f32) -> u64 {
    let Some(r) = (*p).reader.as_ref() else { return 0 };
    let (from, n) = (from as usize, (count as usize).min(r.verts.len().saturating_sub(from as usize)));
    let out = std::slice::from_raw_parts_mut(to, n * 12);
    for (i, v) in r.verts[from..from + n].iter().enumerate() {
        out[i * 12..i * 12 + 12].copy_from_slice(&[
            v.ms as f32,
            v.x,
            v.y,
            v.z,
            v.en_um,
            v.et_um,
            v.nang,
            v.w,
            v.h,
            v.level as f32,
            v.flags as f32,
            v.outward_um(),
        ]);
    }
    n as u64
}

/// # Safety
///
/// `p` is a handle from `nvm_plastic_open` that has not been closed, and no other thread uses it during the call.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_epoch(p: *const nvm_plastic) -> u32 {
    (*p).epoch
}

/// # Safety
///
/// `p` is a handle from `nvm_plastic_open` that has not been closed, and no other thread uses it during the call.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_cleared(p: *const nvm_plastic) -> c_int {
    c_int::from((*p).cleared)
}

/// # Safety
///
/// `p` is a handle from `nvm_plastic_open` that has not been closed, and no other thread uses it during the call.
#[no_mangle]
pub unsafe extern "C" fn nvm_plastic_wall_json(p: *const nvm_plastic) -> *mut c_char {
    let verts = (*p).reader.as_ref().map(|r| r.verts.clone()).unwrap_or_default();
    guarded(move || Ok(plastic::wall_json(&plastic::layers_of(&verts))))
}
