//! What a machine needs of the format when part of it is **not known to the library**: the draft that
//! `scribbler hw import` makes of a printer.cfg whose board no library board fits (`draft`).
//!
//! Three small things, each read by `super::read` through a hook here:
//!
//! - **A board that is only a chip.** The library has one board for each chip family, `generic/chip-FAMILY`:
//!   a chip called `mcu`, a `HOST` line, no connectors and nothing soldered on. Parts on it are written on raw
//!   pins (`board.mcu.PA8`). The chip's name in the configuration is the file's to say (`"chips": {"mcu":
//!   {"name": "EBBCan"}}`), and may have capitals as Klipper's names do (`is_chip_name`).
//! - **A motor on raw pins.** A motor plugs into a board's motor socket, whose driver the board's definition
//!   knows. On a board that is only a chip there is no socket, so the part says the driver's lines itself:
//!   `"on": {"step": "main.mcu.PB13", "dir": "main.mcu.PB12", "en": "main.mcu.PB14", "uart": "main.mcu.PC11",
//!   "diag": "main.mcu.PC0"}` and which driver chip it is, `"driver": "driver/tmc2209"` (left out: a driver
//!   without a bus, `driver/standalone`). `step` and `dir` are needed; `en`, `uart`, `uart_tx`, `diag` and `cs`
//!   are written where the machine has them (`raw_motor`).
//! - **A line to the host whose socket is not known.** `{"join": ["host", "main.HOST"], "device":
//!   "/dev/serial/by-id/usb-Klipper_..."}`: one end is the host board as a whole, and the net itself says the
//!   device the line ends on (`host_line`).

use super::{Defs, Driver, Pin, Reading};
use indexmap::IndexMap;
use serde_json::{json, Map, Value};
use std::path::{Path, PathBuf};

/// The library's board that is only a chip of this family.
pub fn chip_board(family: &str) -> String {
    format!("generic/chip-{family}")
}

/// Is this board one that is only a chip (`chip_board`)?
pub fn is_chip_board(is: &str) -> bool {
    is.starts_with("generic/chip-")
}

/// A chip's name as the firmware's configuration may write it ([mcu EBBCan]): letters, digits and _.
pub fn is_chip_name(s: &str) -> bool {
    !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
}

/// The lines a motor on raw pins may name.
pub const MOTOR_LINES: &[&str] = &["step", "dir", "en", "uart", "uart_tx", "diag", "cs"];

/// The driver of a motor on raw pins where the part names none.
pub const NO_BUS_DRIVER: &str = "driver/standalone";

/// A motor written on raw pins (`"on": {"step": ..., "dir": ...}`, `"driver": "driver/tmc2209"`): its lines and
/// its driver, as a motor in a board's socket has them. None: something was wrong, and said.
pub(super) fn raw_motor(r: &mut Reading, defs: &Defs, id: &str, p: &Value) -> Option<(IndexMap<String, Pin>, Driver)> {
    let on_path = format!("parts.{id}.on");
    let mut signals: IndexMap<String, Pin> = IndexMap::new();
    let mut ok = true;
    for (signal, target) in p["on"].as_object().into_iter().flatten() {
        let spath = format!("{on_path}.{signal}");
        if !MOTOR_LINES.contains(&signal.as_str()) {
            r.error(&spath, format!("a motor on raw pins has no line \"{signal}\" (it has: {})", MOTOR_LINES.join(", ")));
            ok = false;
            continue;
        }
        let Some(text) = target.as_str() else {
            r.error(&spath, "a pin is written as a text: \"main.mcu.PA8\"".into());
            ok = false;
            continue;
        };
        let before = r.issues.len();
        match r.raw_pin(&spath, text) {
            Some(pin) => {
                signals.insert(signal.clone(), pin);
            }
            None => {
                if r.issues.len() == before {
                    r.error(&spath, format!("\"{text}\" is not a raw pin (board.chip.PIN, such as main.mcu.PA8)"));
                }
                ok = false;
            }
        }
    }
    for needed in ["step", "dir"] {
        if ok && !signals.contains_key(needed) {
            r.error(&on_path, format!("a motor on raw pins needs its driver's \"{needed}\" line"));
            ok = false;
        }
    }
    let dpath = format!("parts.{id}.driver");
    // "driver/tmc2209", or with the driver's own parameters {"is": "driver/tmc2209", "set": {"address": 2}}
    let with_set =
        p["driver"].as_object().filter(|o| o.get("is").is_some_and(Value::is_string) && o.keys().all(|k| k == "is" || k == "set"));
    let dis = match (&p["driver"], with_set) {
        (Value::Null, _) => NO_BUS_DRIVER,
        (Value::String(s), _) => s.as_str(),
        (_, Some(o)) => o["is"].as_str().unwrap_or(NO_BUS_DRIVER),
        _ => {
            r.error(
                &dpath,
                "a motor on raw pins names its driver chip by type: \"driver\": \"driver/tmc2209\", or {\"is\": \"driver/tmc2209\", \"set\": {\"address\": 2}} (its lines are under \"on\")"
                    .into(),
            );
            return None;
        }
    };
    let Some(dty) = defs.get("devices", dis).filter(|ty| ty["netlist"]["rule"] == "driver") else {
        let all: Vec<String> =
            super::library::list("devices").into_iter().map(|(id, _)| id).filter(|id| id.starts_with("driver/")).collect();
        r.error(&dpath, format!("\"{dis}\" is not a stepper driver of the library (they are: {})", all.join(", ")));
        return None;
    };
    if !ok {
        return None;
    }
    r.used("devices", dis);
    let mut params = Map::new();
    let mut by_firmware = Vec::new();
    for (pname, decl) in dty["netlist"]["params"].as_object().into_iter().flatten() {
        params.insert(pname.clone(), decl["default"].clone());
        if decl["set_by"] == "firmware" {
            by_firmware.push((
                pname.clone(),
                decl["klipper"]["key"].as_str().unwrap_or(pname).to_string(),
                decl["klipper"]["section"] == "driver",
            ));
        }
    }
    if let Some(version) = dty["params"]["version"].as_i64() {
        params.insert("version".into(), json!(version));
    }
    if let Some(set) = with_set.and_then(|o| o.get("set")) {
        if !driver_set(r, &format!("{dpath}.set"), dis, dty, set, &mut params) {
            return None;
        }
    }
    let driver = Driver {
        id: format!("{id}_driver"),
        is: dis.to_string(),
        interface: dty["netlist"]["interface"].as_str().unwrap_or("none").to_string(),
        params,
        by_firmware,
        cfg: None,
    };
    Some((signals, driver))
}

/// A driver's own parameters, said for one motor (`"driver": {"set": {"address": 2}}`): each must be a parameter
/// of the driver's type and one of its allowed values. They go into `params`. false: something was wrong, and said.
pub(super) fn driver_set(r: &mut Reading, path: &str, dis: &str, dty: &Value, set: &Value, params: &mut Map<String, Value>) -> bool {
    let Some(set) = set.as_object() else {
        r.error(path, "the driver's parameters, as an object: {\"address\": 2}".into());
        return false;
    };
    let mut ok = true;
    for (name, value) in set {
        let spath = format!("{path}.{name}");
        let decl = &dty["netlist"]["params"][name];
        if decl.is_null() {
            let names: Vec<&String> = dty["netlist"]["params"].as_object().into_iter().flatten().map(|(k, _)| k).collect();
            let has = if names.is_empty() { "none".to_string() } else { names.iter().map(|n| n.as_str()).collect::<Vec<_>>().join(", ") };
            r.error(&spath, format!("a {dis} has no parameter \"{name}\" (it has: {has})"));
            ok = false;
            continue;
        }
        if let Some(allowed) = decl["values"].as_array().filter(|a| !a.contains(value)) {
            r.error(&spath, format!("{value} is not one of {}", allowed.iter().map(Value::to_string).collect::<Vec<_>>().join(", ")));
            ok = false;
            continue;
        }
        params.insert(name.clone(), value.clone());
    }
    ok
}

/// A net from the host board as a whole to a chip board's line, the device said by the net: the chips of that
/// board get it. true: the net was this form (and read, or refused with a reason); false: it is another form.
pub(super) fn host_line(r: &mut Reading, path: &str, net: &Value, ends: &[&str]) -> bool {
    let Some(host) = ends.iter().position(|e| !e.contains('.')) else { return false };
    if ends.len() != 2 || net.get("device").is_none() {
        return false;
    }
    let (host, far) = (ends[host], ends[1 - host]);
    if !r.boards.get(host).is_some_and(|(_, def)| def["host"].is_object()) {
        r.error(path, format!("\"{host}\" is not a host board of this machine (a net with \"device\" joins the host board, by its name alone, and a chip board's line)"));
        return true;
    }
    let Some(device) = net["device"].as_str().filter(|d| !d.is_empty()) else {
        r.error(&format!("{path}.device"), "the device the line ends on, as the host names it (\"/dev/ttyACM0\")".into());
        return true;
    };
    let Some((board, name)) = far.split_once('.') else {
        r.error(path, format!("\"{far}\": a connector is written board.CONNECTOR"));
        return true;
    };
    let Some((is, def)) = r.boards.get(board).map(|(is, def)| (is.clone(), *def)) else {
        r.error(path, format!("the machine has no board \"{board}\""));
        return true;
    };
    if def["connectors"][name]["role"] != "device" {
        r.error(path, format!("board \"{board}\" ({is}) has no line to a host called {name}"));
        return true;
    }
    for c in r.chips.iter_mut().filter(|c| c.board == board) {
        c.serial = Some(device.to_string());
    }
    true
}

/// The firmware of a chip whose board names none: the file given for it when the printer was made, under the
/// chip's own name ("mcu.bin", "EBBCan.bin" - as cfg.rs finds a generic printer's).
pub fn own_firmware(fw: &Path, chip: &str) -> Option<PathBuf> {
    let file = fw.join(format!("{chip}.bin"));
    file.is_file().then_some(file)
}
