//! OpenAMS: a Cortex Bridge in one of the printer's USB sockets, with up to four Bambu Lab AMS units
//! behind it (`scribbler attach ID cortex-bridge ams=ams-2-pro,ams-ht`). The bridge is the emulator's
//! `scribbler-cortex-bridge` (qemu/hw/arm/cortex_bridge.c.inc), and each AMS a simulated chip that
//! speaks OpenAMS's unit protocol (klipper_sim_oams.c.inc). The printer's own software finds them
//! as on a real printer: OpenAMS's installer, run on the printer, installs its relay and writes
//! oams.cfg. scribbler writes no configuration.
//!
//! - The bridge presents itself as OpenAMS's lab firmware (manufacturer "OpenAMS"): no faked
//!   "genuine" check, no signature, no firmware updates.
//! - Each AMS's identity (its serial, the roster's uid OpenAMS names /dev/oams/<uid> by, the 12-byte
//!   ams_identity) is made from the printer's id and the unit's place when it is added, and kept:
//!   the same at every start, so oams.cfg keeps working.
//! - The bays: what the person at the printer put in them (`control ID ams1a=pla/E53935/80/bambu:GFA00`),
//!   kept with the printer and given to the bridge at each start; the default kit is one AMS 2 Pro with
//!   four tagged Bambu PLA spools (red, black, white, grey).
//! - For now (stage 1 and 2 of the OpenAMS plan): the generic Raspberry Pi 3 printer only, in a free
//!   USB socket, from the printer's next start. The other printers are refused with the reason.
//!
//! Kept with the printer: machine.json "attachments": {"openams": {name, serial, units: [{name, model,
//! serial, uid, identity, bays: [SPOOL...]}]}}.
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::ffi::OsString;
use std::path::Path;

use crate::machine::Machine;
use crate::qmp::ask;

/// How the units were left (where each filament is, what is left on each spool): the bridge writes it.
const STORE: &str = "openams-state.txt";

/// The device's id in the board's emulator, and the attachment's name.
pub const NAME: &str = "cortex_bridge";
const MAX_UNITS: usize = 4;

/// The models a user names, and the bridge's names for them (AMS_FAMILY).
const MODELS: [(&str, &str, &str, usize); 3] =
    [("ams-1", "ams1", "Bambu Lab AMS", 4), ("ams-2-pro", "ams2", "Bambu Lab AMS 2 Pro", 4), ("ams-ht", "ams_ht", "Bambu Lab AMS HT", 1)];

/// The spools a new AMS comes with (the owner's default kit): Bambu PLA Basic with its tags.
const SPOOLS: [&str; 4] =
    ["pla/E53935/100/bambu:GFA00", "pla/000000/100/bambu:GFA00", "pla/FFFFFF/100/bambu:GFA00", "pla/8E9089/100/bambu:GFA00"];

pub fn is_bridge(what: &str) -> bool {
    matches!(what, "cortex-bridge" | "openams-bridge" | "openams")
}

pub fn stored(m: &Machine) -> Option<Value> {
    m.meta["attachments"]["openams"].as_object().map(|o| Value::Object(o.clone()))
}

fn text<'a>(v: &'a Value, key: &str) -> &'a str {
    v[key].as_str().unwrap_or("")
}

fn store(m: &mut Machine, bridge: Option<Value>) -> Result<()> {
    // (the file as it is now: the printer's run and its window write other keys)
    let mut fresh = Machine::open(&m.id)?;
    match bridge {
        Some(b) => {
            if !fresh.meta["attachments"].is_object() {
                fresh.meta["attachments"] = json!({});
            }
            fresh.meta["attachments"]["openams"] = b;
        }
        None => {
            if let Some(a) = fresh.meta["attachments"].as_object_mut() {
                a.remove("openams");
                if a.is_empty() {
                    fresh.meta.as_object_mut().map(|o| o.remove("attachments"));
                }
            }
        }
    }
    fresh.save()?;
    m.meta = fresh.meta;
    Ok(())
}

fn fnv(text: &str) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for b in text.bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x0000_0100_0000_01b3);
    }
    h
}

/// The bridge's serial number: "CB" and 12 hexadecimal digits, from the printer's id.
pub fn bridge_serial(printer: &str) -> String {
    format!("CB{:012X}", fnv(&format!("cortex-bridge:{printer}")) & 0xffff_ffff_ffff)
}

/// An AMS's serial number (a made-up one: the shape of the model's, digits from the printer and the unit's
/// place when it was added), the roster's uid (6 bytes, never all 0 or all FF) and its ams_identity (12 bytes).
fn unit_identity(printer: &str, model: &str, place: usize) -> (String, String, String) {
    let h = fnv(&format!("ams:{printer}:{place}"));
    let prefix = match model {
        "ams1" => "00600A",
        "ams2" => "19F06A",
        _ => "19C06A",
    };
    let serial = format!("{prefix}{:09X}", h & 0xf_ffff_ffff);
    let mut uid = fnv(&format!("uid:{serial}")) & 0xffff_ffff_ffff;
    if uid == 0 || uid == 0xffff_ffff_ffff {
        uid = 0x5c51_b000_0001 + place as u64;
    }
    let identity = format!("{:016x}{:08x}", fnv(&format!("id:{serial}")), fnv(&format!("id2:{serial}")) as u32);
    (serial, format!("{uid:012x}"), identity)
}

fn model_of(word: &str) -> Option<(&'static str, &'static str, usize)> {
    MODELS.iter().find(|(user, own, _, _)| *user == word || *own == word).map(|(_, own, name, bays)| (*own, *name, *bays))
}

fn model_name(own: &str) -> &'static str {
    MODELS.iter().find(|(_, o, _, _)| *o == own).map(|(_, _, n, _)| *n).unwrap_or("AMS")
}

/// Whether OpenAMS can go on this printer now, and why not.
fn supported(m: &Machine) -> Result<()> {
    let model = m.model();
    let id = model["id"].as_str().unwrap_or("");
    if id == "generic-pi3b" {
        return Ok(());
    }
    if model["pad"] == "creality-hi" || m.board().map(|b| b.name().contains("T113")).unwrap_or(false) {
        bail!("this printer's kernel has no driver for the Cortex Bridge's USB serial port (CDC-ACM, cdc_acm)");
    }
    bail!(
        "OpenAMS isn't available on this printer yet: the first printer for it is the generic Raspberry Pi 3 printer (generic-pi3b). \
         OpenAMS's relay runs as a systemd service, which the K1 family, the U1 and the Creator 5 don't have"
    )
}

/// `attach ID cortex-bridge [ams=MODEL,...]`: the bridge and its AMS chain, in the printer's next start.
pub fn attach(m: &mut Machine, words: &[&str], say: &dyn Fn(&str)) -> Result<Value> {
    let mut chain: Vec<&str> = vec!["ams-2-pro"];
    for w in words {
        match w.split_once('=') {
            Some(("ams", list)) => chain = list.split(',').filter(|s| !s.is_empty()).collect(),
            _ => bail!("\"{w}\"? a Cortex Bridge takes ams=MODEL,... (up to four of ams-1, ams-2-pro, ams-ht; ams-2-pro by default)"),
        }
    }
    if chain.len() > MAX_UNITS {
        bail!("Nothing was changed: a Cortex Bridge takes up to {MAX_UNITS} AMS units ({} were asked for)", chain.len());
    }
    supported(m)?;
    if stored(m).is_some() {
        bail!("this printer has a Cortex Bridge already ({NAME}); `scribbler detach ID {NAME}` takes it out");
    }
    let mut units = Vec::new();
    for (i, word) in chain.iter().enumerate() {
        let (own, _, bays) = model_of(word).ok_or_else(|| anyhow!("\"{word}\"? an AMS is ams-1, ams-2-pro or ams-ht"))?;
        let (serial, uid, identity) = unit_identity(&m.id, own, i);
        let spools: Vec<&str> = SPOOLS.iter().take(bays).copied().collect();
        units.push(
            json!({"name": format!("ams{}", i + 1), "model": own, "serial": serial, "uid": uid, "identity": identity, "bays": spools}),
        );
    }
    let b = json!({"name": NAME, "serial": bridge_serial(&m.id), "units": units});
    store(m, Some(b.clone()))?;
    say(&format!(
        "{NAME}: a Cortex Bridge (OpenAMS, lab firmware), serial {}, in a free USB socket at the printer's next start",
        text(&b, "serial")
    ));
    for u in b["units"].as_array().into_iter().flatten() {
        say(&format!(
            "  {}: {}, its port on the printer /dev/oams/{}; spools: {}",
            text(u, "name"),
            model_name(text(u, "model")),
            text(u, "uid"),
            u["bays"].as_array().map(|a| a.iter().filter_map(Value::as_str).collect::<Vec<_>>().join(", ")).unwrap_or_default()
        ));
    }
    say(
        "printer.cfg is not changed. Install OpenAMS on the printer, as on a real one: its installer finds the bridge and writes oams.cfg.",
    );
    Ok(b)
}

/// `detach ID cortex_bridge`.
pub fn detach(m: &mut Machine, name: &str, say: &dyn Fn(&str)) -> Result<Option<Value>> {
    let Some(b) = stored(m).filter(|b| text(b, "name") == name) else { return Ok(None) };
    store(m, None)?;
    let _ = std::fs::remove_file(m.dir.join(STORE));
    say(&format!("{name}: taken out{}", if m.running() { " at the printer's next start" } else { "" }));
    Ok(Some(b))
}

/// The bays' file the bridge reads at a start ("ams1a pla/E53935/100/bambu:GFA00" a line).
fn bays_text(b: &Value) -> String {
    let mut out = String::new();
    for u in b["units"].as_array().into_iter().flatten() {
        for (i, s) in u["bays"].as_array().into_iter().flatten().enumerate() {
            out += &format!("{}{} {}\n", text(u, "name"), (b'a' + i as u8) as char, s.as_str().unwrap_or("none"));
        }
    }
    out
}

/// What a start gives the board's emulator: the bridge in the first free USB socket after the chips'.
pub fn start_args(m: &Machine, run: &Path, usb_chips: usize, say: &dyn Fn(&str)) -> Vec<OsString> {
    let Some(b) = stored(m) else { return Vec::new() };
    let Ok(board) = m.board() else { return Vec::new() };
    let Some((bus, _)) = board.usb_chips() else {
        say("the Cortex Bridge is not plugged in at this start: this printer's board has no USB socket for it");
        return Vec::new();
    };
    let can = board.can_bus().map(|(_, p)| p.to_string());
    let Some(port) = board.usb_sockets().into_iter().skip(usb_chips).find(|p| Some(p.to_string()) != can) else {
        say("the Cortex Bridge is not plugged in at this start: no USB socket is free");
        return Vec::new();
    };
    let bays = run.join("openams-bays.txt");
    if let Err(e) = std::fs::write(&bays, bays_text(&b)) {
        say(&format!("the Cortex Bridge's bays could not be written ({e}); its bays start empty"));
    }
    let units: Vec<String> = b["units"]
        .as_array()
        .into_iter()
        .flatten()
        .map(|u| format!("{}/{}/{}", text(u, "model"), text(u, "uid"), text(u, "identity")))
        .collect();
    let esc = |p: &Path| p.display().to_string().replace(',', ",,");
    // the head the units feed (run/world.feed0, shared with the machine: attach::fit), and how the units were left
    vec![
        "-device".into(),
        format!(
            "scribbler-cortex-bridge,id={NAME},bus={bus},port={port},serial={},units={},bays={},tap={},feed-link={},store={}",
            text(&b, "serial"),
            units.join(":"),
            esc(&bays),
            esc(&run.join("cortex-bridge.tap")),
            esc(&run.join("world.feed")),
            esc(&m.dir.join(STORE))
        )
        .into(),
    ]
}

/// Is the word the bridge's ("ams1a=...", "ams2=off", "bridge=on")?
fn is_word(b: &Value, w: &str) -> bool {
    let key = w.split('=').next().unwrap_or("");
    if key == "bridge" || key == "buffer" {
        return true;
    }
    let units = b["units"].as_array().map(Vec::len).unwrap_or(0);
    key.strip_prefix("ams").and_then(|r| r.chars().next()).and_then(|c| c.to_digit(10)).is_some_and(|n| n >= 1 && n as usize <= units)
}

/// The person at the printer's words for the bridge and its AMS units (the rest are given back): to the running
/// bridge, and a spool put in or taken out is kept with the printer for its next start.
pub fn control(m: &Machine, words: &str) -> Result<String> {
    let Some(mut b) = stored(m) else { return Ok(words.to_string()) };
    let (mine, rest): (Vec<&str>, Vec<&str>) = words.split_whitespace().partition(|w| is_word(&b, &w.to_lowercase()));
    if mine.is_empty() {
        return Ok(rest.join(" "));
    }
    let pad = m.endpoints().find("pad-qmp").filter(|_| m.running());
    if let Some(pad) = &pad {
        let value = mine.iter().map(|w| w.to_lowercase()).collect::<Vec<_>>().join(" ");
        ask(pad, "qom-set", json!({"path": format!("/machine/peripheral/{NAME}"), "property": "control", "value": value}))
            .map_err(|e| anyhow!("the Cortex Bridge: {e:#}"))?;
    }
    // the spools, kept: amsNx=SPOOL|none
    let mut changed = false;
    for w in &mine {
        let lw = w.to_lowercase();
        let Some((key, value)) = lw.split_once('=') else { continue };
        let (Some(n), Some(bay)) = (key.get(3..4).and_then(|c| c.parse::<usize>().ok()), key.as_bytes().get(4)) else { continue };
        if key.len() != 5 || !bay.is_ascii_lowercase() || matches!(value, "out" | "in" | "empty" | "jam" | "clog" | "ok") {
            continue;
        }
        if let Some(slot) = b["units"][n - 1]["bays"].get_mut((bay - b'a') as usize) {
            *slot = json!(value);
            changed = true;
        }
    }
    if changed {
        let mut fresh = Machine::open(&m.id)?;
        fresh.meta["attachments"]["openams"] = b;
        fresh.save()?;
    } else if pad.is_none() {
        bail!("the printer is not running: only spools (amsNx=SPOOL or none) can be changed while it is off");
    }
    Ok(rest.join(" "))
}

/// The lines `attach ID` lists for the bridge.
pub fn tree_lines(m: &Machine) -> Vec<String> {
    let Some(b) = stored(m) else { return Vec::new() };
    let mut out = vec![format!("Cortex Bridge {NAME} (OpenAMS, lab firmware), serial {}", text(&b, "serial"))];
    for u in b["units"].as_array().into_iter().flatten() {
        out.push(format!("  {}  {}  /dev/oams/{}", text(u, "name"), model_name(text(u, "model")), text(u, "uid")));
    }
    out
}

pub fn catalogue_lines() -> Vec<String> {
    vec![
        "OpenAMS (the generic Raspberry Pi 3 printer for now):".to_string(),
        "  cortex-bridge   ams=MODEL,...  a Cortex Bridge with up to four AMS units (ams-1, ams-2-pro, ams-ht; one AMS 2 Pro by default)"
            .to_string(),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn identities() {
        let s = bridge_serial("voron");
        assert!(s.len() == 14 && s.starts_with("CB") && s[2..].chars().all(|c| c.is_ascii_hexdigit()));
        assert_eq!(s, bridge_serial("voron"));
        assert_ne!(s, bridge_serial("voron2"));
        let (serial, uid, identity) = unit_identity("voron", "ams2", 0);
        assert!(serial.starts_with("19F06A") && serial.len() == 15);
        assert!(uid.len() == 12 && uid != "000000000000" && uid != "ffffffffffff");
        assert_eq!(identity.len(), 24);
        assert_ne!(unit_identity("voron", "ams2", 1).1, uid);
    }

    #[test]
    fn words() {
        let b = json!({"units": [{"name": "ams1"}, {"name": "ams2"}]});
        assert!(is_word(&b, "ams1a=pla/ff0000/50") && is_word(&b, "ams2=off") && is_word(&b, "bridge=on"));
        assert!(is_word(&b, "ams2_rh=55") && is_word(&b, "buffer=stuck") && is_word(&b, "ams1a=jam"));
        assert!(!is_word(&b, "ams3a=pla") && !is_word(&b, "cfs1a=out") && !is_word(&b, "fan0=blocked"));
        let b = json!({"units": [{"name": "ams1", "bays": ["pla/E53935/100/bambu:GFA00", "none"]}]});
        assert_eq!(bays_text(&b), "ams1a pla/E53935/100/bambu:GFA00\nams1b none\n");
        assert_eq!(model_of("ams-2-pro").unwrap().0, "ams2");
        assert_eq!(model_of("ams-ht").unwrap().2, 1);
        assert!(model_of("ams-3").is_none());
    }
}
