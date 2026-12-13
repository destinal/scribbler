//! C interface to scribbler-core for the Qt front end: see include/scribbler.h.

use scribbler_core::machine::{self, Machine};
use scribbler_core::{motion, paths, rfb};
use serde_json::{json, Value};
use std::ffi::{c_char, c_int, c_void, CStr, CString};
use std::path::Path;

mod attach;
mod capture;
mod chipflash;
mod chipsview;
mod crash;
mod faults;
mod files;
mod hw;
mod hwdraft;
mod plastic;
mod report;
mod sound;
mod term;
mod tweaks;
mod usb;
mod vib;
mod wizard;

fn out(v: Value) -> *mut c_char {
    CString::new(v.to_string().replace('\0', "")).unwrap_or_default().into_raw()
}

fn answer(r: anyhow::Result<Value>) -> *mut c_char {
    out(match r {
        Ok(mut v) => {
            if !v.is_object() {
                v = json!({ "value": v });
            }
            v["ok"] = json!(true);
            v
        }
        Err(e) => json!({"ok": false, "error": format!("{e:#}")}),
    })
}

/// Runs the work; a panic in it becomes an error instead of taking the window down.
fn guarded(f: impl FnOnce() -> anyhow::Result<Value> + std::panic::UnwindSafe) -> *mut c_char {
    answer(std::panic::catch_unwind(f).unwrap_or_else(|_| Err(anyhow::anyhow!("internal error (a bug in scribbler)"))))
}

unsafe fn text(p: *const c_char) -> String {
    if p.is_null() {
        String::new()
    } else {
        CStr::from_ptr(p).to_string_lossy().to_string()
    }
}

/// # Safety
///
/// `s` is NULL or a string returned by this library that has not been freed before.
#[no_mangle]
pub unsafe extern "C" fn nvm_string_free(s: *mut c_char) {
    if !s.is_null() {
        drop(CString::from_raw(s));
    }
}

#[no_mangle]
pub extern "C" fn nvm_about_json() -> *mut c_char {
    guarded(|| Ok(json!({"work": paths::work().display().to_string(), "version": env!("CARGO_PKG_VERSION")})))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_set_web_ui_json(first: *const c_char) -> *mut c_char {
    let first = text(first);
    guarded(move || {
        scribbler_core::services::set_web_first(&first)?;
        Ok(json!({ "order": scribbler_core::services::web_order() }))
    })
}

#[no_mangle]
pub extern "C" fn nvm_models_json() -> *mut c_char {
    guarded(|| {
        let images: Vec<String> = machine::images().iter().map(|p| p.display().to_string()).collect();
        Ok(json!({"models": machine::models_listed(), "images": images, "firmware_dir": paths::firmware_dirs()[0].display().to_string()}))
    })
}

/// What a generic printer's printer.cfg and firmware files are, while the New printer dialog has them
/// chosen (`generic::read`; nothing is copied): options_json as `create` takes them, {"fw.NAME": FILE}.
///
/// # Safety
///
/// Each argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_generic_read_json(cfg: *const c_char, options: *const c_char) -> *mut c_char {
    let (cfg, options) = (text(cfg), text(options));
    guarded(move || {
        let options: Value = if options.trim().is_empty() { json!({}) } else { serde_json::from_str(&options)? };
        Ok(scribbler_core::generic::read(Path::new(&cfg), &options))
    })
}

#[no_mangle]
pub extern "C" fn nvm_machines_json() -> *mut c_char {
    guarded(|| Ok(json!({"machines": machine::list().iter().map(Machine::summary).collect::<Vec<_>>()})))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_status_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Ok(Machine::open(&id)?.status()))
}

pub type LineCb = Option<unsafe extern "C" fn(*const c_char, *mut c_void)>;

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
/// `cb`, if not NULL, must be safe to call from any thread with `user` and a line (valid only during
/// that call) while this call runs, and after it: it stays the receiver of the firmware's progress
/// lines until another `nvm_create_json` or `nvm_create_with_json` replaces it.
#[no_mangle]
pub unsafe extern "C" fn nvm_create_json(
    name: *const c_char,
    model: *const c_char,
    source: *const c_char,
    cb: LineCb,
    user: *mut c_void,
) -> *mut c_char {
    let (name, model, source) = (text(name), text(model), text(source));
    let user = user as usize;
    guarded(move || {
        let say = move |line: &str| {
            if let (Some(cb), Ok(c)) = (cb, CString::new(line.replace('\0', ""))) {
                unsafe { cb(c.as_ptr(), user as *mut c_void) };
            }
        };
        // nocry's own progress (writing the image) goes the same way
        let say2 = say;
        nocry_core_events(move |l| say2(l));
        let id = machine::create(&name, &model, (!source.is_empty()).then(|| Path::new(&source)), &say)?;
        // a model with a hardware template: the printer on its own hardware.json, its chips simulated where proven
        scribbler_core::hw::netlist::adopt::at_create(&mut Machine::open(&id)?, None, &say)?;
        Ok(json!({ "id": id }))
    })
}

/// The same with what is chosen when a printer is made (`machine::create_with`): a JSON object,
/// {"boot": "nocryboot"}; empty or "{}" for none.
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
/// `cb`, if not NULL, must be safe to call from any thread with `user` and a line (valid only during
/// that call) while this call runs, and after it: it stays the receiver of the firmware's progress
/// lines until another `nvm_create_json` or `nvm_create_with_json` replaces it.
#[no_mangle]
pub unsafe extern "C" fn nvm_create_with_json(
    name: *const c_char,
    model: *const c_char,
    source: *const c_char,
    options: *const c_char,
    cb: LineCb,
    user: *mut c_void,
) -> *mut c_char {
    let (name, model, source, options) = (text(name), text(model), text(source), text(options));
    let user = user as usize;
    guarded(move || {
        let say = move |line: &str| {
            if let (Some(cb), Ok(c)) = (cb, CString::new(line.replace('\0', ""))) {
                unsafe { cb(c.as_ptr(), user as *mut c_void) };
            }
        };
        let say2 = say;
        nocry_core_events(move |l| say2(l));
        // (the window's Cancel: nvm_cancel; one from before is forgotten)
        scribbler_core::fetch::reset_cancel();
        let mut options: serde_json::Value =
            if options.trim().is_empty() { serde_json::Value::Null } else { serde_json::from_str(&options)? };
        // "run": how the controller chips run (simulated|emulated|mixed) - not one of create_with's options
        let run = options.as_object_mut().and_then(|o| o.remove("run")).and_then(|r| r.as_str().map(str::to_string));
        let id = machine::create_with(&name, &model, (!source.is_empty()).then(|| Path::new(&source)), &options, &say)?;
        // a model with a hardware template: the printer on its own hardware.json, its chips as chosen (not chosen: simulated where proven)
        scribbler_core::hw::netlist::adopt::at_create(&mut Machine::open(&id)?, run.as_deref(), &say)?;
        Ok(json!({ "id": id }))
    })
}

/// The snapshots there are (`snapshot::list`: each one's snapshot.json), for "a printer from a snapshot".
#[no_mangle]
pub extern "C" fn nvm_snapshots_json() -> *mut c_char {
    guarded(|| Ok(json!({"snapshots": scribbler_core::snapshot::list()})))
}

/// A new printer from a snapshot (`snapshot::create_from`; the command line's create NAME from=SNAPSHOT),
/// a copy of a printer that is off (`snapshot::duplicate`), a snapshot taken of a printer that is
/// off (`snapshot::take`). what: "from" (of: the snapshot), "copy" (of: the printer's id),
/// "take" (of: the printer's id; name: the snapshot's; note: what it is). Lines go to cb.
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
/// `cb`, if not NULL, must be safe to call from any thread with `user` and a line (valid only during
/// that call) while this call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_snapshot_do_json(
    what: *const c_char,
    of: *const c_char,
    name: *const c_char,
    note: *const c_char,
    cb: LineCb,
    user: *mut c_void,
) -> *mut c_char {
    let (what, of, name, note) = (text(what), text(of), text(name), text(note));
    let user = user as usize;
    guarded(move || {
        let say = move |line: &str| {
            if let (Some(cb), Ok(c)) = (cb, CString::new(line.replace('\0', ""))) {
                unsafe { cb(c.as_ptr(), user as *mut c_void) };
            }
        };
        use scribbler_core::snapshot;
        match what.as_str() {
            "from" => Ok(json!({ "id": snapshot::create_from(&name, &of, &Value::Null, &say)? })),
            "copy" => Ok(json!({ "id": snapshot::duplicate(&Machine::open(&of)?, &name, &say)? })),
            "take" => {
                let t = snapshot::Taking { note: (!note.trim().is_empty()).then(|| note.clone()), ..Default::default() };
                Ok(json!({ "snapshot": snapshot::take(&Machine::open(&of)?, &name, &t, &say)? }))
            }
            _ => Err(anyhow::anyhow!("no such thing to do with a snapshot: {what}")),
        }
    })
}

/// What a firmware update file given for a model is (`machine::update_file_info`), for a dialog
/// before it makes a printer from the file or installs it: "warning" is the line to show when
/// the file is not the maker's own build (absent for the maker's) - the same line
/// `nvm_create_with_json` and `nvm_install_update_json` pass to their callback.
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_update_file_json(model: *const c_char, file: *const c_char) -> *mut c_char {
    let (model, file) = (text(model), text(file));
    guarded(move || machine::update_file_info(&model, Path::new(&file)))
}

/// Installs a firmware update file on a switched-off printer, keeping the printer's own data
/// (`machine::install_update`; the command line's install-update). Lines go to cb.
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
/// `cb`, if not NULL, must be safe to call from any thread with `user` and a line (valid only during
/// that call) while this call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_install_update_json(id: *const c_char, file: *const c_char, cb: LineCb, user: *mut c_void) -> *mut c_char {
    let (id, file) = (text(id), text(file));
    let user = user as usize;
    guarded(move || {
        let say = move |line: &str| {
            if let (Some(cb), Ok(c)) = (cb, CString::new(line.replace('\0', ""))) {
                unsafe { cb(c.as_ptr(), user as *mut c_void) };
            }
        };
        let mut m = Machine::open(&id)?;
        machine::install_update(&mut m, Path::new(&file), &say)?;
        Ok(
            json!({ "firmware": m.meta["firmware"], "firmware_version": m.meta["firmware_version"], "firmware_says": m.meta["firmware_says"] }),
        )
    })
}

fn nocry_core_events(say: impl Fn(&str) + Send + Sync + 'static) {
    scribbler_core::firmware::on_progress(say);
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_start_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || {
        // tied to this program only where its user asked for it (nvm_tie_starts): a crash or kill of
        // it then switches the printer off (nvm_keep_running unties); else it runs on by itself
        let mut m = Machine::open(&id)?;
        let note = if TIE_STARTS.load(std::sync::atomic::Ordering::SeqCst) {
            let (note, tie) = m.start_tied()?;
            if let Some(tie) = tie {
                TIES.lock().unwrap().insert(id.clone(), tie);
            }
            note
        } else {
            m.start()?
        };
        Ok(match note {
            Some(n) => json!({ "note": n }),
            None => json!({}),
        })
    })
}

static TIES: std::sync::Mutex<std::collections::BTreeMap<String, machine::Tie>> = std::sync::Mutex::new(std::collections::BTreeMap::new());

static TIE_STARTS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// Lets every printer this program started run on without it. To be called before the program
/// ends in an orderly way, whatever the reason: only a crash or a kill should switch printers off.
#[no_mangle]
pub extern "C" fn nvm_keep_running() {
    for (_, tie) in std::mem::take(&mut *TIES.lock().unwrap()) {
        tie.keep();
    }
}

/// Whether printers started from now on are tied to this program (on: its user asked that they
/// be stopped when it quits). Off unties the ones tied so far.
#[no_mangle]
pub extern "C" fn nvm_tie_starts(on: c_int) {
    TIE_STARTS.store(on != 0, std::sync::atomic::Ordering::SeqCst);
    if on == 0 {
        nvm_keep_running();
    }
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_stop_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Machine::open(&id)?.stop().map(|_| json!({})))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_pause_json(id: *const c_char, on: c_int) -> *mut c_char {
    let id = text(id);
    guarded(move || Machine::open(&id)?.pause(on != 0).map(|_| json!({})))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_delete_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Machine::open(&id)?.delete().map(|_| json!({})))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_control_json(id: *const c_char, words: *const c_char) -> *mut c_char {
    let (id, words) = (text(id), text(words));
    guarded(move || Machine::open(&id)?.control(&words).map(|_| json!({})))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_hardware_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Ok(Machine::open(&id)?.hardware()))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_mods_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Ok(Machine::open(&id)?.mods()))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_set_mod_json(id: *const c_char, m: *const c_char, install: c_int, values: *const c_char) -> *mut c_char {
    let (id, m, values) = (text(id), text(m), text(values));
    guarded(move || {
        let values = serde_json::from_str(&values).unwrap_or(json!({}));
        let mut mach = Machine::open(&id)?;
        mach.set_mod(&m, install != 0, values)?;
        Ok(json!({ "running": mach.running() }))
    })
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_set_settings_json(id: *const c_char, settings: *const c_char) -> *mut c_char {
    let (id, settings) = (text(id), text(settings));
    guarded(move || {
        let v: Value = serde_json::from_str(&settings)?;
        Machine::open(&id)?.set_settings(&v).map(|_| json!({}))
    })
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_disk_copy_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || {
        let mut m = Machine::open(&id)?;
        let lines = std::sync::Mutex::new(Vec::<String>::new());
        let path =
            scribbler_core::diskimage::copy_into_folder(&mut m, &|l| lines.lock().unwrap_or_else(|e| e.into_inner()).push(l.to_string()))?;
        Ok(json!({ "path": path, "said": lines.into_inner().unwrap_or_default() }))
    })
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_logs_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Ok(json!({ "logs": Machine::open(&id)?.logs() })))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_log_json(id: *const c_char, which: *const c_char, lines: c_int) -> *mut c_char {
    let (id, which) = (text(id), text(which));
    guarded(move || Ok(json!({ "text": Machine::open(&id)?.log(&which, lines.max(1) as usize) })))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_files_json(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || Ok(json!({ "files": Machine::open(&id)?.files() })))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_upload_json(id: *const c_char, path: *const c_char) -> *mut c_char {
    let (id, path) = (text(id), text(path));
    guarded(move || Ok(json!({ "name": Machine::open(&id)?.upload(Path::new(&path))? })))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_lan_json(id: *const c_char, action: *const c_char, arg: *const c_char) -> *mut c_char {
    let (id, action, arg) = (text(id), text(action), text(arg));
    guarded(move || Machine::open(&id)?.lan(&action, &arg))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_gcode_json(id: *const c_char, script: *const c_char) -> *mut c_char {
    let (id, script) = (text(id), text(script));
    guarded(move || Machine::open(&id)?.gcode(&script))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_gcode_messages_json(id: *const c_char, since: f64) -> *mut c_char {
    let id = text(id);
    guarded(move || Machine::open(&id)?.gcode_messages(since))
}

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_klipper_messages_json(id: *const c_char, since: f64) -> *mut c_char {
    let id = text(id);
    guarded(move || scribbler_core::tools::klipper_messages(&Machine::open(&id)?, since))
}

// ---- the screen

#[allow(non_camel_case_types)]
pub struct nvm_screen(rfb::Screen);

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_open(id: *const c_char) -> *mut nvm_screen {
    let id = text(id);
    Box::into_raw(Box::new(nvm_screen(rfb::Screen::open(move || Machine::open(&id).ok()?.endpoints().find("vnc")))))
}

/// Another of the printer's screens than its own ("vnc"): the endpoint of that name (status
/// "touch_screen" names the SV08's HDMI touch screen beside its knob LCD).
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_open_at(id: *const c_char, endpoint: *const c_char) -> *mut nvm_screen {
    let (id, endpoint) = (text(id), text(endpoint));
    Box::into_raw(Box::new(nvm_screen(rfb::Screen::open(move || Machine::open(&id).ok()?.endpoints().find(&endpoint)))))
}

/// # Safety
///
/// `s` is NULL or a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been
/// closed before; it must not be used after this call.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_close(s: *mut nvm_screen) {
    if !s.is_null() {
        let s = Box::from_raw(s);
        s.0.close();
    }
}

/// # Safety
///
/// `s` is a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been closed.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_generation(s: *const nvm_screen) -> u64 {
    (*s).0.generation()
}

/// # Safety
///
/// `s` is a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been closed.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_connected(s: *const nvm_screen) -> c_int {
    (*s).0.connected() as c_int
}

/// # Safety
///
/// `s` is a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been closed.
/// `width` and `height` point to writable ints.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_size(s: *const nvm_screen, width: *mut c_int, height: *mut c_int) {
    let (w, h) = (*s).0.size();
    *width = w as c_int;
    *height = h as c_int;
}

/// # Safety
///
/// `s` is a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been closed.
/// `to` points to `cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_copy(s: *const nvm_screen, to: *mut u8, cap: u64) -> c_int {
    (*s).0.copy(std::slice::from_raw_parts_mut(to, cap as usize)) as c_int
}

/// # Safety
///
/// `s` is a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been closed.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_pointer(s: *const nvm_screen, x: c_int, y: c_int, down: c_int) {
    (*s).0.pointer(x, y, down != 0);
}

/// # Safety
///
/// `s` is a handle from `nvm_screen_open` or `nvm_screen_open_at` that has not been closed.
#[no_mangle]
pub unsafe extern "C" fn nvm_screen_wheel(s: *const nvm_screen, x: c_int, y: c_int, steps: c_int) {
    (*s).0.wheel(x, y, steps);
}

// ---- the motion

#[allow(non_camel_case_types)]
pub struct nvm_motion(motion::Model);

/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_open(id: *const c_char) -> *mut nvm_motion {
    let path = Machine::open(&text(id)).map(|m| m.run_dir().join("motion.log")).unwrap_or_default();
    Box::into_raw(Box::new(nvm_motion(motion::Model::new(path))))
}

/// # Safety
///
/// `m` is NULL or a handle from `nvm_motion_open` that has not been closed before; it must
/// not be used after this call.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_close(m: *mut nvm_motion) {
    if !m.is_null() {
        drop(Box::from_raw(m));
    }
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// Each other pointer is NULL or points to writable memory: one value for `epoch`,
/// `strands` and `used`, 7 doubles for `pos`, 7 floats for `tail`.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_poll(
    m: *mut nvm_motion,
    epoch: *mut u32,
    strands: *mut u64,
    pos: *mut f64,
    used: *mut f64,
    tail: *mut f32,
) -> c_int {
    let m = &mut (*m).0;
    m.poll();
    if !epoch.is_null() {
        *epoch = m.epoch;
    }
    if !strands.is_null() {
        *strands = m.strands.len() as u64;
    }
    if !pos.is_null() {
        let p = m.pos.unwrap_or([-1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]);
        std::ptr::copy_nonoverlapping(p.as_ptr(), pos, 7);
    }
    if !used.is_null() {
        *used = m.used;
    }
    match (m.run, tail.is_null()) {
        (Some(r), false) => {
            std::ptr::copy_nonoverlapping(r.as_ptr(), tail, 7);
            1
        }
        (Some(_), true) => 1,
        _ => 0,
    }
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// `to` has room for `count` * 7 floats.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_strands(m: *const nvm_motion, from: u64, count: u64, to: *mut f32) -> u64 {
    let s = &(*m).0.strands;
    let from = (from as usize).min(s.len());
    let n = (count as usize).min(s.len() - from);
    std::ptr::copy_nonoverlapping(s[from..].as_ptr() as *const f32, to, n * 7);
    n as u64
}

/// "Clear the bed" for the whole printer (bedclear.rs): each motion handle, and each simulated
/// plastic's, of every window and webcam takes it in at its next poll.
///
/// # Safety
///
/// `id` is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_bed_clear(id: *const c_char) -> *mut c_char {
    let id = text(id);
    guarded(move || scribbler_core::bedclear::clear(&Machine::open(&id)?))
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// `to` has room for `count` words.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_feeds(m: *const nvm_motion, from: u64, count: u64, to: *mut u32) -> u64 {
    let f = &(*m).0.feeds;
    let from = (from as usize).min(f.len());
    let n = (count as usize).min(f.len() - from);
    std::ptr::copy_nonoverlapping(f[from..].as_ptr(), to, n);
    n as u64
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_feed_now(m: *const nvm_motion) -> u32 {
    (*m).0.feed
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// `carried` and `dock` are each NULL or point to a writable int.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_head(m: *const nvm_motion, carried: *mut c_int, dock: *mut c_int) -> c_int {
    match (*m).0.head {
        Some((c, d)) => {
            if !carried.is_null() {
                *carried = c;
            }
            if !dock.is_null() {
                *dock = d;
            }
            1
        }
        None => 0,
    }
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// `to` points to 3 writable doubles.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_nozzle_offset(m: *const nvm_motion, to: *mut f64) {
    std::ptr::copy_nonoverlapping((*m).0.nozzle_off.as_ptr(), to, 3);
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_purge_count(m: *const nvm_motion) -> u64 {
    (*m).0.purges.len() as u64
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// `to` has room for `count` * 4 floats; `feeds` is NULL or has room for `count` words.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_purges(m: *const nvm_motion, from: u64, count: u64, to: *mut f32, feeds: *mut u32) -> u64 {
    let (p, f) = (&(*m).0.purges, &(*m).0.purge_feeds);
    let from = (from as usize).min(p.len());
    let n = (count as usize).min(p.len() - from);
    std::ptr::copy_nonoverlapping(p[from..].as_ptr() as *const f32, to, n * 4);
    if !feeds.is_null() {
        std::ptr::copy_nonoverlapping(f[from..].as_ptr(), feeds, n);
    }
    n as u64
}

/// # Safety
///
/// `m` is a handle from `nvm_motion_open` that has not been closed, and no other thread uses it
/// during the call.
/// `to` is NULL or has room for 4 floats.
#[no_mangle]
pub unsafe extern "C" fn nvm_motion_purge_now(m: *const nvm_motion, to: *mut f32) -> c_int {
    match (*m).0.purge_now() {
        Some(p) => {
            if !to.is_null() {
                std::ptr::copy_nonoverlapping(p.as_ptr(), to, 4);
            }
            1
        }
        None => 0,
    }
}
