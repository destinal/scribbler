//! OpenAMS: a Cortex Bridge in one of the printer's USB sockets, Bambu's filament buffer on it, and up to four
//! Bambu Lab AMS units chained behind the buffer - parts of the printer's hardware file like any other
//! (`scribbler hw ID add-kit openams/cortex-bridge ams=ams-2-pro,ams-ht`, or part by part: `hw ID add openams-bridge`,
//! `hw ID add ams-2-pro`, `hw ID add ams3 = unit/bambu-ams-1 on ams2.OUT`). The bridge is the emulator's
//! `scribbler-cortex-bridge` (qemu/hw/arm/cortex_bridge.c.inc), each AMS a simulated chip that speaks OpenAMS's unit
//! protocol (klipper_sim_oams.c.inc). The printer's own software finds them as on a real printer: OpenAMS's
//! installer, run on the printer, installs its relay and writes oams.cfg. scribbler writes no configuration.
//!
//! - The bridge presents itself as OpenAMS's lab firmware (manufacturer "OpenAMS"): no faked "genuine" check, no
//!   signature, no firmware updates.
//! - Each AMS's serial is written into its part when it is added (made from the printer's id and the part's name);
//!   the roster's uid (OpenAMS names /dev/oams/<uid> by it) and the 12-byte ams_identity are made from the serial,
//!   so they stay the same across starts, renames and re-plugging: oams.cfg keeps working.
//! - The chain: the bridge's BUFFER port, the buffer's AMS port, then each AMS's OUT port; at most four AMS. Its
//!   order is the bridge's (a pulled cable cuts off the units behind it).
//! - The spools: what the person at the printer put in the bays (`control ID ams1a=pla/E53935/80/bambu:GFA00`),
//!   kept in machine.json ("openams": {"bays": {"ams1a": ...}}) and given to the bridge at each start; a bay never
//!   set has the kit's spools (Bambu PLA Basic with its tags: red, black, white, grey; an AMS HT a PETG Basic).
//! - On a running printer, AMS units added to or taken from the end of the chain are plugged in or out at once
//!   (the bridge's roster changes, as when a 6-pin cable goes in); so is the bridge itself. Other changes (the
//!   order, a tube) take effect at the next start.
//! - Printers: the generic Raspberry Pi 3 printer for now. The others are refused with the reason (no driver for
//!   the bridge's USB serial port, or no systemd for OpenAMS's relay).
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Map, Value};
use std::ffi::OsString;
use std::path::Path;

use crate::hw::netlist::{defs_of, jsonc, Defs};
use crate::machine::Machine;
use crate::qmp::ask;

/// How the units were left (where each filament is, what is left on each spool): the bridge writes it.
const STORE: &str = "openams-state.txt";
/// The kit (parts/kits/openams/cortex-bridge.json).
pub const KIT: &str = "openams/cortex-bridge";
const MAX_UNITS: usize = 4;
const DRIVER: &str = "scribbler-cortex-bridge";

/// The rules of the parts this module reads (the bridge lowers none of them into the simulated machine).
pub const RULES: [&str; 4] = ["cortex-bridge", "ams-buffer", "ams-splitter", "ams"];

/// The AMS models: (the user's word, the part type, the bridge's name for it (AMS_FAMILY), its name, bays).
const MODELS: [(&str, &str, &str, &str, usize); 3] = [
    ("ams-1", "unit/bambu-ams-1", "ams1", "AMS", 4),
    ("ams-2-pro", "unit/bambu-ams-2-pro", "ams2", "AMS 2 Pro", 4),
    ("ams-ht", "unit/bambu-ams-ht", "ams_ht", "AMS HT", 1),
];

/// The spools a new AMS comes with (the owner's default kit): Bambu PLA Basic with its tags; an AMS HT: PETG Basic.
const SPOOLS: [&str; 4] =
    ["pla/E53935/100/bambu:GFA00", "pla/000000/100/bambu:GFA00", "pla/FFFFFF/100/bambu:GFA00", "pla/8E9089/100/bambu:GFA00"];
const HT_SPOOL: &str = "petg/00AE42/100/bambu:GFG00";

/// One AMS of the chain.
#[derive(Debug, Clone, PartialEq)]
pub struct Unit {
    /// the part's name ("ams1"): its control words begin with it
    pub name: String,
    pub is: String,
    /// the bridge's name for its model: ams1, ams2, ams_ht
    pub family: &'static str,
    /// its model's name: "AMS 2 Pro"
    pub model: &'static str,
    pub bays: usize,
    pub serial: String,
    pub uid: String,
    pub identity: String,
    /// mm of tube to the splitter
    pub tube: f64,
}

/// A printer's Cortex Bridge as its hardware file has it.
#[derive(Debug, Clone, PartialEq)]
pub struct Fitted {
    /// the bridge part's name: its device's id in the board's emulator
    pub name: String,
    pub serial: String,
    pub buffer: Option<String>,
    pub buffer_tube: f64,
    pub split_tube: f64,
    /// in the chain's order
    pub units: Vec<Unit>,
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

fn prefix(family: &str) -> &'static str {
    match family {
        "ams1" => "00600A",
        "ams2" => "19F06A",
        _ => "19C06A",
    }
}

/// A new AMS's serial number (a made-up one in the shape of the model's), from the printer's id and the part's name.
pub fn new_serial(printer: &str, family: &str, name: &str) -> String {
    format!("{}{:09X}", prefix(family), fnv(&format!("ams:{printer}:{name}")) & 0xf_ffff_ffff)
}

/// The roster's uid (6 bytes, never all 0 or all FF) and the ams_identity (12 bytes) the bridge makes from a serial.
pub fn identity_of(serial: &str) -> (String, String) {
    let mut uid = fnv(&format!("uid:{serial}")) & 0xffff_ffff_ffff;
    if uid == 0 || uid == 0xffff_ffff_ffff {
        uid = 0x5c51_b000_0001;
    }
    (format!("{uid:012x}"), format!("{:016x}{:08x}", fnv(&format!("id:{serial}")), fnv(&format!("id2:{serial}")) as u32))
}

/// An AMS part's serial: its own, else made from its name (a part written by hand without one).
pub fn serial_of(family: &str, name: &str, set: &Value) -> String {
    match set.as_str().filter(|s| !s.is_empty()) {
        Some(s) => s.to_string(),
        None => format!("{}{:09X}", prefix(family), fnv(&format!("ams:{name}")) & 0xf_ffff_ffff),
    }
}

/// The uid an AMS part's unit has on the bridge (None: not an AMS type).
pub fn uid_of_part(is: &str, name: &str, serial: Option<&Value>) -> Option<String> {
    let (family, _, _) = model_by_type(is)?;
    Some(identity_of(&serial_of(family, name, serial.unwrap_or(&Value::Null))).0)
}

fn model_by_type(is: &str) -> Option<(&'static str, &'static str, usize)> {
    MODELS.iter().find(|m| m.1 == is).map(|m| (m.2, m.3, m.4))
}

/// The part type for a user's word ("ams-2-pro", "ams2", "unit/bambu-ams-2-pro").
fn type_of(word: &str) -> Option<&'static str> {
    MODELS.iter().find(|m| m.0 == word || m.1 == word || m.2 == word).map(|m| m.1)
}

/// The rule of a part of a hardware file (by its type in the library).
fn rule<'a>(defs: &'a Defs, p: &Value) -> &'a str {
    p["is"].as_str().and_then(|is| defs.get("devices", is)).and_then(|t| t["netlist"]["rule"].as_str()).unwrap_or("")
}

fn param(defs: &Defs, p: &Value, key: &str) -> Value {
    if !p["set"][key].is_null() {
        return p["set"][key].clone();
    }
    p["is"].as_str().and_then(|is| defs.get("devices", is)).map(|t| t["netlist"]["params"][key]["default"].clone()).unwrap_or(Value::Null)
}

/// The bridge, its buffer and its chain in a hardware file's parts (the first bridge; None: it has none).
pub fn fitted_in(parts: &Map<String, Value>, defs: &Defs, printer: &str) -> Option<Fitted> {
    let on = |p: &Value| p["on"].as_str().unwrap_or("").to_string();
    let enabled = |p: &&Value| p["enabled"] != false;
    let (bridge, _) = parts.iter().filter(|(_, p)| enabled(p)).find(|(_, p)| rule(defs, p) == "cortex-bridge")?;
    let buffer =
        parts.iter().filter(|(_, p)| enabled(p)).find(|(_, p)| rule(defs, p) == "ams-buffer" && on(p) == format!("{bridge}.BUFFER"));
    let splitter = parts.iter().filter(|(_, p)| enabled(p)).find(|(_, p)| rule(defs, p) == "ams-splitter");
    let mut units = Vec::new();
    let mut at = buffer.map(|(b, _)| format!("{b}.AMS"));
    while let Some(port) = at.take() {
        let Some((name, p)) = parts.iter().filter(|(_, p)| enabled(p)).find(|(_, p)| rule(defs, p) == "ams" && on(p) == port) else {
            break;
        };
        let Some((family, model, bays)) = p["is"].as_str().and_then(model_by_type) else { break };
        if units.len() >= MAX_UNITS || units.iter().any(|u: &Unit| u.name == *name) {
            break;
        }
        let serial = serial_of(family, name, &param(defs, p, "serial"));
        let (uid, identity) = identity_of(&serial);
        units.push(Unit {
            name: name.clone(),
            is: p["is"].as_str().unwrap_or("").to_string(),
            family,
            model,
            bays,
            serial,
            uid,
            identity,
            tube: param(defs, p, "tube").as_f64().unwrap_or(1000.0),
        });
        at = Some(format!("{name}.OUT"));
    }
    Some(Fitted {
        name: bridge.clone(),
        serial: bridge_serial(printer),
        buffer: buffer.map(|(b, _)| b.clone()),
        buffer_tube: buffer.and_then(|(_, p)| param(defs, p, "tube").as_f64()).unwrap_or(450.0),
        split_tube: splitter.and_then(|(_, p)| param(defs, p, "tube").as_f64()).unwrap_or(150.0),
        units,
    })
}

fn fitted_text(text: &str, defs: &Defs, printer: &str) -> Option<Fitted> {
    if !text.contains("adapter/cortex-bridge") {
        return None;
    }
    let doc = jsonc::parse(text).ok()?;
    fitted_in(doc.value["parts"].as_object()?, defs, printer)
}

/// The printer's Cortex Bridge (None: its hardware file has none).
pub fn fitted(m: &Machine) -> Option<Fitted> {
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).ok()?;
    fitted_text(&text, &defs_of(&m.dir), &m.id)
}

/// What the hardware file's reading refuses of the bridge's parts (`bridge::lower`): a second bridge, an AMS that
/// no bridge reaches, more than four on one, two on one port, an AMS whose name is not "ams" and a number.
pub fn chain_issues(m: &crate::hw::netlist::Machine) -> Vec<String> {
    let mut out = Vec::new();
    let of = |rule: &str| m.parts.iter().filter(|p| p.rule == rule).collect::<Vec<_>>();
    let bridges = of("cortex-bridge");
    if bridges.len() > 1 {
        out.push(format!("parts.{}: a second Cortex Bridge - today's runtime has one a printer", bridges[1].id));
    }
    let units = of("ams");
    // what is plugged into each port of the chain
    let mut taken: std::collections::HashMap<(String, String), &str> = std::collections::HashMap::new();
    for p in of("ams-buffer").iter().chain(units.iter()) {
        if let Some((o, port)) = &p.on_part {
            if let Some(first) = taken.insert((o.clone(), port.clone()), &p.id) {
                out.push(format!("parts.{}: {o}.{port} has {first} plugged in already - one cable a port", p.id));
            }
        }
    }
    for u in &units {
        let digits = u.id.strip_prefix("ams").unwrap_or("");
        if digits.is_empty() || !digits.chars().all(|c| c.is_ascii_digit()) || digits.len() > 2 {
            out.push(format!(
                "parts.{}: an AMS's name is ams and a number (ams1, ams2 ...): its control words begin with it (`scribbler hw ID rename {} ams3`)",
                u.id, u.id
            ));
        }
    }
    for b in &bridges {
        // the chain from the bridge's buffer
        let Some(buffer) = of("ams-buffer").into_iter().find(|p| p.on_part.as_ref().is_some_and(|(o, _)| *o == b.id)) else { continue };
        let mut chain: Vec<&str> = Vec::new();
        let mut at = (buffer.id.clone(), "AMS".to_string());
        while let Some(next) = taken.get(&at) {
            if chain.contains(next) {
                break;
            }
            chain.push(next);
            at = (next.to_string(), "OUT".to_string());
        }
        if chain.len() > MAX_UNITS {
            out.push(format!(
                "parts.{}: a fifth AMS behind {} - a Cortex Bridge takes up to {MAX_UNITS} ({})",
                chain[MAX_UNITS],
                b.id,
                chain.join(", ")
            ));
        }
    }
    out
}

/// Whether OpenAMS can go on this printer now, and why not.
pub fn supported(m: &Machine) -> Result<()> {
    let model = m.model();
    let id = model["id"].as_str().unwrap_or("");
    if id == "generic-pi3b" {
        return Ok(());
    }
    if model["pad"] == "creality-hi" || m.board().map(|b| b.name().contains("T113")).unwrap_or(false) {
        bail!("Nothing was changed: this printer's kernel has no driver for the Cortex Bridge's USB serial port (CDC-ACM, cdc_acm)");
    }
    if id.starts_with("generic-") {
        bail!("Nothing was changed: OpenAMS is offered on the generic Raspberry Pi 3 printer (generic-pi3b) for now; this one comes later");
    }
    bail!(
        "Nothing was changed: OpenAMS's relay runs as a systemd service, and this printer's system has no systemd \
         (the K1 family, the U1 and the Creator 5 run without it). The first printer for OpenAMS is the generic Raspberry Pi 3 printer (generic-pi3b)"
    )
}

/// Before the kit is added (`kit::add_kit`): refused on a printer it cannot go on, a second bridge, more than four AMS.
pub fn before_kit(m: &Machine, args: &[(String, String)]) -> Result<()> {
    supported(m)?;
    if let Some(f) = fitted(m) {
        bail!(
            "Nothing was changed: this printer has a Cortex Bridge already ({}); `scribbler hw {} remove-kit {KIT}` takes the kit out",
            f.name,
            m.id
        );
    }
    if let Some((_, list)) = args.iter().find(|(k, _)| k == "ams") {
        let n = list.split(',').filter(|w| !w.trim().is_empty() && w.trim() != "none").count();
        if n > MAX_UNITS {
            bail!("Nothing was changed: a Cortex Bridge takes up to {MAX_UNITS} AMS units ({n} were asked for)");
        }
    }
    Ok(())
}

/// A file's text with a serial number written into every AMS part that has none (a part just added).
pub fn with_serials(printer: &str, text: &str, defs: &Defs) -> Result<String> {
    let doc = jsonc::parse(text).map_err(|e| anyhow!("{}", e.what))?;
    let mut t = text.to_string();
    for (name, p) in doc.value["parts"].as_object().into_iter().flatten() {
        let Some((family, _, _)) = p["is"].as_str().and_then(model_by_type) else { continue };
        if rule(defs, p) == "ams" && p["set"]["serial"].as_str().is_none_or(str::is_empty) {
            t = jsonc::set(&t, &format!("parts.{name}.set.serial"), &json!(new_serial(printer, family, name))).map_err(|e| anyhow!(e))?;
        }
    }
    Ok(t)
}

fn bay_letter(i: usize) -> char {
    (b'a' + i as u8) as char
}

/// The spool in a bay: the person's, else the kit's.
fn spool(m: &Machine, u: &Unit, bay: usize) -> String {
    match m.meta["openams"]["bays"][format!("{}{}", u.name, bay_letter(bay))].as_str() {
        Some(s) => s.to_string(),
        None if u.family == "ams_ht" => HT_SPOOL.to_string(),
        None => SPOOLS[bay % 4].to_string(),
    }
}

/// What adding the kit (or an AMS) says beyond the parts: the spools, the cutter, what to do next.
pub fn after_add(m: &Machine, kit: bool) -> Vec<String> {
    let Some(f) = fitted(m) else { return Vec::new() };
    let mut out = Vec::new();
    for u in &f.units {
        let spools: Vec<String> = (0..u.bays).map(|b| format!("{} {}", bay_letter(b), spool_short(&spool(m, u, b)))).collect();
        out.push(format!(
            "{}: {} ({}), /dev/oams/{} on the printer. Spools: {}",
            u.name,
            u.model,
            bays_said(u.bays),
            u.uid,
            spools.join(", ")
        ));
    }
    if kit {
        out.push(format!(
            "The cutter's place is a guess for this printer: set yours with `scribbler hw {} set cutter_lever y=180,200 touch=8 home=3 end=1`, \
             and use the same numbers in OpenAMS's oams.cfg (pre_cut_x/y, cut_x/y, post_cut_x/y).",
            m.id
        ));
        out.push(
            "printer.cfg is not changed. Next: start the printer and install OpenAMS on it, as on a real printer: \
                  git clone https://github.com/OpenAMSOrg/openams.git ~/openams && cd ~/openams && ./install.sh"
                .to_string(),
        );
    }
    out
}

/// `hw ID add openams-bridge | ams-1 | ams-2-pro | ams-ht | cutter-lever`: the short forms, as the long forms
/// (`NAME = TYPE on WHERE key=value ...`) they stand for. None: not one of them.
pub fn short_add(m: &Machine, words: &[String]) -> Option<Result<Vec<Vec<String>>>> {
    let [word] = words else { return None };
    let word = word.as_str();
    if !matches!(word, "openams-bridge" | "cortex-bridge" | "cutter-lever") && (word.contains('/') || type_of(word).is_none()) {
        return None;
    }
    let form = |s: String| s.split_whitespace().map(str::to_string).collect::<Vec<String>>();
    Some((|| {
        let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
        let doc = jsonc::parse(&text).map_err(|e| anyhow!("{}", e.what))?;
        let parts = doc.value["parts"].as_object().cloned().unwrap_or_default();
        let free = |stem: &str| -> String { (1..).map(|i| format!("{stem}{i}")).find(|n| !parts.contains_key(n)).unwrap_or_default() };
        let named = |n: &str| if parts.contains_key(n) { free(&format!("{n}_")) } else { n.to_string() };
        let fitted = fitted_in(&parts, &defs_of(&m.dir), &m.id);
        match word {
            "openams-bridge" | "cortex-bridge" => {
                supported(m)?;
                if let Some(f) = fitted {
                    bail!("Nothing was changed: this printer has a Cortex Bridge already ({})", f.name);
                }
                let host = doc.value["boards"]
                    .as_object()
                    .into_iter()
                    .flatten()
                    .find(|(_, b)| b["is"] == "raspberrypi/pi3b")
                    .map(|(n, _)| n.clone())
                    .ok_or_else(|| {
                        anyhow!("Nothing was changed: the hardware file has no Raspberry Pi 3 board for the bridge's USB cable")
                    })?;
                let (bridge, buffer, splitter) = (named("cortex_bridge"), named("ams_buffer"), named("ams_splitter"));
                Ok(vec![
                    form(format!("{bridge} = adapter/cortex-bridge on {host}.USB label=\"Cortex Bridge\"")),
                    form(format!("{buffer} = filament/ams-buffer on {bridge}.BUFFER label=\"AMS filament buffer\"")),
                    form(format!("{splitter} = filament/ams-splitter mount.body=frame label=\"Filament splitter\"")),
                ])
            }
            "cutter-lever" => Ok(vec![form(format!(
                "{} = filament/struck-lever mount.body=head label=\"Cutter lever\" struck_along=-x y=180,200 touch=8 home=3 end=1",
                named("cutter_lever")
            ))]),
            _ => {
                let is = type_of(word).unwrap_or_default();
                let Some(f) = fitted else {
                    bail!(
                        "Nothing was changed: an AMS needs a Cortex Bridge first: `scribbler hw {0} add openams-bridge` (or the whole kit: `scribbler hw {0} add-kit {KIT}`)",
                        m.id
                    )
                };
                if f.units.len() >= MAX_UNITS {
                    bail!(
                        "Nothing was changed: the Cortex Bridge takes up to {MAX_UNITS} AMS units, and {} already has {} ({})",
                        f.name,
                        f.units.len(),
                        f.units.iter().map(|u| u.name.as_str()).collect::<Vec<_>>().join(", ")
                    );
                }
                let Some(buffer) = f.buffer.clone() else {
                    bail!("Nothing was changed: {} has no filament buffer on its BUFFER port for an AMS to plug into", f.name)
                };
                let on = f.units.last().map(|u| format!("{}.OUT", u.name)).unwrap_or(format!("{buffer}.AMS"));
                Ok(vec![form(format!("{} = {is} on {on}", free("ams")))])
            }
        }
    })())
}

/// The lines `hw ID add` says of an AMS just added: its place in the chain.
pub fn added_line(m: &Machine, name: &str) -> Option<String> {
    let f = fitted(m)?;
    let i = f.units.iter().position(|u| u.name == name)?;
    let u = &f.units[i];
    let place = match i {
        0 => "first in the chain".to_string(),
        _ => format!("chained behind {}", f.units[i - 1].name),
    };
    Some(format!("{}: {} ({}), {place}; on the printer: /dev/oams/{}", u.name, u.model, bays_said(u.bays), u.uid))
}

/// `attach ID cortex-bridge`: the bridge is a part of the hardware file now.
pub fn is_bridge(what: &str) -> bool {
    matches!(what, "cortex-bridge" | "openams-bridge" | "openams")
}

pub fn attach(m: &Machine) -> Result<Value> {
    bail!(
        "the Cortex Bridge is a part of the printer's hardware now: `scribbler hw {0} add-kit {KIT} [ams=ams-2-pro,ams-ht]` adds the bridge, its buffer, \
         the AMS units and a cutter lever (`scribbler hw {0} add openams-bridge` the bridge alone)",
        m.id
    )
}

/// The bays' file the bridge reads at a start ("ams1a pla/E53935/100/bambu:GFA00" a line).
fn bays_text(m: &Machine, f: &Fitted) -> String {
    let mut out = String::new();
    for u in &f.units {
        for b in 0..u.bays {
            out += &format!("{}{} {}\n", u.name, bay_letter(b), spool(m, u, b));
        }
    }
    out
}

fn unit_word(u: &Unit) -> String {
    format!("{}/{}/{}/{}/{}", u.family, u.uid, u.identity, u.name, u.tube.round() as i64)
}

/// The bridge's device: its properties (the file's chain, the spools, its files in the run folder).
fn device(m: &Machine, f: &Fitted, run: &Path) -> Result<Map<String, Value>> {
    let bays = run.join("openams-bays.txt");
    std::fs::write(&bays, bays_text(m, f)).map_err(|e| anyhow!("the Cortex Bridge's bays could not be written ({e})"))?;
    let path = |p: &Path| json!(p.display().to_string());
    let mut d = Map::new();
    d.insert("driver".into(), json!(DRIVER));
    d.insert("id".into(), json!(f.name));
    d.insert("serial".into(), json!(f.serial));
    d.insert("units".into(), json!(f.units.iter().map(unit_word).collect::<Vec<_>>().join(":")));
    d.insert("split-tube".into(), json!(f.split_tube.round() as i64));
    d.insert("buffer-tube".into(), json!(f.buffer_tube.round() as i64));
    d.insert("bays".into(), path(&bays));
    d.insert("tap".into(), path(&run.join("cortex-bridge.tap")));
    // the head the units feed (run/world.feed0, shared with the machine: attach::fit), and how the units were left
    d.insert("feed-link".into(), path(&run.join("world.feed")));
    d.insert("store".into(), path(&m.dir.join(STORE)));
    Ok(d)
}

/// What a start gives the board's emulator: the bridge in the first free USB socket after the chips'.
pub fn start_args(m: &Machine, run: &Path, usb_chips: usize, say: &dyn Fn(&str)) -> Vec<OsString> {
    let Some(f) = fitted(m) else { return Vec::new() };
    let Ok(board) = m.board() else { return Vec::new() };
    let Some((bus, _)) = board.usb_chips() else {
        say("the Cortex Bridge is not plugged in at this start: this printer's board has no USB socket for it");
        return Vec::new();
    };
    let can = board.can_bus().map(|(_, p)| p.to_string());
    let Some(port) = board.usb_sockets_with(&m.meta["settings"]).into_iter().skip(usb_chips).find(|p| Some(p.to_string()) != can) else {
        say("the Cortex Bridge is not plugged in at this start: no USB socket is free");
        return Vec::new();
    };
    let mut d = match device(m, &f, run) {
        Ok(d) => d,
        Err(e) => {
            say(&format!("{e:#}; its bays start empty"));
            return Vec::new();
        }
    };
    d.insert("bus".into(), json!(bus));
    d.insert("port".into(), json!(port));
    let mut line = DRIVER.to_string();
    for (k, v) in d.iter().filter(|(k, _)| *k != "driver") {
        let v = v.as_str().map(str::to_string).unwrap_or_else(|| v.to_string());
        line += &format!(",{k}={}", v.replace(',', ",,"));
    }
    vec!["-device".into(), line.into()]
}

fn pad(m: &Machine) -> Option<crate::qmp::Endpoint> {
    m.endpoints().find("pad-qmp").filter(|_| m.running())
}

/// The running bridge's status (None: the printer is off, or the bridge is not plugged in).
pub fn live(m: &Machine, name: &str) -> Option<Value> {
    let r = ask(&pad(m)?, "qom-get", json!({"path": format!("/machine/peripheral/{name}"), "property": "status"})).ok()?;
    serde_json::from_str(r.as_str()?).ok()
}

fn plug_bridge(m: &Machine, f: &Fitted) -> Result<()> {
    let pad = pad(m).ok_or_else(|| anyhow!("the printer's emulator does not answer"))?;
    let board = m.board()?;
    let (bus, _) = board.usb_chips().ok_or_else(|| anyhow!("this printer's board has no USB socket for it"))?;
    let mut d = device(m, f, &m.run_dir())?;
    d.insert("bus".into(), json!(bus));
    ask(&pad, "device_add", Value::Object(d)).map(|_| ()).map_err(|e| anyhow!("the emulator did not take the Cortex Bridge: {e:#}"))
}

fn unplug_bridge(m: &Machine, name: &str) -> Result<()> {
    let pad = pad(m).ok_or_else(|| anyhow!("the printer's emulator does not answer"))?;
    ask(&pad, "device_del", json!({"id": name}))?;
    for _ in 0..50 {
        if live(m, name).is_none() {
            return Ok(());
        }
        std::thread::sleep(std::time::Duration::from_millis(100));
    }
    bail!("the emulator did not release the Cortex Bridge {name}")
}

fn tell(m: &Machine, name: &str, words: &str) -> Result<()> {
    let pad = pad(m).ok_or_else(|| anyhow!("the printer's emulator does not answer"))?;
    ask(&pad, "qom-set", json!({"path": format!("/machine/peripheral/{name}"), "property": "control", "value": words}))
        .map(|_| ())
        .map_err(|e| anyhow!("the Cortex Bridge: {e:#}"))
}

/// A running printer after its hardware file changed from `old` to `new`: the bridge and the AMS units at the end
/// of its chain plugged in or out now. None: nothing of OpenAMS changed. Else (what was done, whether the change
/// was OpenAMS's parts alone and all of it is live now).
pub fn sync(m: &Machine, old: &str, new: &str) -> Option<(Vec<String>, bool)> {
    let defs = defs_of(&m.dir);
    let (Ok(a), Ok(b)) = (jsonc::parse(old), jsonc::parse(new)) else { return None };
    let empty = Map::new();
    let (pa, pb) = (a.value["parts"].as_object().unwrap_or(&empty), b.value["parts"].as_object().unwrap_or(&empty));
    let mine = |p: &Value| RULES.contains(&rule(&defs, p));
    let changed: Vec<&String> = pa.keys().chain(pb.keys()).filter(|k| pa.get(*k) != pb.get(*k)).collect();
    if !changed.iter().any(|k| pa.get(*k).is_some_and(mine) || pb.get(*k).is_some_and(mine)) {
        return None;
    }
    let (mut ra, mut rb) = (a.value.clone(), b.value.clone());
    ra.as_object_mut().map(|o| o.remove("parts"));
    rb.as_object_mut().map(|o| o.remove("parts"));
    let only = ra == rb && changed.iter().all(|k| pa.get(*k).is_none_or(mine) && pb.get(*k).is_none_or(mine));
    let (before, after) = (fitted_in(pa, &defs, &m.id), fitted_in(pb, &defs, &m.id));
    let mut said = Vec::new();
    let mut whole = only;
    let live_now = before.as_ref().and_then(|f| live(m, &f.name).map(|s| (f.name.clone(), s)));
    match (&live_now, &after) {
        (Some((name, _)), None) => match unplug_bridge(m, name) {
            Ok(()) => said.push("The running printer loses the Cortex Bridge now, as when its USB cable is pulled.".to_string()),
            Err(e) => {
                said.push(format!("{e:#}"));
                whole = false;
            }
        },
        (None, Some(f)) => {
            match plug_bridge(m, f) {
                Ok(()) => {
                    said.push(format!(
                        "The running printer sees it now: the Cortex Bridge is plugged into a free USB socket{}.",
                        if f.units.is_empty() { String::new() } else { format!(", with {} AMS behind it", f.units.len()) }
                    ));
                    // (the head's end of the filament path is made at a start: attach::fit)
                    let desc: Value = std::fs::read(m.run_dir().join("printer.json"))
                        .ok()
                        .and_then(|b| serde_json::from_slice(&b).ok())
                        .unwrap_or(Value::Null);
                    if !desc["feed"]["heads"].as_array().is_some_and(|h| h.contains(&json!(0))) {
                        said.push("Its filament reaches the tool head from the printer's next start: the head's end of the path is made at a start.".to_string());
                        whole = false;
                    }
                }
                Err(e) => {
                    said.push(format!("{e:#}"));
                    whole = false;
                }
            }
        }
        (Some((name, status)), Some(f)) => {
            let running: Vec<(String, String)> = status["units"]
                .as_array()
                .into_iter()
                .flatten()
                .map(|u| (u["name"].as_str().unwrap_or("").to_string(), u["uid"].as_str().unwrap_or("").to_string()))
                .collect();
            let same = running.iter().zip(&f.units).take_while(|((n, uid), u)| *n == u.name && *uid == u.uid).count();
            // the bridge's own figures, and a unit's tube: from the next start
            let b0 = before.as_ref().unwrap();
            if b0.buffer_tube != f.buffer_tube || b0.split_tube != f.split_tube || f.name != *name {
                whole = false;
            }
            if f.units.iter().take(same).zip(&b0.units).any(|(u, v)| u.tube != v.tube) {
                whole = false;
            }
            // the units from the first difference on: unplugged from the end, the new ones plugged in
            for (n, _) in running.iter().skip(same).rev() {
                match tell(m, name, &format!("unplug={n}")) {
                    Ok(()) => {
                        said.push(format!("The running printer loses {n} now, as when its cable is pulled; Klipper reports the lost MCU."))
                    }
                    Err(e) => {
                        said.push(format!("{n} stays plugged in until the next start: {e:#}"));
                        whole = false;
                    }
                }
            }
            let left = live(m, name).and_then(|s| s["units"].as_array().map(Vec::len)).unwrap_or(0);
            if left == same {
                for u in f.units.iter().skip(same) {
                    let mut words = format!("plug={}", unit_word(u));
                    for b in 0..u.bays {
                        words += &format!(" {}{}={}", u.name, bay_letter(b), spool(m, u, b));
                    }
                    match tell(m, name, &words) {
                        Ok(()) => said.push(format!(
                            "The running printer sees {} now: the bridge reports a new AMS, and OpenAMS's relay makes /dev/oams/{}.",
                            u.name, u.uid
                        )),
                        Err(e) => {
                            said.push(format!("{} comes with the next start: {e:#}", u.name));
                            whole = false;
                        }
                    }
                }
            } else if f.units.len() > same {
                whole = false;
            }
        }
        (None, None) => {}
    }
    Some((said, whole))
}

/// Is the word the bridge's ("ams1a=...", "ams2=off", "bridge=on", "bridge_usb=out")?
fn is_word(f: &Fitted, w: &str) -> bool {
    let key = w.split('=').next().unwrap_or("");
    if matches!(key, "bridge" | "buffer" | "bridge_usb") {
        return true;
    }
    // (an AMS the printer does not have is its to refuse)
    let _ = f;
    key.strip_prefix("ams").is_some_and(|r| r.starts_with(|c: char| c.is_ascii_digit()))
}

/// A word as the bridge takes it: lower case, but a Bambu filament code upper case ("ams1a=PLA/e53935/80/bambu:gfa00" ->
/// "ams1a=pla/e53935/80/bambu:GFA00").
fn normalised(w: &str) -> String {
    let w = w.to_lowercase();
    match w.split_once("bambu:") {
        Some((head, code)) => format!("{head}bambu:{}", code.to_uppercase()),
        None => w,
    }
}

/// The person at the printer's words for the bridge and its AMS units (the rest are given back): to the running
/// bridge, and a spool put in or taken out is kept with the printer for its next start.
pub fn control(m: &Machine, words: &str) -> Result<String> {
    let Some(f) = fitted(m) else { return Ok(words.to_string()) };
    let (mine, rest): (Vec<String>, Vec<String>) =
        words.split_whitespace().map(str::to_string).partition(|w| is_word(&f, &w.to_lowercase()));
    if mine.is_empty() {
        return Ok(rest.join(" "));
    }
    let mine: Vec<String> = mine.iter().map(|w| normalised(w)).collect();
    // an AMS this printer does not have
    for w in &mine {
        let key = w.split('=').next().unwrap_or("");
        let digits: String = key.strip_prefix("ams").unwrap_or("").chars().take_while(char::is_ascii_digit).collect();
        if !digits.is_empty() && !f.units.iter().any(|u| u.name == format!("ams{digits}")) {
            bail!(
                "Nothing was changed: {} has no ams{digits} (its AMS units: {})",
                m.id,
                if f.units.is_empty() {
                    "none".to_string()
                } else {
                    f.units.iter().map(|u| u.name.as_str()).collect::<Vec<_>>().join(", ")
                }
            );
        }
    }
    // the bridge's USB cable: pulled and put back by the board's emulator
    let (usb, mine): (Vec<String>, Vec<String>) = mine.into_iter().partition(|w| w.starts_with("bridge_usb="));
    let running = pad(m).is_some();
    for w in &usb {
        if !running {
            bail!("the printer is not running: the bridge's USB cable is plugged in at its start");
        }
        match &w["bridge_usb=".len()..] {
            "out" if live(m, &f.name).is_some() => unplug_bridge(m, &f.name)?,
            "out" => {}
            "in" if live(m, &f.name).is_none() => plug_bridge(m, &f)?,
            "in" => {}
            other => bail!("bridge_usb=out or bridge_usb=in, not \"{other}\""),
        }
    }
    if running && !mine.is_empty() {
        if live(m, &f.name).is_none() {
            bail!("the Cortex Bridge is unplugged (bridge_usb=out): `scribbler control {} bridge_usb=in` plugs it back in", m.id);
        }
        tell(m, &f.name, &mine.join(" "))?;
    }
    // the spools, kept: amsNx=SPOOL|none
    let mut kept = m.meta["openams"]["bays"].as_object().cloned().unwrap_or_default();
    let mut changed = false;
    for w in &mine {
        let Some((key, value)) = w.split_once('=') else { continue };
        let Some(u) = f.units.iter().find(|u| key.len() == u.name.len() + 1 && key.starts_with(&u.name)) else { continue };
        let bay = key.as_bytes()[u.name.len()];
        if !bay.is_ascii_lowercase() || (bay - b'a') as usize >= u.bays || matches!(value, "out" | "in" | "empty" | "jam" | "clog" | "ok") {
            continue;
        }
        kept.insert(key.to_string(), json!(value));
        changed = true;
    }
    if changed {
        let mut fresh = Machine::open(&m.id)?;
        fresh.meta["openams"] = json!({"bays": kept});
        fresh.save()?;
    } else if !running && !mine.is_empty() {
        bail!("the printer is not running: only spools (amsNx=SPOOL or none) can be changed while it is off");
    }
    Ok(rest.join(" "))
}

/// The lines `attach ID` lists for the bridge.
pub fn tree_lines(m: &Machine) -> Vec<String> {
    let Some(f) = fitted(m) else { return Vec::new() };
    let mut out = vec![format!("Cortex Bridge {} (OpenAMS, lab firmware), serial {}: a part of the hardware file", f.name, f.serial)];
    for u in &f.units {
        out.push(format!("  {}  {}  /dev/oams/{}", u.name, u.model, u.uid));
    }
    out
}

pub fn catalogue_lines() -> Vec<String> {
    vec![
        "OpenAMS (the generic Raspberry Pi 3 printer for now): parts of the hardware file, not attachments:".to_string(),
        format!("  `scribbler hw ID add-kit {KIT} [ams=ams-2-pro,ams-ht]`: a Cortex Bridge, its buffer, up to four AMS units and a cutter lever"),
    ]
}

fn colour_name(rgb: &str) -> &'static str {
    match rgb.to_ascii_uppercase().as_str() {
        "E53935" | "FF0000" | "C12E1F" => "red",
        "000000" => "black",
        "FFFFFF" => "white",
        "8E9089" | "808080" => "grey",
        "00AE42" | "2FBF71" => "green",
        "0A2989" | "0000FF" => "blue",
        "F4EE2A" | "FFFF00" => "yellow",
        _ => "",
    }
}

/// A spool word in words: "PLA, E53935 (red), 80 %, Bambu tag GFA00".
fn spool_said(s: &str) -> String {
    if s == "none" {
        return "empty".to_string();
    }
    let p: Vec<&str> = s.split('/').collect();
    let colour = p.get(1).map(|c| {
        let n = colour_name(c);
        if n.is_empty() {
            c.to_ascii_uppercase()
        } else {
            format!("{} ({n})", c.to_ascii_uppercase())
        }
    });
    let tag = match p.get(3) {
        Some(t) => format!("Bambu tag {}", t.strip_prefix("bambu:").unwrap_or("")),
        None => "no tag".to_string(),
    };
    format!("{}  {}  {} %  {tag}", p[0].to_uppercase(), colour.unwrap_or_default(), p.get(2).unwrap_or(&"100"))
}

fn bays_said(n: usize) -> String {
    format!("{n} bay{}", if n == 1 { "" } else { "s" })
}

/// A spool word in a few words: "PLA red, Bambu tag".
fn spool_short(s: &str) -> String {
    if s == "none" {
        return "empty".to_string();
    }
    let p: Vec<&str> = s.split('/').collect();
    let colour =
        p.get(1).map(|c| if colour_name(c).is_empty() { c.to_ascii_uppercase() } else { colour_name(c).to_string() }).unwrap_or_default();
    format!("{} {colour}{}", p[0].to_uppercase(), if p.get(3).is_some() { ", Bambu tag" } else { ", no tag" })
}

const TAG_STATES: [&str; 6] = ["", "no spool", "reading the tag", "no tag", "tag read", "the tag can't be read"];

/// `scribbler ams ID`: the bridge, its buffer and cutter, the units and their bays - as the running bridge reports
/// them, or as the printer will start.
pub fn report(m: &Machine) -> Result<Vec<String>> {
    let f = fitted(m).ok_or_else(|| anyhow!("{} has no Cortex Bridge: `scribbler hw {} add-kit {KIT}` adds one", m.id, m.id))?;
    let st = live(m, &f.name);
    let mut out = vec![format!("Cortex Bridge  {}  1a86:fe11 \"Cortex Bridge\", serial {}, lab firmware", f.name, f.serial)];
    match &st {
        Some(s) => {
            let online =
                s["units"].as_array().map(|a| a.iter().filter(|u| u["online"] == true && u["powered"] == true).count()).unwrap_or(0);
            out.push(format!(
                "  on USB, 24 V {}    OpenAMS's relay: {}",
                if s["power"] == true { "on" } else { "off" },
                match (s["session"] == true, s["spoke"] == true) {
                    (true, true) => format!("connected ({online} AMS reachable)"),
                    (true, false) => "the port is open, nothing said yet".to_string(),
                    _ => "not connected (is OpenAMS installed and its relay running?)".to_string(),
                }
            ));
            let at = s["at_head"].as_u64().unwrap_or(0) as usize;
            let loaded = if at == 0 {
                "nothing at the head".to_string()
            } else {
                let (u, b) = ((at - 1) / 4, (at - 1) % 4);
                format!("loaded: {}{}", f.units.get(u).map(|u| u.name.as_str()).unwrap_or("?"), bay_letter(b))
            };
            out.push(format!(
                "  Buffer {:>3.0} %  (OpenAMS's arrival at 65 %)   {loaded}{}",
                s["buffer"].as_f64().unwrap_or(0.0) * 100.0,
                if s["units"].as_array().into_iter().flatten().any(|u| u["follower"] == true) { "   the AMS follows" } else { "" }
            ));
            out.push(format!("  Cutter {} cut(s) of AMS filament since the bridge was plugged in", s["cuts"].as_u64().unwrap_or(0)));
        }
        None if m.running() => {
            out.push(format!("  unplugged (bridge_usb=out): `scribbler control {} bridge_usb=in` plugs it back in", m.id))
        }
        None => out.push("  the printer is off: as it will start".to_string()),
    }
    out.push(format!(
        "  Tubes: each AMS to the splitter (its own), splitter to buffer {} mm, buffer to head {} mm",
        f.split_tube.round(),
        f.buffer_tube.round()
    ));
    for (i, u) in f.units.iter().enumerate() {
        let su = st.as_ref().and_then(|s| s["units"].as_array()?.iter().find(|x| x["name"] == u.name.as_str()).cloned());
        let state = match &su {
            Some(x) if x["powered"] != true => "cable out (unreachable)".to_string(),
            Some(x) if st.as_ref().is_some_and(|s| s["power"] != true) => {
                format!("no 24 V{}", if x["online"] == true { "" } else { ", offline" })
            }
            Some(x) if x["shutdown"] == true => format!("shut down ({})", x["error"].as_str().unwrap_or("")),
            Some(x) if x["configured"] == true => "online, configured by Klipper".to_string(),
            Some(x) if x["online"] == true => "online".to_string(),
            Some(_) => "offline".to_string(),
            None if st.is_some() => "not plugged in yet (from the next start)".to_string(),
            None => String::new(),
        };
        out.push(format!("  {}  {}  {:<9}  /dev/oams/{}  {}  tube {} mm", i + 1, u.name, u.model, u.uid, state, u.tube.round()));
        for b in 0..u.bays {
            let word = spool(m, u, b);
            let bay = su.as_ref().map(|x| x["bays"][b].clone());
            let mut line = format!("       {}  {}", bay_letter(b), spool_said(&word));
            if let Some(y) = bay {
                if y["present"] == false && word != "none" {
                    line += "   (out of the bay)";
                }
                if let Some(t) = y["state"].as_u64().and_then(|s| TAG_STATES.get(s as usize)).filter(|t| !t.is_empty()) {
                    line += &format!("   the AMS says: {t}");
                }
                line += &format!("   {} % left", y["percent"].as_i64().unwrap_or(0));
                if y["jam"] == true {
                    line += "   STUCK in the AMS";
                }
                if y["clog"] == true {
                    line += "   BLOCKED before the head";
                }
            }
            if let Some(x) = &su {
                if x["out"].as_i64() == Some(b as i64) {
                    line += &format!("   out towards the head ({:.0} mm)", x["tip"].as_f64().unwrap_or(0.0));
                }
            }
            out.push(line);
        }
    }
    if f.units.is_empty() {
        out.push(format!("  no AMS behind it yet: `scribbler hw {} add ams-2-pro` (or ams-1, ams-ht)", m.id));
    }
    Ok(out)
}

/// What the Hardware page shows of the bridge (null: none): the chain as the file has it, and what the running
/// bridge says of the link (only what changes rarely: the page compares what it reads).
/// {"bridge", "serial", "buffer", "running", "plugged" (in the running board's USB), "power" (24 V), "relay":
/// "connected" | "open" (the port is open, nothing said yet) | "none" | "" (off), "spools" (the kit's default per
/// model), "units": [{"name", "model", "is", "family", "uid", "serial", "bays", "tube", "state": "online" |
/// "configured" | "offline" | "unplugged" | "shutdown" | "" (off), "error"}], "max"}
pub fn page(m: &Machine) -> Value {
    let Some(f) = fitted(m) else { return Value::Null };
    let running = m.running();
    let st = if running { live(m, &f.name) } else { None };
    let relay = match &st {
        Some(s) if s["session"] == true && s["spoke"] == true => "connected",
        Some(s) if s["session"] == true => "open",
        Some(_) => "none",
        None => "",
    };
    let units: Vec<Value> = f
        .units
        .iter()
        .map(|u| {
            let su = st.as_ref().and_then(|s| s["units"].as_array()?.iter().find(|x| x["name"] == u.name.as_str()).cloned());
            let state = match &su {
                Some(x) if x["powered"] != true => "unplugged",
                Some(x) if x["shutdown"] == true => "shutdown",
                Some(x) if x["configured"] == true && x["online"] == true => "configured",
                Some(x) if x["online"] == true => "online",
                Some(_) => "offline",
                None if st.is_some() => "next-start",
                None => "",
            };
            json!({"name": u.name, "model": u.model, "is": u.is, "family": u.family, "uid": u.uid, "serial": u.serial,
                   "bays": u.bays, "tube": u.tube, "state": state,
                   "error": su.as_ref().map(|x| x["error"].clone()).unwrap_or(Value::Null),
                   "spools": (0..u.bays).map(|b| spool(m, u, b)).collect::<Vec<_>>()})
        })
        .collect();
    json!({"bridge": f.name, "serial": f.serial, "buffer": f.buffer, "running": running, "plugged": st.is_some(),
           "power": st.as_ref().map(|s| s["power"] == true), "relay": relay, "units": units, "max": MAX_UNITS,
           "buffer_tube": f.buffer_tube, "split_tube": f.split_tube})
}

/// What OpenAMS's oams.cfg calls each AMS on the running printer, from Klipper's own configuration (its [mcu NAME]
/// with serial /dev/oams/<uid>, its [oams NAME] with oams_idx): {"<uid>": {"name", "idx"}}. Its G-code commands
/// name a unit by that number (`OAMS_DRYER_START OAMS=<idx>`). Empty: Klipper does not answer, or has no such units.
pub fn klipper_units(m: &Machine) -> Value {
    let Ok(Some(r)) =
        crate::klippy_socket::call(m, "objects/query", json!({"objects": {"configfile": ["settings"]}}), std::time::Duration::from_secs(3))
    else {
        return json!({});
    };
    let settings = &r["status"]["configfile"]["settings"];
    let mut out = Map::new();
    for (key, sec) in settings.as_object().into_iter().flatten() {
        let Some(name) = key.strip_prefix("oams ") else { continue };
        let mcu = sec["mcu"].as_str().unwrap_or(name);
        let serial = settings[format!("mcu {mcu}")]["serial"].as_str().unwrap_or("");
        if let Some(uid) = serial.strip_prefix("/dev/oams/") {
            out.insert(uid.to_string(), json!({"name": name, "idx": sec["oams_idx"]}));
        }
    }
    Value::Object(out)
}

/// The kit's spools for a model's bays, in a few words ("4 spools of Bambu PLA Basic with tags"), for the Add sheet.
pub fn kit_spools(family: &str) -> String {
    match family {
        "ams_ht" => "1 spool of Bambu PETG Basic, with its tag".to_string(),
        _ => "4 spools of Bambu PLA Basic with tags (red, black, white, grey)".to_string(),
    }
}

/// The "ams" part of `scribbler status ID` (null: no bridge).
pub fn status(m: &Machine) -> Value {
    let Some(f) = fitted(m) else { return Value::Null };
    let mut v = json!({"bridge": f.name, "serial": f.serial, "units": f.units.iter().map(|u| json!({
        "name": u.name, "model": u.model, "uid": u.uid, "serial": u.serial,
        "bays": (0..u.bays).map(|b| spool(m, u, b)).collect::<Vec<_>>()})).collect::<Vec<_>>()});
    if let Some(s) = live(m, &f.name) {
        v["live"] = s;
    }
    v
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
        let serial = new_serial("voron", "ams2", "ams1");
        assert!(serial.starts_with("19F06A") && serial.len() == 15);
        let (uid, identity) = identity_of(&serial);
        assert!(uid.len() == 12 && uid != "000000000000" && uid != "ffffffffffff");
        assert_eq!(identity.len(), 24);
        assert_ne!(identity_of(&new_serial("voron", "ams2", "ams2")).0, uid);
        assert_eq!(serial_of("ams2", "ams1", &json!(serial)), serial);
        assert!(serial_of("ams_ht", "ams1", &json!("")).starts_with("19C06A"));
    }

    #[test]
    fn the_library_agrees() {
        for (word, is, family, _, bays) in MODELS {
            let t = crate::hw::library::get("devices", is).unwrap_or_else(|| panic!("{is}"));
            assert_eq!(t["params"]["family"], family, "{is}");
            assert_eq!(t["params"]["bays"], bays, "{is}");
            assert_eq!(t["netlist"]["rule"], "ams");
            let k = crate::hw::library::get("kits", KIT).unwrap();
            assert_eq!(k["params"]["ams"]["types"][word], is);
        }
    }

    fn defs() -> Defs {
        Defs::library()
    }

    fn parts(chain: &[(&str, &str, &str)]) -> Map<String, Value> {
        let mut p = json!({"cortex_bridge": {"is": "adapter/cortex-bridge", "on": "host.USB"},
                           "ams_buffer": {"is": "filament/ams-buffer", "on": "cortex_bridge.BUFFER", "set": {"tube": 500}},
                           "ams_splitter": {"is": "filament/ams-splitter", "mount": {"body": "frame"}}});
        for (name, is, on) in chain {
            p[*name] = json!({"is": is, "on": on});
        }
        p.as_object().unwrap().clone()
    }

    #[test]
    fn the_chain() {
        // in cable order, whatever the order of the file
        let p = parts(&[
            ("ams2", "unit/bambu-ams-ht", "ams1.OUT"),
            ("ams1", "unit/bambu-ams-2-pro", "ams_buffer.AMS"),
            ("ams3", "unit/bambu-ams-1", "ams2.OUT"),
            ("ams9", "unit/bambu-ams-1", "nowhere.OUT"),
        ]);
        let f = fitted_in(&p, &defs(), "voron").unwrap();
        assert_eq!(f.units.iter().map(|u| u.name.as_str()).collect::<Vec<_>>(), ["ams1", "ams2", "ams3"]);
        assert_eq!((f.units[0].family, f.units[1].bays, f.buffer_tube, f.split_tube), ("ams2", 1, 500.0, 150.0));
        assert_eq!(unit_word(&f.units[1]).split('/').collect::<Vec<_>>()[3..], ["ams2", "1000"]);
        // re-plugged: the same uids, another order
        let q = parts(&[("ams2", "unit/bambu-ams-ht", "ams_buffer.AMS"), ("ams1", "unit/bambu-ams-2-pro", "ams2.OUT")]);
        let g = fitted_in(&q, &defs(), "voron").unwrap();
        assert_eq!(g.units[0].uid, f.units[1].uid);
        assert_eq!(g.units[1].uid, f.units[0].uid);
        assert!(fitted_in(&Map::new(), &defs(), "voron").is_none());
    }

    #[test]
    fn words() {
        let p = parts(&[("ams1", "unit/bambu-ams-2-pro", "ams_buffer.AMS"), ("ams2", "unit/bambu-ams-ht", "ams1.OUT")]);
        let f = fitted_in(&p, &defs(), "voron").unwrap();
        assert!(is_word(&f, "ams1a=pla/ff0000/50") && is_word(&f, "ams2=off") && is_word(&f, "bridge=on") && is_word(&f, "bridge_usb=out"));
        assert!(
            is_word(&f, "ams2_rh=55") && is_word(&f, "buffer=stuck") && is_word(&f, "ams1a=jam") && is_word(&f, "ams1a_tag=unreadable")
        );
        // (an AMS it does not have is its to refuse)
        assert!(is_word(&f, "ams5a=out"));
        assert!(!is_word(&f, "cfs1a=out") && !is_word(&f, "fan0=blocked") && !is_word(&f, "amsx=1"));
        assert_eq!(type_of("ams-2-pro"), Some("unit/bambu-ams-2-pro"));
        assert_eq!(type_of("ams_ht"), Some("unit/bambu-ams-ht"));
        assert!(type_of("ams-3").is_none());
        assert_eq!(spool_said("pla/E53935/80/bambu:GFA00"), "PLA  E53935 (red)  80 %  Bambu tag GFA00");
        assert_eq!(spool_said("petg/00ae42/100"), "PETG  00AE42 (green)  100 %  no tag");
        assert_eq!(normalised("AMS1A=PLA/e53935/80/bambu:gfa00"), "ams1a=pla/e53935/80/bambu:GFA00");
        assert_eq!(normalised("Bridge=OFF"), "bridge=off");
    }
}
