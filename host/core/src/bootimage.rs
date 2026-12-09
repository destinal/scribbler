//! The boot image: a system of the user's own, started in place of the one on the printer's disk,
//! with the disk attached as usual (`set ID boot_image=FILE|off`, the same setting as `kernel=`;
//! machine.rs keeps it, runner.rs gives it to the board's emulator). The K1 family and the Nebula
//! Pad's printers (the Ingenic X2000E boards).
//!
//! What the launcher is shown: status's "boot_image" where the board can start one, and the
//! summary's "boot_image" (the list's row) where one is set or this run started from one.

use crate::machine::{Machine, OWN_KERNEL, OWN_KERNEL_FILE};
use serde_json::{json, Value};
use std::path::Path;

/// The setting's name in the launcher and the help: the same as `kernel`.
pub const ALIAS: &str = "boot_image";

/// In the run's folder: the name of the boot image this run started from (none: its own system).
pub const RUN_FILE: &str = "boot-image";

/// Whether a board (its "machine" in boards.json) can start a boot image of the user's own.
pub fn supports(machine: &str) -> bool {
    matches!(machine, "k1" | "nebula")
}

/// A settings update with `boot_image` said as `kernel` (the two are one setting).
pub fn alias(update: &Value) -> Value {
    match update.as_object() {
        Some(o) if o.contains_key(ALIAS) => {
            Value::Object(o.iter().map(|(k, v)| (if k == ALIAS { OWN_KERNEL.to_string() } else { k.clone() }, v.clone())).collect())
        }
        _ => update.clone(),
    }
}

/// The boot image the next start uses: the setting's file name, where its copy is in the printer's folder.
pub fn chosen(m: &Machine) -> Option<String> {
    m.meta["settings"][OWN_KERNEL].as_str().filter(|_| m.dir.join(OWN_KERNEL_FILE).is_file()).map(str::to_string)
}

/// The boot image this run started from (written by the run: `record_start`).
fn started_from(run: &Path) -> Option<String> {
    std::fs::read_to_string(run.join(RUN_FILE)).ok().map(|t| t.trim().to_string()).filter(|t| !t.is_empty())
}

/// Written by the run as it starts the board's emulator: the boot image it starts, or nothing.
pub fn record_start(m: &Machine, run: &Path) {
    let file = run.join(RUN_FILE);
    match chosen(m) {
        Some(name) => {
            if let Err(e) = std::fs::write(&file, name) {
                eprintln!("the boot image's name was not noted for the launcher: {e}");
            }
        }
        None => {
            let _ = std::fs::remove_file(file);
        }
    }
}

/// status's "boot_image": {"file": the next start's (null: its own system), "now": this run's
/// (running only), "pending": the next start differs from this run}.
pub fn describe(file: Option<String>, running: bool, now: Option<String>) -> Value {
    let now = if running { now } else { None };
    json!({"file": file, "now": now, "pending": running && now != file})
}

/// status's "boot_image", where the board can start one.
pub fn status(m: &Machine, running: bool) -> Option<Value> {
    let b = m.board().ok()?;
    supports(b.machine()).then(|| describe(chosen(m), running, started_from(&m.run_dir())))
}

/// The summary's "boot_image" (the launcher's list): the boot image it runs from, or will start
/// from when it is off; absent for its own system.
pub fn add_to_summary(v: &mut Value, m: &Machine, running: bool) {
    let name = if running { started_from(&m.run_dir()) } else { chosen(m) };
    if let Some(n) = name {
        v["boot_image"] = json!(n);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn boot_image_is_another_name_for_kernel() {
        let u = alias(&json!({"boot_image": "a.uImage", "name": "x"}));
        assert_eq!(u, json!({"kernel": "a.uImage", "name": "x"}));
        assert_eq!(alias(&json!({"kernel": "off"})), json!({"kernel": "off"}));
        assert_eq!(alias(&json!({"boot_image": "off"})), json!({"kernel": "off"}));
    }

    #[test]
    fn only_the_x2000e_boards_start_a_boot_image() {
        assert!(supports("k1") && supports("nebula"));
        assert!(!supports("t113") && !supports("u1") && !supports(""));
    }

    #[test]
    fn the_status_says_what_starts_next_and_what_runs_now() {
        let r = |f: Option<&str>, run: bool, now: Option<&str>| describe(f.map(str::to_string), run, now.map(str::to_string));
        assert_eq!(r(None, false, None), json!({"file": null, "now": null, "pending": false}));
        assert_eq!(
            r(Some("a.uImage"), false, Some("old")),
            json!({"file": "a.uImage", "now": null, "pending": false}),
            "off: no run to speak of"
        );
        assert_eq!(r(Some("a.uImage"), true, Some("a.uImage")), json!({"file": "a.uImage", "now": "a.uImage", "pending": false}));
        assert_eq!(
            r(None, true, Some("a.uImage")),
            json!({"file": null, "now": "a.uImage", "pending": true}),
            "own system from the next start"
        );
        assert_eq!(r(Some("a.uImage"), true, None), json!({"file": "a.uImage", "now": null, "pending": true}));
    }
}
