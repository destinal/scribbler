//! The logic analyzer for the window (core: capture): the Logic analyzer pane's controls and its
//! timeline. See include/scribbler.h.

use crate::{guarded, text};
use scribbler_core::capture;
use scribbler_core::machine::Machine;
use serde_json::Value;
use std::ffi::c_char;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

#[no_mangle]
pub unsafe extern "C" fn nvm_capture_json(id: *const c_char, args_json: *const c_char) -> *mut c_char {
    let (id, args) = (text(id), text(args_json));
    guarded(move || {
        let words: Vec<String> = match serde_json::from_str::<Value>(&args) {
            Ok(Value::Array(a)) => a.iter().map(|w| w.as_str().map(str::to_string).unwrap_or_else(|| w.to_string())).collect(),
            _ => args.split_whitespace().map(str::to_string).collect(),
        };
        let m = if id.is_empty() { None } else { Some(Machine::open(&id)?) };
        capture::cli(m.as_ref(), &words)
    })
}

/// The capture the timeline shows, loaded once (a capture does not change once written).
type Cached = Option<(PathBuf, Arc<capture::view::Loaded>)>;
static LOADED: Mutex<Cached> = Mutex::new(None);

#[no_mangle]
pub unsafe extern "C" fn nvm_capture_window_json(dir: *const c_char, from_ns: i64, to_ns: i64, buckets: u32) -> *mut c_char {
    let dir = PathBuf::from(text(dir));
    guarded(move || {
        let have = LOADED.lock().unwrap().as_ref().filter(|(d, _)| *d == dir).map(|(_, l)| l.clone());
        let l = match have {
            Some(l) => l,
            None => {
                let l = Arc::new(capture::view::load(&dir)?);
                *LOADED.lock().unwrap() = Some((dir.clone(), l.clone()));
                l
            }
        };
        let to = if to_ns <= from_ns { l.t_end } else { to_ns };
        Ok(capture::view::window(&l, from_ns, to, buckets, 4000))
    })
}
