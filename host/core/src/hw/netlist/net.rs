//! The printer computer's network devices as parts (`rule: "net"`): a USB Ethernet adapter in a USB socket
//! (the Creator 5's), the Wi-Fi module of a host board. They make nothing of printer.json; at a start they say
//! which of the printer's network settings it can have: a Wi-Fi module that is disabled gives no Wi-Fi, and where
//! the board's Ethernet is an adapter on its USB, no enabled adapter gives no Ethernet. A file without network
//! parts (a printer adopted before they were parts) is as before: the board's networks, all of them.

use super::jsonc;
use serde_json::Value;
use std::path::Path;

/// The kinds of network ("wifi", "ethernet") the file's network parts give, enabled or not: (kind, enabled, part id).
pub fn parts(dir: &Path) -> Vec<(String, bool, String)> {
    let Ok(text) = std::fs::read_to_string(dir.join(crate::hw::FILE)) else { return Vec::new() };
    if !text.contains("\"net/") {
        return Vec::new();
    }
    let Ok(doc) = jsonc::parse(&text) else { return Vec::new() };
    let defs = super::defs_of(dir);
    let mut out = Vec::new();
    for (id, p) in doc.value["parts"].as_object().into_iter().flatten() {
        let Some(is) = p["is"].as_str() else { continue };
        let Some(ty) = defs.get("devices", is) else { continue };
        if ty["netlist"]["rule"] != "net" {
            continue;
        }
        let kind = ty["netlist"]["network"].as_str().unwrap_or("").to_string();
        out.push((kind, p["enabled"] != Value::Bool(false), id.clone()));
    }
    out
}

/// Whether a printer on its hardware file can have the network its setting chooses: Err says why not.
/// `adapter`: the board's network of that kind is a device on its USB (boards.json networks.KIND.device).
pub fn check(dir: &Path, network: &str, adapter: impl Fn(&str) -> bool) -> Result<(), String> {
    if !super::adopted(dir) || network == "none" {
        return Ok(());
    }
    let have = parts(dir);
    if have.is_empty() {
        return Ok(());
    }
    let needs: &[&str] = match network {
        "both" => &["wifi", "ethernet"],
        "wifi" => &["wifi"],
        "ethernet" => &["ethernet"],
        _ => &[],
    };
    for kind in needs {
        let of_kind: Vec<&(String, bool, String)> = have.iter().filter(|(k, _, _)| k == kind).collect();
        let on = of_kind.iter().any(|(_, e, _)| *e);
        // a kind with no part at all: the board's own (the K1 Max's Ethernet), unless the board has it as an adapter
        let wanted = !of_kind.is_empty() || (*kind == "ethernet" && adapter(kind));
        if wanted && !on {
            let what = if *kind == "wifi" { "Wi-Fi" } else { "Ethernet" };
            return Err(match of_kind.first() {
                Some((_, _, id)) => format!(
                    "the network setting is \"{network}\", but this printer's {what} part \"{id}\" is disabled in its hardware file: `scribbler hw ID enable {id}`, or choose another network"
                ),
                None => format!(
                    "the network setting is \"{network}\", but this printer's hardware file has no {what} adapter: `scribbler hw ID add ethernet = net/usb-ethernet on host.USB`, or choose another network"
                ),
            });
        }
    }
    Ok(())
}
