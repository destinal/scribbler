//! How Klipper tells a chip from another when the chip is not on a fixed serial line of the printer's own
//! computer - a printer of the user's own, on USB and CAN:
//!
//! - **On USB**, by the chip's serial number, which Linux puts into the device's name
//!   (`/dev/serial/by-id/usb-Klipper_stm32f446xx_<24 hex digits>-if00`). The file says the number beside the
//!   chip, `"chips": {"mcu": {"uid": "3A0028001951303439363932"}}`, and the device on the chip's line to the
//!   host (`{"join": ["host", "main.HOST"], "device": "/dev/serial/by-id/..."}`). The simulated chip then has
//!   the number the configuration expects.
//! - **On CAN**, by the chip's `canbus_uuid` (12 hex digits, which Klipper makes from the chip's own number):
//!   `"chips": {"mcu": {"canbus_uuid": "4b194b3a6c2d"}}`, and the chip's line to the host is a CAN bus:
//!   `{"join": ["host", "head.HOST"], "can": {"bitrate": 1000000, "adapter": "candlelight"}}`. The bus is a
//!   USB-CAN adapter in the host's USB socket (a candleLight: Linux's gs_usb), the one kind there is. Its bit
//!   rate is the firmware's to say (the CANBUS_FREQUENCY it was built with), like a driver's microsteps: the
//!   file's `bitrate` is used only where the chip's firmware does not say one.
//!
//! The bridge lowers these to the chip's entry in printer.json exactly as cfg.rs does for a generic printer
//! (`cfg::generic_identity`): "uid" on USB; on CAN "canbus_uuid", "can_bitrate" and no "serial".

use super::{Chip, Reading};
use serde_json::{json, Map, Value};
use std::path::Path;

/// The one CAN adapter the runtime has (qemu/hw/arm/usb_can.c: a candleLight on the host's USB).
pub const ADAPTER: &str = "candlelight";

/// A chip's CAN bus, from its net.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Can {
    /// the bus's bit rate as the file says it (the firmware's own, where it says one, goes first)
    pub bitrate: Option<u64>,
}

fn hex(s: &str, digits: usize) -> bool {
    s.len() == digits && s.chars().all(|c| c.is_ascii_hexdigit())
}

/// The number in a device name that Klipper's USB serial gives (`usb-Klipper_FAMILY_<24 hex digits>-if00`; an
/// RP2040's has 16, its flash chip's unique id).
pub fn uid_of_device(device: &str) -> Option<String> {
    let rest = device.strip_prefix("/dev/serial/by-id/usb-Klipper_")?;
    let id = rest.rsplit_once('_')?.1.split('-').next()?;
    (hex(id, 24) || hex(id, 16)).then(|| id.to_ascii_uppercase())
}

/// A chip entry's "uid" and "canbus_uuid" (`boards.B.chips.C`), into chip `i`.
pub(super) fn chip_keys(r: &mut Reading, cpath: &str, c: &Value, i: Option<usize>) {
    match &c["uid"] {
        Value::Null => {}
        Value::String(s) if hex(s, 24) || hex(s, 16) => {
            if let Some(i) = i {
                r.chips[i].uid = Some(s.to_ascii_uppercase());
            }
        }
        other => r.error(
            &format!("{cpath}.uid"),
            format!(
                "a chip's \"uid\" is its serial number, 24 hex digits (16 for an RP2040: the number in /dev/serial/by-id/usb-Klipper_..._<number>-if00), not {}",
                super::jsonc::compact(other)
            ),
        ),
    }
    match &c["canbus_uuid"] {
        Value::Null => {}
        Value::String(s) if hex(s, 12) => {
            if let Some(i) = i {
                r.chips[i].canbus_uuid = Some(s.to_ascii_lowercase());
            }
        }
        other => r.error(
            &format!("{cpath}.canbus_uuid"),
            format!(
                "a chip's \"canbus_uuid\" is 12 hex digits, as printer.cfg's [mcu] canbus_uuid has it, not {}",
                super::jsonc::compact(other)
            ),
        ),
    }
}

/// A net that is a CAN bus from the host to a chip board: `{"join": ["host", "head.HOST"], "can": {...}}`.
/// true: the net was this form (and read, or refused with a reason); false: it is another form.
pub(super) fn can_line(r: &mut Reading, path: &str, net: &Value, ends: &[&str]) -> bool {
    let Some(can) = net.get("can") else { return false };
    let cpath = format!("{path}.can");
    if net.get("device").is_some() {
        r.error(path, "a net is a CAN bus (\"can\") or a serial line to a device (\"device\"), not both".into());
        return true;
    }
    let host = ends.iter().position(|e| !e.contains('.'));
    let (Some(host), 2) = (host, ends.len()) else {
        r.error(
            path,
            "a CAN bus joins the host board, by its name alone, and a chip board's line: \"join\": [\"host\", \"head.HOST\"]".into(),
        );
        return true;
    };
    let (host, far) = (ends[host], ends[1 - host]);
    if !r.boards.get(host).is_some_and(|(_, def)| def["host"].is_object()) {
        r.error(path, format!("\"{host}\" is not a host board of this machine (a CAN bus joins the host board, by its name alone, and a chip board's line)"));
        return true;
    }
    let Some(o) = can.as_object() else {
        r.error(&cpath, "\"can\" is an object: {} for a bus at the firmware's bit rate, or {\"bitrate\": 1000000}".into());
        return true;
    };
    let bitrate = match o.get("bitrate") {
        None | Some(Value::Null) => None,
        Some(v) => match v.as_u64().filter(|b| *b > 0) {
            Some(b) => Some(b),
            None => {
                r.error(&format!("{cpath}.bitrate"), format!("a bit rate in bits a second (1000000), not {}", super::jsonc::compact(v)));
                return true;
            }
        },
    };
    if let Some(a) = o.get("adapter").filter(|a| !a.is_null() && **a != json!(ADAPTER)) {
        r.error(
            &format!("{cpath}.adapter"),
            format!(
                "the one CAN adapter there is: \"{ADAPTER}\" (a USB-CAN adapter in the host's USB socket), not {}",
                super::jsonc::compact(a)
            ),
        );
        return true;
    }
    let Some((board, name)) = far.split_once('.') else {
        r.error(path, format!("\"{far}\": a connector is written board.CONNECTOR"));
        return true;
    };
    let Some((is, def)) = r.boards.get(board).map(|(is, def)| (is.clone(), *def)) else {
        r.error(path, format!("the machine has no board \"{board}\""));
        return true;
    };
    let c = &def["connectors"][name];
    if c["role"] != "device" || c["type"] == "usb" {
        r.error(path, format!("board \"{board}\" ({is}) has no line to a host called {name} that can be a CAN bus"));
        return true;
    }
    for c in r.chips.iter_mut().filter(|c| c.board == board) {
        c.can = Some(Can { bitrate });
    }
    true
}

/// After the nets: a chip on a CAN bus needs its canbus_uuid, and a canbus_uuid needs the bus.
/// (A chip on CAN has no serial device: the reader's "no line to a host" is not said of it.)
pub(super) fn check(r: &mut Reading) {
    for c in r.chips.clone() {
        match (&c.can, &c.canbus_uuid) {
            (Some(_), None) => r.error(
                &c.path(),
                format!(
                    "chip {} is on a CAN bus and has no \"canbus_uuid\": Klipper finds a chip on CAN by it (\"chips\": {{\"{}\": {{\"canbus_uuid\": \"4b194b3a6c2d\"}}}})",
                    c.id, c.def
                ),
            ),
            (None, Some(_)) => r.error(
                &format!("{}.canbus_uuid", c.path()),
                format!(
                    "chip {} has a \"canbus_uuid\" but its line to the host is no CAN bus: write the net as {{\"join\": [\"host\", \"{}.HOST\"], \"can\": {{}}}}",
                    c.id, c.board
                ),
            ),
            _ => {}
        }
    }
}

/// The bit rate a firmware was built for (its dictionary's CANBUS_FREQUENCY), as cfg.rs reads it.
fn firmware_bitrate(file: &Path) -> Option<u64> {
    let dict = crate::firmware::dictionary(file)?;
    let f = &dict["config"]["CANBUS_FREQUENCY"];
    f.as_u64().or_else(|| f.as_str()?.parse().ok())
}

/// What a chip's entry of the description gets for its identity, after "firmware" (cfg.rs's order):
/// on CAN "canbus_uuid", no "serial", and "can_bitrate"; on USB "uid". `firmware`: the chip's firmware file,
/// where the lowering has one. Also what to say of a value the firmware gave.
pub(super) fn lower(c: &Chip, firmware: Option<&Path>, e: &mut Map<String, Value>, from_firmware: &mut Vec<String>) {
    if let (Some(can), Some(uuid)) = (&c.can, &c.canbus_uuid) {
        e.insert("canbus_uuid".into(), json!(uuid));
        e.insert("serial".into(), Value::Null);
        let theirs = firmware.and_then(firmware_bitrate);
        if let Some(rate) = theirs.or(can.bitrate) {
            e.insert("can_bitrate".into(), json!(rate));
        }
        match (theirs, can.bitrate) {
            (Some(t), Some(b)) if t != b => from_firmware.push(format!(
                "chip {}: its CAN bus runs at {t} bit/s, the rate its firmware was built for (the hardware file says {b})",
                c.id
            )),
            _ => {}
        }
        return;
    }
    if let Some(uid) = &c.uid {
        e.insert("uid".into(), json!(uid));
    }
}
