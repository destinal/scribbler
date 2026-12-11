//! Fault injection (F3): what can go wrong with a printer's parts, set on the emulated hardware.
//!
//! Every fault acts on the hardware the emulators model - a thermistor's reading, a heater's
//! power, an end switch or a driver's DIAG line, a probe, a motor's steps, a filament switch, the
//! extruder, the mains - never on Klipper's or the printer's files. The firmware finds out the
//! way it would on a real printer, by its sensors, and nothing here helps it react.
//!
//! - The catalogue (`faults.json`): part types, their kinds, what each acts on and the firmware's
//!   usual reaction. `parts` resolves it against a printer's description: one row per part this
//!   printer has (its heaters, thermistors, fans with a speed signal, end switches or sensorless
//!   DIAG lines, probe, motors, filament switches, extruder, mains).
//! - `set` / `clear`: a fault is a rule in the emulators' shared World (qemu/hw/arm/fault_rules.h),
//!   sent as the control word `faultN=kind=...,part=...` (N: one of 16 places). The emulator
//!   keeps the times exactly in the printer's own time: now, after a time, at a height (checked
//!   at each Z step), for a time, comes and goes (seeded). Layer, progress and Klipper's log are
//!   the run's to watch (`Watch`, ticked by runner.rs): about half a second, and how late each
//!   fired is written down.
//! - The record: the run's `faults.json` (what is set, armed, waiting, cleared) and `faults.log`
//!   (set / armed / fired / cleared, UTC and the printer's time, who set it, Klipper's first
//!   shutdown or error line within 10 s - 120 s for a heater found by how fast it heats - and how long after the fault).
//! - A power cut is the host's: the mains signal first where the printer watches it, the
//!   supply's hold-up time, then every emulator stopped at one moment and quit. Back on is a
//!   normal start; resume is the firmware's own.
//!
//! Faults end when the printer is switched off (the World is new at each start), or when cleared;
//! nothing clears one by itself but its own "for a time".

use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

use crate::machine::Machine;
use crate::qmp::ask;

/// The run's record of its faults, in the run's folder.
pub const STATE: &str = "faults.json";
/// ... and its log, in the run's folder.
pub const LOG: &str = "faults.log";
/// Fault plans, in the printer's folder.
pub const PLANS: &str = "faults";
/// Places for rules in the World (NFAULT, fault_rules.h).
pub const NFAULT: usize = 16;
/// Hot ends besides the first the World carries (NHOTEND_MORE, printer_boards.c): the further heaters' slots start after them.
const NHOTEND_MORE: usize = 3;
/// How long after a fault Klipper's reaction is looked for, for the record.
pub const REACTION_S: f64 = 10.0;
/// ... and for a fault Klipper finds by how fast a heater heats (its verify_heater: 20 s for a hot end, 60 s for a bed,
/// counted from when it heats): this long
pub const REACTION_SLOW_S: f64 = 120.0;

/// ... and for a cable's, a network's or a storage's fault (the next file read, a driver's link check): this long
pub const REACTION_LINK_S: f64 = 60.0;

/// How long the watch waits for Klipper's reaction to this fault.
pub fn reaction_window(f: &Value) -> f64 {
    if f["reaction_usual"].as_str().is_some_and(|r| r.contains("expected rate")) {
        REACTION_SLOW_S
    } else if f["how"].is_string() {
        REACTION_LINK_S
    } else {
        REACTION_S
    }
}

/// The catalogue.
pub fn catalogue() -> &'static Value {
    static CAT: OnceLock<Value> = OnceLock::new();
    CAT.get_or_init(|| serde_json::from_str(include_str!("faults.json")).expect("faults.json"))
}

fn part_type(ty: &str) -> &'static Value {
    catalogue()["parts"].as_array().into_iter().flatten().find(|p| p["type"] == ty).unwrap_or(&Value::Null)
}

fn unix_now() -> f64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0)
}

/// UTC as "2026-12-07T14:02:11.3Z".
pub fn iso(t: f64) -> String {
    crate::crash::iso(t)
}

// ---- the parts of a printer

/// One part of this printer that can fail.
#[derive(Clone, Debug, PartialEq)]
pub struct Part {
    /// its word: "nozzle_thermistor", "x_endstop", "fan1", "power"
    pub name: String,
    /// the catalogue's part type
    pub ty: String,
    /// the emulator's number for it (heater slot, axis, fan, switch); -1 for the host's own (power)
    pub index: i64,
    pub label: String,
    pub group: String,
    /// where it is: its chip, its pin, Klipper's name
    pub footnote: String,
    /// "hotend" for a nozzle's thermistor (off the block applies there only); a drive's kind ("sd", "nand", "usb")
    pub role: String,
    /// what scribbler acts on for the cables, networks and storage (faults_io.rs): the chip's or adapter's
    /// name, the drive's image file; "" for the others
    pub target: String,
}

impl Part {
    pub fn to_json(&self) -> Value {
        let t = part_type(&self.ty);
        let kinds: Vec<Value> = t["kinds"]
            .as_array()
            .into_iter()
            .flatten()
            .filter(|k| k["only"].as_str().is_none_or(|o| o.split(' ').any(|w| w == self.role)))
            .map(|k| {
                let mut k = k.clone();
                if let Some(r) = k["reaction"].as_str() {
                    k["reaction"] = json!(self.words_in(r));
                }
                k
            })
            .collect();
        json!({"name": self.name, "type": self.ty, "label": self.label, "group": self.group, "footnote": self.footnote,
               "acts_on": t["acts_on"], "kinds": kinds, "how": self.how()})
    }

    /// The catalogue's {axis_lc} in a text.
    fn words_in(&self, s: &str) -> String {
        let axis = self.name.split('_').next().unwrap_or("");
        s.replace("{axis_lc}", axis)
    }

    /// How scribbler sets its faults when not as rules in the World: "relay", "usb_chip", "adapter",
    /// "ethernet", "wifi", "storage" (faults_io.rs); "" for the World's.
    pub fn how(&self) -> &'static str {
        part_type(&self.ty)["how"].as_str().unwrap_or("")
    }

    fn kind(&self, id: &str) -> Option<Value> {
        self.to_json()["kinds"].as_array().into_iter().flatten().find(|k| k["id"] == id).cloned()
    }
}

/// "1:PB7" -> (1, "PB7")
fn pin_of(v: &Value) -> Option<(usize, String)> {
    let s = v.as_str()?;
    let (chip, pin) = s.split_once(':')?;
    Some((chip.parse().ok()?, pin.to_string()))
}

fn chip_name(desc: &Value, n: usize) -> String {
    desc["mcus"][n]["name"].as_str().unwrap_or("mcu").to_string()
}

fn on_chip(desc: &Value, pin: &Value) -> String {
    pin_of(pin).map(|(c, p)| format!("chip \"{}\", pin {p}", chip_name(desc, c))).unwrap_or_default()
}

/// A further heater's word: its name in lower case, letters, digits and _ only.
fn word_of(name: &str) -> String {
    let w: String = name.to_lowercase().chars().map(|c| if c.is_ascii_alphanumeric() { c } else { '_' }).collect();
    w.trim_matches('_').to_string()
}

/// The catalogue's group of a part type.
pub fn group_of(ty: &str) -> String {
    part_type(ty)["group"].as_str().unwrap_or("").to_string()
}

fn label_of(ty: &str, name: &str) -> String {
    let t = part_type(ty)["label"].as_str().unwrap_or("{name}").replace("{name}", name);
    let mut c = t.chars();
    c.next().map(|f| f.to_uppercase().collect::<String>() + c.as_str()).unwrap_or_default()
}

/// The parts of a printer, from its description (printer.json), in the catalogue's groups' order.
pub fn parts(desc: &Value) -> Vec<Part> {
    let mut out = Vec::new();
    let mut add = |name: String, ty: &str, index: i64, label: String, footnote: String, role: &str| {
        out.push(Part {
            name,
            ty: ty.to_string(),
            index,
            label,
            group: part_type(ty)["group"].as_str().unwrap_or("").to_string(),
            footnote,
            role: role.to_string(),
            target: String::new(),
        });
    };
    // heaters and their thermistors: the hot end (slot 0), the bed (1), further hot ends (2..), further heaters
    let mut heaters: Vec<(String, String, usize, Value, String, &str)> = Vec::new();
    if desc["hotend"]["pin"].is_string() {
        heaters.push(("nozzle".into(), "Nozzle".into(), 0, desc["hotend"].clone(), "extruder".into(), "hotend"));
    }
    if desc["bed"]["pin"].is_string() {
        heaters.push(("bed".into(), "Bed".into(), 1, desc["bed"].clone(), "heater_bed".into(), "bed"));
    }
    for (i, h) in desc["hotends"].as_array().into_iter().flatten().enumerate().take(NHOTEND_MORE) {
        if h["pin"].is_string() {
            heaters.push((
                format!("nozzle{}", i + 2),
                format!("Nozzle {}", i + 2),
                2 + i,
                h.clone(),
                format!("extruder{}", i + 1),
                "hotend",
            ));
        }
    }
    for (g, h) in desc["heaters"].as_array().into_iter().flatten().enumerate() {
        let name = h["name"].as_str().unwrap_or("heater");
        let kind = if h["role"] == "chamber" { "heater_chamber" } else { "heater_generic" };
        heaters.push((word_of(name), name.to_string(), 2 + NHOTEND_MORE + g, h.clone(), format!("[{kind} {name}]"), "generic"));
    }
    for (word, name, slot, h, klipper, role) in &heaters {
        let adc = h["adc_mcu"].as_u64().map(|c| format!("chip \"{}\", analogue input {}", chip_name(desc, c as usize), h["adc_channel"]));
        add(
            format!("{word}_thermistor"),
            "thermistor",
            *slot as i64,
            label_of("thermistor", name),
            format!("Klipper's {klipper} sensor; {}", adc.unwrap_or_default()),
            role,
        );
        add(
            format!("{word}_heater"),
            "heater",
            *slot as i64,
            label_of("heater", name),
            format!("Klipper's {klipper}; {}", on_chip(desc, &h["pin"])),
            role,
        );
    }
    for (i, f) in desc["fans"].as_array().into_iter().flatten().enumerate() {
        if f["tach"].is_string() {
            let tach = f["tach"].as_str().unwrap_or("");
            add(
                format!("fan{i}"),
                "fan",
                i as i64,
                part_type("fan")["label"].as_str().unwrap_or("Fan {n}").replace("{n}", &i.to_string()).replace("{tach}", tach),
                format!("drive {}; speed signal on {}", f["drive0"].as_str().unwrap_or("?"), on_chip(desc, &f["tach"])),
                "",
            );
        }
    }
    let axes = desc["axes"].as_array().cloned().unwrap_or_default();
    let sensorless = desc["sensorless"] == true;
    for (i, letter) in ["x", "y", "z"].iter().enumerate() {
        let Some(a) = axes.get(i) else { continue };
        let diag = a["driver"].as_i64().and_then(|d| desc["drivers"][d as usize]["diag"].as_str().map(str::to_string));
        let foot = if a["stop"].is_string() {
            Some(format!("end switch on {}", on_chip(desc, &a["stop"])))
        } else if sensorless && i < 2 {
            diag.map(|d| format!("sensorless: the driver's DIAG line {d}"))
        } else {
            None
        };
        if let Some(foot) = foot {
            add(format!("{letter}_endstop"), "endstop", i as i64, format!("{} endstop", letter.to_uppercase()), foot, "");
        }
    }
    let probe = if desc["probe"]["pin"].is_string() {
        Some(("switch", format!("a switch on {}", on_chip(desc, &desc["probe"]["pin"]))))
    } else if desc["touch"]["signal"].is_string() {
        Some(("CR-Touch", format!("its signal on {}", on_chip(desc, &desc["touch"]["signal"]))))
    } else if desc["gauges"].as_array().is_some_and(|g| !g.is_empty()) {
        Some(("strain gauge", format!("{} strain gauge(s)", desc["gauges"].as_array().map_or(0, Vec::len))))
    } else {
        None
    };
    if let Some((what, foot)) = probe {
        add("probe".into(), "probe", 0, format!("Probe ({what})"), foot, "");
    }
    let corexy = desc["corexy"] == true;
    for (i, letter) in ["x", "y", "z"].iter().enumerate() {
        let Some(a) = axes.get(i) else { continue };
        let what = if corexy && i < 2 { format!(" (CoreXY motor {})", if i == 0 { "A" } else { "B" }) } else { String::new() };
        add(
            format!("{letter}_motor"),
            "motor",
            i as i64,
            format!("{} motor{what}", letter.to_uppercase()),
            format!("Klipper's stepper_{letter}; steps on {}", on_chip(desc, &a["step"])),
            "",
        );
    }
    let mut switches: Vec<(usize, Value)> = Vec::new();
    for key in ["held_low", "held_high"] {
        if let Some(o) = desc[key].as_object() {
            for (k, v) in o {
                if let (Ok(n), true) = (k.parse::<usize>(), v.is_string()) {
                    if n < 4 && !switches.iter().any(|(m, _)| *m == n) {
                        switches.push((n, v.clone()));
                    }
                }
            }
        }
    }
    switches.sort_by_key(|(n, _)| *n);
    let has_e = axes.get(3).is_some_and(|a| a["step"].is_string());
    for (n, pin) in &switches {
        let sp = if *n == 0 { String::new() } else { format!(" {n}") };
        let w = if *n == 0 { String::new() } else { n.to_string() };
        add(format!("filament_switch{w}"), "filament_switch", *n as i64, format!("Filament switch{sp}"), on_chip(desc, pin), "");
        if has_e {
            add(format!("spool{w}"), "spool", *n as i64, format!("Spool{sp}"), format!("its switch on {}", on_chip(desc, pin)), "");
        }
    }
    if has_e {
        add("nozzle".into(), "nozzle", 0, "Nozzle".into(), format!("the extruder steps on {}", on_chip(desc, &axes[3]["step"])), "");
    }
    let mains = if desc["mains"]["pin"].is_string() {
        format!("the printer watches the mains on {}", on_chip(desc, &desc["mains"]["pin"]))
    } else {
        "no mains watch: everything simply stops".to_string()
    };
    add("power".into(), "power", -1, "Mains".into(), mains, "");
    out.extend(crate::faults_io::chip_parts(desc));
    sort_parts(&mut out);
    out
}

fn sort_parts(out: &mut [Part]) {
    let groups: Vec<&str> = catalogue()["groups"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    out.sort_by_key(|p| groups.iter().position(|g| *g == p.group).unwrap_or(99));
}

/// The parts of this printer as it is set up: its description's, and those that come from its settings and
/// what is plugged in (the adapters, its network, its drives).
pub fn parts_of(m: &Machine) -> Vec<Part> {
    let mut out = parts(&m.desc());
    out.extend(crate::faults_io::machine_parts(m));
    sort_parts(&mut out);
    out
}

// ---- the words

/// A fault as asked: its part, its kind, the kind's numbers.
#[derive(Clone, Debug, PartialEq)]
pub struct Ask {
    pub part: Part,
    pub kind: String,
    /// the emulator's kind ("" for the host's own: power)
    pub emu: String,
    /// the kind's numbers, by key (a, b, on_ms, every_ms, hold_ms), in the emulator's units
    pub params: Vec<(String, f64)>,
    pub label: String,
    pub reaction: String,
    pub danger: bool,
}

/// Today's control words, as faults: hotend_sensor=open, fanN=blocked, filamentN=out ...
pub fn alias(words: &str) -> String {
    let w = words.trim();
    if let Some(a) = catalogue()["aliases"][w].as_str() {
        return a.to_string();
    }
    if let Some((k, v)) = w.split_once('=') {
        if let Some(n) = k.strip_prefix("fan").filter(|n| n.parse::<u32>().is_ok()) {
            if v == "blocked" {
                return format!("fan{n}=held");
            }
        }
        if let Some(n) = k.strip_prefix("filament").filter(|n| n.parse::<u32>().is_ok()) {
            if v == "out" {
                return format!("filament_switch{}=out", if n == "0" { "" } else { n });
            }
        }
    }
    w.to_string()
}

/// A number with its unit as the catalogue's param wants it: pct "40%" -> 0.4; ms "200ms" | "5s" -> ms; s "30s" -> s; mm "2mm" -> mm.
pub fn number(text: &str, unit: &str) -> Result<f64> {
    let t = text.trim().to_lowercase();
    let (num, suffix) = t.split_at(t.find(|c: char| !(c.is_ascii_digit() || c == '.' || c == '-' || c == '+')).unwrap_or(t.len()));
    let v: f64 = num.parse().map_err(|_| anyhow!("\"{text}\" is not a number"))?;
    let v = match (unit, suffix) {
        ("pct", "%" | "") => v / 100.0,
        ("ms", "ms" | "") => v,
        ("ms", "s") => v * 1000.0,
        ("ms", "min") => v * 60000.0,
        ("s", "s" | "") => v,
        ("s", "ms") => v / 1000.0,
        ("s", "min") => v * 60.0,
        ("mm", "mm" | "") => v,
        ("mm/s2", "" | "mm/s2" | "mm/s^2") => v,
        // one in N: a whole number, at least 1
        ("n", "") if v >= 1.0 && v.fract() == 0.0 => v,
        ("n", "") => bail!("\"{text}\": a whole number, 1 or more"),
        (u, s) => bail!("\"{text}\": {s} is not a unit for {u}"),
    };
    Ok(v)
}

/// "nozzle_thermistor=intermittent:200ms/5s" (or an alias) on this printer's parts.
pub fn parse(parts: &[Part], words: &str) -> Result<Ask> {
    let words = alias(words);
    let (name, rest) = words.split_once('=').ok_or_else(|| anyhow!("\"{words}\": expected PART=KIND, e.g. nozzle_thermistor=open"))?;
    let part = parts.iter().find(|p| p.name == name).ok_or_else(|| {
        anyhow!(
            "this printer has no part \"{name}\"; available parts: {}",
            parts.iter().map(|p| p.name.as_str()).collect::<Vec<_>>().join(", ")
        )
    })?;
    let (kind, args) = rest.split_once(':').unwrap_or((rest, ""));
    let k = part.kind(kind).ok_or_else(|| {
        let ks: Vec<String> =
            part.to_json()["kinds"].as_array().into_iter().flatten().filter_map(|k| k["id"].as_str().map(str::to_string)).collect();
        anyhow!("{} has no fault \"{kind}\"; possible faults: {}", part.name, ks.join(", "))
    })?;
    let specs = k["params"].as_array().cloned().unwrap_or_default();
    let given: Vec<&str> = if args.is_empty() { Vec::new() } else { args.split(['/', '@']).collect() };
    if given.len() > specs.len() {
        bail!("{name}={kind} takes up to {} value(s), got {}", specs.len(), given.len());
    }
    let mut params = Vec::new();
    for (i, s) in specs.iter().enumerate() {
        let unit = s["unit"].as_str().unwrap_or("");
        let key = s["key"].as_str().unwrap_or("a").to_string();
        let v = match given.get(i) {
            Some(g) => number(g, unit)?,
            None => {
                let d = s["default"].as_f64().unwrap_or(0.0);
                if unit == "pct" {
                    d / 100.0
                } else {
                    d
                }
            }
        };
        params.push((key, v));
    }
    Ok(Ask {
        part: part.clone(),
        kind: kind.to_string(),
        emu: k["emu"].as_str().unwrap_or("").to_string(),
        params,
        label: k["label"].as_str().unwrap_or(kind).to_string(),
        reaction: k["reaction"].as_str().unwrap_or("").to_string(),
        danger: k["danger"] == true,
    })
}

/// When a fault comes.
#[derive(Clone, Debug, PartialEq)]
pub enum When {
    Now,
    /// after this many seconds of the printer's time
    After(f64),
    /// when the nozzle first rises past this height, mm (the emulator: to the step)
    Height(f64),
    /// when this layer begins (Moonraker's count: about half a second)
    Layer(u32),
    /// at this progress, 0 to 1
    Progress(f64),
    /// when a line of Klipper's matches
    Log(String),
}

impl When {
    pub fn parse(s: &str) -> Result<When> {
        let s = s.trim();
        if s.is_empty() || s == "now" {
            return Ok(When::Now);
        }
        if let Some(v) = s.strip_prefix("z=") {
            return Ok(When::Height(v.trim_end_matches("mm").parse().map_err(|_| anyhow!("--at z=MM, not \"{s}\""))?));
        }
        if let Some(v) = s.strip_prefix("layer=") {
            return Ok(When::Layer(v.parse().map_err(|_| anyhow!("--at layer=N, not \"{s}\""))?));
        }
        if let Some(v) = s.strip_prefix("progress=") {
            let p = number(v, "pct")?;
            if !(0.0..=1.0).contains(&p) {
                bail!("--at progress=0% to 100%");
            }
            return Ok(When::Progress(p));
        }
        if let Some(v) = s.strip_prefix("log=") {
            regex::Regex::new(v).map_err(|e| anyhow!("--at log=REGEX: {e}"))?;
            return Ok(When::Log(v.to_string()));
        }
        let t = s.strip_prefix('+').unwrap_or(s);
        Ok(When::After(number(t, "s").map_err(|_| anyhow!("--at: now, +30s, z=2.4, layer=5, progress=40% or log=REGEX; not \"{s}\""))?))
    }

    /// The emulator keeps it (exact); else the run's watch (about half a second).
    pub fn in_emulator(&self) -> bool {
        matches!(self, When::Now | When::After(_) | When::Height(_))
    }

    pub fn words(&self) -> String {
        match self {
            When::Now => "now".into(),
            When::After(s) => format!("+{s}s"),
            When::Height(z) => format!("z={z}"),
            When::Layer(l) => format!("layer={l}"),
            When::Progress(p) => format!("progress={}%", (p * 1000.0).round() / 10.0),
            When::Log(r) => format!("log={r}"),
        }
    }
}

/// For how long.
#[derive(Clone, Debug, PartialEq)]
pub enum Span {
    UntilCleared,
    /// seconds of the printer's time
    For(f64),
    /// on for ms of every ms
    ComesAndGoes(f64, f64),
}

impl Span {
    pub fn parse(s: &str) -> Result<Span> {
        let s = s.trim();
        if s.is_empty() || s == "until-cleared" || s == "cleared" {
            return Ok(Span::UntilCleared);
        }
        if let Some(v) = s.strip_prefix("intermittent:").or(s.strip_prefix("comes-and-goes:")) {
            let (on, every) = v.split_once('/').ok_or_else(|| anyhow!("--for intermittent:ON/EVERY, as intermittent:200ms/5s"))?;
            let (on, every) = (number(on, "ms")?, number(every, "ms")?);
            if on <= 0.0 || every <= on {
                bail!("--for intermittent:ON/EVERY: ON must be greater than 0 and less than EVERY");
            }
            return Ok(Span::ComesAndGoes(on, every));
        }
        let t = number(s, "s").map_err(|_| anyhow!("--for: 10s, intermittent:200ms/5s or until-cleared; not \"{s}\""))?;
        if t <= 0.0 {
            bail!("--for: the duration must be greater than 0");
        }
        Ok(Span::For(t))
    }

    pub fn words(&self) -> String {
        match self {
            Span::UntilCleared => "until cleared".into(),
            Span::For(s) => format!("{s}s"),
            Span::ComesAndGoes(on, every) => format!("intermittent:{on}ms/{every}ms"),
        }
    }
}

/// The emulator's control word for a fault: "faultN=kind=...,part=...". `delay_s`: what is left of an "after".
pub fn emu_word(slot: usize, id: u64, a: &Ask, when: &When, span: &Span, seed: u32) -> String {
    let mut v = format!("kind={},part={}", a.emu, a.part.index);
    for (k, x) in &a.params {
        v += &format!(",{k}={x}");
    }
    match when {
        When::After(s) => v += &format!(",delay_ms={}", (s * 1000.0).round()),
        When::Height(z) => v += &format!(",z={z}"),
        _ => {}
    }
    match span {
        Span::For(s) => v += &format!(",for_ms={}", (s * 1000.0).round()),
        Span::ComesAndGoes(on, every) if !a.params.iter().any(|(k, _)| k == "every_ms") => {
            v += &format!(",on_ms={},every_ms={}", on.round(), every.round())
        }
        _ => {}
    }
    v += &format!(",seed={seed},id={id}");
    format!("fault{slot}={v}")
}

// ---- the record

/// The run's faults.json: {"next_id", "faults": [...]}. Read without the lock (a reader of a moment).
pub fn read(run: &Path) -> Value {
    std::fs::read(run.join(STATE)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_else(|| json!({"next_id": 1, "faults": []}))
}

/// Changes the run's record under its lock (the CLI, the window and the run's watch all write it).
fn change<T>(run: &Path, f: impl FnOnce(&mut Value) -> Result<T>) -> Result<T> {
    let lock = run.join(format!("{STATE}.lock"));
    let until = Instant::now() + Duration::from_secs(5);
    loop {
        match std::fs::OpenOptions::new().write(true).create_new(true).open(&lock) {
            Ok(_) => break,
            Err(_) if Instant::now() < until => std::thread::sleep(Duration::from_millis(20)),
            // a lock left by a program that ended in the middle: taken over
            Err(_) => break,
        }
    }
    let mut st = read(run);
    let r = f(&mut st);
    if r.is_ok() {
        let tmp = run.join(format!("{STATE}.new"));
        let _ =
            std::fs::write(&tmp, serde_json::to_vec_pretty(&st).unwrap_or_default()).and_then(|_| std::fs::rename(&tmp, run.join(STATE)));
    }
    let _ = std::fs::remove_file(&lock);
    r
}

/// A line of faults.log: UTC, the printer's time, what happened.
pub fn log(run: &Path, printer_s: Option<f64>, what: &str) {
    let t = printer_s.map(|s| format!("{s:.3}")).unwrap_or_else(|| "-".into());
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(run.join(LOG)) {
        let _ = writeln!(f, "{}  printer {t} s  {what}", iso(unix_now()));
    }
}

/// The emulator's word on its rules (the first chip's status "faults"), with the printer's time.
fn emulator_faults(m: &Machine) -> Option<Value> {
    let name = m.chip_names().into_iter().next().unwrap_or_else(|| "mcu".into());
    let e = m.endpoints().find(&format!("{name}-qmp"))?;
    let v = ask(&e, "qom-get", json!({"path": "/machine", "property": "status"})).ok()?;
    let s: Value = serde_json::from_str(v.as_str()?).ok()?;
    Some(s["faults"].clone())
}

fn printer_s(emu: &Option<Value>) -> Option<f64> {
    emu.as_ref().and_then(|e| e["now_ms"].as_f64()).map(|ms| ms / 1000.0)
}

fn free_slot(st: &Value) -> Option<usize> {
    let used: Vec<u64> = st["faults"]
        .as_array()
        .into_iter()
        .flatten()
        .filter(|f| f["state"] != "cleared" && f["slot"].is_u64())
        .filter_map(|f| f["slot"].as_u64())
        .collect();
    (0..NFAULT).find(|s| !used.contains(&(*s as u64)))
}

/// Sets a fault: on the hardware now (or armed in the emulator for its time or height), or waiting for the run's
/// watch (a layer, a progress, a line of Klipper's). `by`: "window", "cli", "recipe", "run-test", "plan".
pub fn set(m: &Machine, words: &str, at: &str, span: &str, seed: Option<u32>, by: &str) -> Result<Value> {
    set_with(m, words, at, span, seed, by, &Options::default())
}

/// What a fault is set with besides its words and times.
#[derive(Clone, Debug)]
pub struct Options {
    /// a fault that changes the printer's storage (damaged data): a snapshot of the printer first
    pub snapshot: bool,
}

impl Default for Options {
    fn default() -> Options {
        Options { snapshot: true }
    }
}

/// `set` with its options.
pub fn set_with(m: &Machine, words: &str, at: &str, span: &str, seed: Option<u32>, by: &str, o: &Options) -> Result<Value> {
    if !m.running() {
        bail!("the printer is off (faults are cleared at power-off; run a fault plan to set them again)");
    }
    let parts = parts_of(m);
    let words = alias(words);
    let a = parse(&parts, &words)?;
    let when = When::parse(at)?;
    let span = Span::parse(span)?;
    let run = m.run_dir();
    if a.part.ty == "power" {
        return power(m, &a, &when, &span, by);
    }
    if !a.part.how().is_empty() {
        return host_set(m, &a, &words, &when, &span, seed.unwrap_or(1), by, o);
    }
    let seed = seed.unwrap_or(1);
    let emu = emulator_faults(m);
    let record = change(&run, |st| {
        let slot = free_slot(st).ok_or_else(|| anyhow!("the limit of {NFAULT} faults is reached: clear one first"))?;
        let id = st["next_id"].as_u64().unwrap_or(1);
        st["next_id"] = json!(id + 1);
        let word = emu_word(slot, id, &a, &when, &span, seed);
        let state = if when.in_emulator() {
            m.control(&word).with_context(|| format!("the emulator refused {word}"))?;
            if when == When::Now {
                "on"
            } else {
                "armed"
            }
        } else {
            "waiting"
        };
        let r = json!({"id": id, "slot": slot, "words": words,
                       "part": a.part.name, "part_label": a.part.label, "kind": a.kind, "kind_label": a.label, "group": a.part.group,
                       "at": when.words(), "for": span.words(), "seed": seed, "by": by, "set_utc": iso(unix_now()), "set_unix": unix_now(),
                       "set_printer_s": printer_s(&emu), "state": state, "emu": word, "reaction_usual": a.reaction, "danger": a.danger});
        st["faults"].as_array_mut().ok_or_else(|| anyhow!("faults.json"))?.push(r.clone());
        Ok(r)
    })?;
    log(
        &run,
        printer_s(&emu),
        &format!(
            "{} #{} {} at {}, {}, by {} (rule {})",
            if record["state"] == "waiting" {
                "waiting"
            } else if record["state"] == "armed" {
                "armed"
            } else {
                "set"
            },
            record["id"],
            record["words"].as_str().unwrap_or(""),
            when.words(),
            span.words(),
            by,
            record["emu"].as_str().unwrap_or("")
        ),
    );
    Ok(record)
}

/// Clears faults: "all", a fault's number, or a part's word. The emulator's rules go; what a fault did stays (a
/// shifted part, a heater that got hot).
pub fn clear(m: &Machine, which: &str, by: &str) -> Result<Value> {
    let run = m.run_dir();
    let emu = if m.running() { emulator_faults(m) } else { None };
    let which = which.trim();
    let cleared = change(&run, |st| {
        let mut done = Vec::new();
        let mut words = Vec::new();
        for f in st["faults"].as_array_mut().into_iter().flatten() {
            if f["state"] == "cleared" {
                continue;
            }
            let mine = which == "all" || which.is_empty() || f["id"].as_u64().is_some_and(|n| n.to_string() == which) || f["part"] == which;
            if mine {
                if let Some(s) = f["slot"].as_u64() {
                    words.push(format!("fault{s}=clear"));
                }
                let mut was = f.clone();
                was["state_was"] = f["state"].clone();
                f["state"] = json!("cleared");
                f["cleared_utc"] = json!(iso(unix_now()));
                f["cleared_by"] = json!(by);
                was["state"] = json!("cleared");
                done.push(was);
            }
        }
        if which == "all" {
            words = vec!["faults=clear".into()];
        }
        // the cables', networks' and storage's: off on their devices (the relay's by the run's watch)
        for f in done.iter().filter(|f| f["how"].is_string() && f["state_was"] == "on") {
            if m.running() {
                if let Err(e) = crate::faults_io::apply(m, f, false) {
                    log(&run, None, &format!("could not take #{} {} off: {e:#}", f["id"], f["words"].as_str().unwrap_or("")));
                }
            }
        }
        if !words.is_empty() && m.running() {
            m.control(&words.join(" "))?;
        }
        Ok(done)
    })?;
    if cleared.is_empty() && which != "all" {
        bail!("no fault \"{which}\" is set (see scribbler fault ID status)");
    }
    for f in &cleared {
        log(&run, printer_s(&emu), &format!("cleared #{} {} by {by}", f["id"], f["words"].as_str().unwrap_or("")));
    }
    if cleared.is_empty() {
        log(&run, printer_s(&emu), &format!("cleared all by {by}"));
    }
    Ok(json!({"cleared": cleared}))
}

/// What can fail on this printer (works with the printer off too).
pub fn list(m: &Machine) -> Value {
    let p: Vec<Value> = parts_of(m).iter().map(Part::to_json).collect();
    json!({"printer": m.id, "groups": catalogue()["groups"], "parts": p})
}

/// The faults of the run: each with the emulator's word on it (on now, armed, fired, steps lost, the sensor's and the
/// part's temperatures), and the log's last lines.
pub fn status(m: &Machine) -> Value {
    let run = m.run_dir();
    let st = read(&run);
    let emu = if m.running() { emulator_faults(m) } else { None };
    let mut v = summarize(&st, emu.as_ref(), &tail(&run.join(LOG), 40));
    // the devices' word on the cables', networks' and storage's faults that are on
    if m.running() {
        for f in v["on"].as_array_mut().into_iter().flatten().filter(|f| f["how"].is_string()) {
            if let Some(d) = crate::faults_io::live(m, f) {
                f["device"] = d;
            }
        }
    }
    v
}

fn tail(p: &Path, n: usize) -> Vec<String> {
    let t = std::fs::read_to_string(p).unwrap_or_default();
    let lines: Vec<&str> = t.lines().collect();
    lines[lines.len().saturating_sub(n)..].iter().map(|s| s.to_string()).collect()
}

/// The record and the emulator's rules together: {"on": [...], "armed": [...], "waiting": [...], "ended": [...], "log"}.
pub fn summarize(st: &Value, emu: Option<&Value>, log: &[String]) -> Value {
    let rules: Vec<Value> = emu.and_then(|e| e["rules"].as_array().cloned()).unwrap_or_default();
    let (mut on, mut armed, mut waiting, mut ended) = (Vec::new(), Vec::new(), Vec::new(), Vec::new());
    for f in st["faults"].as_array().into_iter().flatten() {
        if f["state"] == "cleared" {
            continue;
        }
        let mut f = f.clone();
        if f["state"] == "waiting" {
            waiting.push(f);
            continue;
        }
        if f["how"].is_string() {
            // the cables', networks' and storage's: the record says it (the run's watch ends a "for a time")
            if f["state"] == "on" {
                on.push(f);
            } else {
                ended.push(f);
            }
            continue;
        }
        let rule = rules.iter().find(|r| r["id"] == f["id"] && r["slot"] == f["slot"]);
        if let Some(r) = rule {
            f["emulator"] = r.clone();
            if r["on"] == true {
                on.push(f);
            } else if r["armed"] == true
                || r["from_ms"].as_f64().zip(emu.and_then(|e| e["now_ms"].as_f64())).is_some_and(|(from, now)| from > now)
            {
                armed.push(f);
            } else if r["every_ms"].is_null() && r["until_ms"].is_number() {
                ended.push(f);
            } else {
                // comes and goes: between bursts
                on.push(f);
            }
        } else if emu.is_some() {
            // not in the emulator: the printer was started again since (faults end with the power)
            ended.push(f);
        } else {
            on.push(f);
        }
    }
    json!({"on": on, "armed": armed, "waiting": waiting, "ended": ended, "log": log})
}

/// For the printer's status (`Machine::status`): "faults" with what is on and armed, from the run's record and the
/// emulator's rules already in the status ("printer"."faults"). Nothing when no fault was ever set in this run.
pub fn add_to_status(s: &mut Value, run: &Path) {
    let st = read(run);
    if st["faults"].as_array().is_none_or(|a| a.is_empty()) {
        return;
    }
    let emu = s["printer"]["faults"].clone();
    let mut v = summarize(&st, if emu.is_object() { Some(&emu) } else { None }, &[]);
    v.as_object_mut().map(|o| o.remove("log"));
    // the latest reaction of Klipper's to a fault (the run's watch writes it into the record)
    let last = st["faults"].as_array().into_iter().flatten().rfind(|f| f["reaction"].is_object()).cloned();
    // Klipper's state as the run's watch saw it last (shutdown, error, ready)
    if st["klippy"].is_object() {
        v["klippy"] = st["klippy"].clone();
    }
    if let Some(r) = last {
        v["reaction"] = json!({"id": r["id"], "words": r["words"], "said": r["reaction"]["said"], "after_s": r["reaction"]["after_s"],
                               "utc": r["reaction"]["utc"], "by": r["reaction"]["by"]});
    }
    s["faults"] = v;
}

// ---- the cables', networks' and storage's (faults_io.rs)

#[allow(clippy::too_many_arguments)]
fn host_set(m: &Machine, a: &Ask, words: &str, when: &When, span: &Span, seed: u32, by: &str, o: &Options) -> Result<Value> {
    let run = m.run_dir();
    if matches!(when, When::Height(_)) {
        bail!("{} cannot be set at a height; use a layer, a progress, a delay or a Klipper log line", a.part.label);
    }
    if matches!(span, Span::ComesAndGoes(..)) {
        bail!("{} cannot come and go by itself here; use --for TIME, or a fault that does (a loose USB plug)", a.part.label);
    }
    let kind = part_type(&a.part.ty)["kinds"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|k| k["id"] == a.kind.as_str())
        .cloned()
        .unwrap_or(Value::Null);
    let damages = kind["changes_storage"] == true;
    let mut snapshot = Value::Null;
    if damages && o.snapshot {
        let name = crate::faults_io::snapshot_before_damage(m)?;
        log(
            &run,
            None,
            &format!(
                "snapshot \"{name}\" taken before {words} (to go back: scribbler restore {} {name} --yes, with the printer off)",
                m.id
            ),
        );
        snapshot = json!(name);
    }
    let emu = emulator_faults(m);
    let params: serde_json::Map<String, Value> = a.params.iter().map(|(k, v)| (k.clone(), json!(v))).collect();
    let now = unix_now();
    let mut r = json!({"words": words, "part": a.part.name, "part_label": a.part.label, "kind": a.kind, "kind_label": a.label,
                       "group": a.part.group, "how": a.part.how(), "target": a.part.target, "role": a.part.role, "params": params,
                       "at": when.words(), "for": span.words(), "for_s": match span { Span::For(s) => json!(s), _ => Value::Null },
                       "seed": seed, "by": by, "set_utc": iso(now), "set_unix": now, "set_printer_s": printer_s(&emu),
                       "state": if *when == When::Now { "on" } else { "waiting" }, "reaction_usual": a.reaction, "danger": a.danger,
                       "reaction_by": kind["reaction_by"].as_str().unwrap_or("klipper"), "snapshot": snapshot});
    if a.part.how() == "wifi" {
        // what the printer had joined: its loss is the reaction
        r["joined_before"] = crate::faults_io::wifi_state(m).map(|w| w["joined"].clone()).unwrap_or(Value::Null);
    }
    if *when == When::Now {
        crate::faults_io::apply(m, &r, true)?;
        r["on_unix"] = json!(now);
    }
    let record = change(&run, |st| {
        let id = st["next_id"].as_u64().unwrap_or(1);
        st["next_id"] = json!(id + 1);
        r["id"] = json!(id);
        st["faults"].as_array_mut().ok_or_else(|| anyhow!("faults.json"))?.push(r.clone());
        Ok(r)
    })?;
    log(
        &run,
        printer_s(&emu),
        &format!(
            "{} #{} {} at {}, {}, by {} ({})",
            if record["state"] == "waiting" { "waiting" } else { "set" },
            record["id"],
            words,
            when.words(),
            span.words(),
            by,
            crate::faults_io::how_words(&record)
        ),
    );
    Ok(record)
}

// ---- a power cut

fn power(m: &Machine, a: &Ask, when: &When, span: &Span, by: &str) -> Result<Value> {
    let hold_ms = a.params.iter().find(|(k, _)| k == "hold_ms").map_or(30.0, |p| p.1);
    let run = m.run_dir();
    // --for: the power comes back after that long (a start of its own); else it stays off
    let back = match span {
        Span::For(s) => Some(*s),
        Span::UntilCleared => None,
        Span::ComesAndGoes(..) => {
            bail!("a power cut cannot be intermittent (brown-outs are not simulated); use --for TIME to restore power once")
        }
    };
    if matches!(when, When::Height(_)) {
        bail!("a power cut cannot be triggered at a height; use a layer, a progress, a delay or a Klipper log line");
    }
    if !matches!(when, When::Now) {
        // a cut at a time, a height, a layer, a progress or a line of Klipper's: the run's watch does it
        let record = change(&run, |st| {
            let id = st["next_id"].as_u64().unwrap_or(1);
            st["next_id"] = json!(id + 1);
            let r = json!({"id": id, "words": format!("power=cut:{hold_ms}ms"), "part": "power", "part_label": "Mains", "kind": "cut",
                           "kind_label": "Cut the power", "group": "Power", "at": when.words(), "for": "until cleared", "by": by,
                           "set_utc": iso(unix_now()), "set_unix": unix_now(), "state": "waiting", "hold_ms": hold_ms, "back_s": back});
            st["faults"].as_array_mut().ok_or_else(|| anyhow!("faults.json"))?.push(r.clone());
            Ok(r)
        })?;
        log(&run, None, &format!("waiting #{} power=cut:{hold_ms}ms at {} by {by}", record["id"], when.words()));
        return Ok(record);
    }
    let r = power_cut(m, hold_ms, by, false)?;
    if let Some(s) = back {
        power_back_later(&m.id, s)?;
    }
    Ok(r)
}

/// The power back after a cut: a start of its own, `secs` later (`scribbler fault ID power-back SECS`), so that
/// neither the window nor the run that ends with the cut waits for it.
pub fn power_back_later(id: &str, secs: f64) -> Result<()> {
    let mut c = std::process::Command::new(crate::paths::cli());
    c.args(["fault", id, "power-back", &format!("{secs}")])
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null());
    crate::detach::spawn(&mut c).context("starting the power's return")?;
    Ok(())
}

/// Cuts the power: the mains signal first (control mains=off, where the printer watches it), the supply's hold-up
/// time in the printer's time, then every emulator stopped at one moment (QMP stop to all, the board's last) and
/// quit. Nothing is synced or unmounted for the printer. `in_run`: called by the run itself (it does not wait for
/// its own end).
pub fn power_cut(m: &Machine, hold_ms: f64, by: &str, in_run: bool) -> Result<Value> {
    let run = m.run_dir();
    let desc = m.desc();
    let emu = emulator_faults(m);
    let t0 = printer_s(&emu);
    let mains = desc["mains"]["pin"].is_string();
    // the monitors opened first, so that the stops follow each other closely
    let mut monitors: Vec<crate::qmp::Qmp> =
        m.endpoints().all_qmp().iter().filter_map(|e| crate::qmp::Qmp::connect(e, Duration::from_secs(3)).ok()).collect();
    if monitors.is_empty() {
        bail!("the printer is not running");
    }
    if mains {
        m.control("mains=off")?;
        // the hold-up time in the printer's own time: its clock asked until it has gone that far
        let until = Instant::now() + Duration::from_secs(10);
        if let Some(t0) = t0 {
            while Instant::now() < until {
                if printer_s(&emulator_faults(m)).is_some_and(|t| t - t0 >= hold_ms / 1000.0) {
                    break;
                }
                std::thread::sleep(Duration::from_millis(2));
            }
        } else {
            std::thread::sleep(Duration::from_secs_f64(hold_ms / 1000.0));
        }
    }
    let t1 = printer_s(&emulator_faults(m));
    let _ = std::fs::write(run.join(crate::runner::STOPPING), b"");
    for q in monitors.iter_mut() {
        let _ = q.cmd("stop", Value::Null);
    }
    log(
        &run,
        t1,
        &format!(
            "power cut by {by}: {}every emulator stopped at once{}",
            if mains { format!("mains signal off, the supply held {hold_ms} ms; ") } else { "no mains watch on this printer; ".into() },
            t0.zip(t1).map(|(a, b)| format!(" ({:.3} s of the printer's time after the mains went)", b - a)).unwrap_or_default()
        ),
    );
    let _ = change(&run, |st| {
        let id = st["next_id"].as_u64().unwrap_or(1);
        st["next_id"] = json!(id + 1);
        st["power_cut"] =
            json!({"utc": iso(unix_now()), "unix": unix_now(), "printer_s": t1, "by": by, "hold_ms": hold_ms, "mains": mains});
        Ok(())
    });
    // the record goes with the run's folder at the next start: kept in the printer's folder too
    let _ = std::fs::write(
        m.dir.join("last-power-cut.json"),
        serde_json::to_vec_pretty(&json!({"utc": iso(unix_now()), "printer_s": t1, "by": by, "hold_ms": hold_ms, "mains": mains}))
            .unwrap_or_default(),
    );
    for q in monitors.iter_mut() {
        let _ = q.cmd("quit", Value::Null);
    }
    if !in_run {
        crate::runner::wait_gone(&m.dir, Duration::from_secs(15));
    }
    Ok(json!({"power": "cut", "printer_s": t1, "hold_ms": hold_ms, "mains": mains}))
}

// ---- a fault plan: a list of faults with their times

/// A plan file: [{"set": "nozzle_thermistor=open", "at": "layer=5", "for": "10s", "seed": 1}, {"clear": "all", "at": "+60s"}].
pub fn plan_read(path: &Path) -> Result<Vec<Value>> {
    let v: Value = serde_json::from_slice(&std::fs::read(path).with_context(|| format!("reading {}", path.display()))?)
        .with_context(|| format!("{} is not JSON", path.display()))?;
    let list =
        v.as_array().cloned().or_else(|| v["faults"].as_array().cloned()).ok_or_else(|| anyhow!("a fault plan must be a JSON list"))?;
    for (i, f) in list.iter().enumerate() {
        if f["set"].as_str().is_none() && f["clear"].as_str().is_none() {
            bail!("{}: step {} has no \"set\" or \"clear\"", path.display(), i + 1);
        }
    }
    Ok(list)
}

/// Checks a plan against a printer's parts without setting anything.
pub fn plan_check(parts: &[Part], list: &[Value]) -> Result<()> {
    for (i, f) in list.iter().enumerate() {
        if let Some(w) = f["set"].as_str() {
            parse(parts, w).with_context(|| format!("step {}", i + 1))?;
            When::parse(f["at"].as_str().unwrap_or("now")).with_context(|| format!("step {}", i + 1))?;
            Span::parse(f["for"].as_str().unwrap_or("")).with_context(|| format!("step {}", i + 1))?;
        }
    }
    Ok(())
}

/// Sets every fault of a plan (a "clear" step with a time is not taken: plans set faults; clear by hand or --for).
pub fn plan_run(m: &Machine, list: &[Value], by: &str) -> Result<Vec<Value>> {
    plan_check(&parts_of(m), list)?;
    let mut out = Vec::new();
    for f in list {
        if let Some(w) = f["set"].as_str() {
            out.push(set(
                m,
                w,
                f["at"].as_str().unwrap_or("now"),
                f["for"].as_str().unwrap_or(""),
                f["seed"].as_u64().map(|s| s as u32),
                by,
            )?);
        } else if let Some(c) = f["clear"].as_str() {
            out.push(clear(m, c, by)?);
        }
    }
    Ok(out)
}

/// The printer's saved plans (its folder's faults/).
pub fn plans(m: &Machine) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(m.dir.join(PLANS))
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.extension().is_some_and(|e| e == "json"))
        .collect();
    v.sort();
    v
}

// ---- the run's watch

/// Klipper's reaction in a state and its message, or a line of its: a shutdown, an error ("!! ...").
/// A line of Klipper's that says something went wrong: "!! ...", a shutdown, or one of Creality's error codes
/// ("// {"code": "key92", "msg": ...}", as the stock K1 family's Klipper says them).
pub fn error_line(text: &str) -> bool {
    let t = text.trim_start_matches("// ").trim();
    t.starts_with("!!") || t.contains("shutdown") || t.contains("Shutdown") || t.starts_with("{\"code\": \"key")
}

/// Whether a line of Klipper's plausibly answers this fault: a shutdown, the fault's usual words, or words of its kind
/// of part. A later error of another cause (a driver's UART timing out after the chip shut down) is not its reaction.
pub fn belongs(f: &Value, said: &str) -> bool {
    let low = said.to_lowercase();
    let usual = f["reaction_usual"].as_str().unwrap_or("").to_lowercase();
    if low.contains("shutdown") || (!usual.is_empty() && low.contains(&usual)) {
        return true;
    }
    let part = f["part"].as_str().unwrap_or("");
    let words: &[&str] = if let Some(how) = f["how"].as_str() {
        match how {
            "relay" | "usb_chip" => &["lost communication", "mcu", "timeout", "serial", "unable to"],
            "adapter" => &["lost communication", "mcu", "can", "timeout", "serial", "unable to"],
            "wifi" | "ethernet" => &["wi-fi", "wifi", "network", "disconnected", "link"],
            "camera" => &["camera", "video", "offline", "disconnected"],
            "storage" => &["error", "i/o", "sd", "file", "read", "write", PAUSED],
            _ => &[],
        }
    } else if part.contains("thermistor") || part.contains("heater") {
        &["adc out of range", "heater", "temp", "extruder", "thermal"]
    } else if part.contains("endstop") {
        &["endstop", "trigger", "homing"]
    } else if part.contains("probe") {
        &["probe", "trigger"]
    } else if part.starts_with("fan") {
        &["fan"]
    } else if part.contains("filament") || part.contains("spool") || part == "nozzle" {
        &["filament", "runout", "extru", "paused"]
    } else {
        &[]
    };
    words.iter().any(|w| low.contains(w))
}

/// Creality's coded words in plain: "{"code": "key516", "msg":"MCU 'mcu' shutdown: ..." -> "MCU 'mcu' shutdown: ... (key516)".
pub fn plain_said(s: &str) -> String {
    let re = regex::Regex::new(r#"^\{"code":\s*"([^"]*)",\s*"msg":\s*"([^"]*)"?"#).expect("a regex");
    match re.captures(s.trim()) {
        Some(c) => format!("{} ({})", c[2].trim(), &c[1]),
        None => s.trim().to_string(),
    }
}

pub fn reaction_of(klippy: Option<&str>, message: &str) -> Option<String> {
    match klippy {
        Some("shutdown" | "error") => Some(message.lines().next().unwrap_or("").trim().to_string()).filter(|s| !s.is_empty()),
        _ => None,
    }
}

/// What the watch needs of the printer, apart from it (a test gives its own).
pub trait Printer {
    /// the job: {"state", "layer", "progress" (%)}
    fn job(&self) -> Option<Value>;
    /// Klipper's lines since `since` (Unix s): (time, text, error)
    fn lines(&self, since: f64) -> Vec<(f64, String, bool)>;
    /// Klipper's state and its message
    fn klipper(&self) -> (Option<String>, String);
    /// the emulator's faults (status "faults")
    fn emulator(&self) -> Option<Value>;
    fn control(&self, words: &str) -> Result<()>;
    fn power_cut(&self, hold_ms: f64, back_s: Option<f64>) -> Result<()>;
    /// A fault on a cable, a network or a storage (faults_io.rs) on its device, or off.
    fn host(&self, _f: &Value, _on: bool) -> Result<()> {
        Ok(())
    }
    /// The run's line faults that are on, for its relay.
    fn relay(&self, _faults: &[Value]) {}
    /// What a device says that is the printer's reaction to a fault of this kind ("Wi-Fi disconnected").
    fn device_said(&self, _f: &Value) -> Option<String> {
        None
    }
}

struct Live(String);

impl Printer for Live {
    fn job(&self) -> Option<Value> {
        let m = Machine::open(&self.0).ok()?;
        if let Some(mk) = crate::tools::moonraker(&m) {
            return mk.job().ok();
        }
        // no Moonraker (a stock K1): Klipper's own print_stats through adb - the layer where the file sets it, no progress
        let ps = crate::tools::adb_print_stats(&m)?;
        let state = if ps["state"] == "printing" { "printing" } else { ps["state"].as_str().unwrap_or("unknown") };
        Some(json!({"state": state, "layer": ps["info"]["current_layer"].as_f64().unwrap_or(0.0), "progress": null}))
    }
    fn lines(&self, since: f64) -> Vec<(f64, String, bool)> {
        let Ok(m) = Machine::open(&self.0) else { return Vec::new() };
        let v = crate::tools::klipper_messages(&m, since).unwrap_or(Value::Null);
        v["messages"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|x| {
                let text = x["message"].as_str().unwrap_or("").to_string();
                (x["time"].as_f64().unwrap_or(0.0), text.clone(), x["error"] == true || error_line(&text))
            })
            .collect()
    }
    fn klipper(&self) -> (Option<String>, String) {
        let Ok(m) = Machine::open(&self.0) else { return (None, String::new()) };
        let s = crate::tools::look(&m);
        (s.klippy, s.klippy_message)
    }
    fn emulator(&self) -> Option<Value> {
        emulator_faults(&Machine::open(&self.0).ok()?)
    }
    fn control(&self, words: &str) -> Result<()> {
        Machine::open(&self.0)?.control(words)
    }
    fn power_cut(&self, hold_ms: f64, back_s: Option<f64>) -> Result<()> {
        power_cut(&Machine::open(&self.0)?, hold_ms, "the run (its time came)", true)?;
        if let Some(s) = back_s {
            power_back_later(&self.0, s)?;
        }
        Ok(())
    }
    fn host(&self, f: &Value, on: bool) -> Result<()> {
        crate::faults_io::apply(&Machine::open(&self.0)?, f, on)
    }
    fn relay(&self, faults: &[Value]) {
        crate::faults_io::sync_relay(faults);
    }
    fn device_said(&self, f: &Value) -> Option<String> {
        crate::faults_io::device_said(&Machine::open(&self.0).ok()?, f)
    }
}

/// The longest the watch waits for Klipper while the part of a heater's or thermistor's fault still heats up, s.
pub const REACTION_HEATING_MAX_S: f64 = 900.0;

/// A rise of the part's temperature that counts as still heating, in this long (°C, s).
const HEATING_RISE_C: f64 = 0.5;
const HEATING_QUIET_S: f64 = 10.0;

/// Ticked by the run (runner.rs, every 200 ms, beside the crash watch): fires the faults that wait for a layer, a
/// progress or a line of Klipper's; writes down armed faults that fired in the emulator; and for 10 s after each fault
/// came, Klipper's first shutdown or error line and how long after.
pub struct Watch {
    run: PathBuf,
    printer: Box<dyn Printer + Send>,
    last: Instant,
    since: f64,
    started: bool,
    /// when Klipper's state was last written down (every 2 s while there are faults)
    klippy_at: f64,
    /// a heater's or thermistor's fault: the part's temperature when it last rose, and when (Unix s) - the watch
    /// waits for Klipper as long as the part still heats up (a heater stuck on reaches max_temp minutes later)
    heating: std::collections::HashMap<u64, (f64, f64)>,
}

impl Watch {
    /// Whether the part of this fault (a heater's or a thermistor's: the emulator says its temperature) has risen
    /// in the last HEATING_QUIET_S - Klipper's max_temp or its heating checks still to come - within
    /// REACTION_HEATING_MAX_S of the fault.
    fn still_heating(&mut self, f: &Value, rules: &[Value], came: f64, now: f64) -> bool {
        let id = f["id"].as_u64().unwrap_or(0);
        let Some(c) = rules.iter().find(|r| r["id"] == f["id"] && r["slot"] == f["slot"]).and_then(|r| r["part_c"].as_f64()) else {
            return false;
        };
        if now - came > REACTION_HEATING_MAX_S {
            return false;
        }
        let e = self.heating.entry(id).or_insert((c, now));
        if c >= e.0 + HEATING_RISE_C {
            *e = (c, now);
        }
        now - e.1 < HEATING_QUIET_S
    }

    pub fn new(m: &Machine, run: &Path) -> Watch {
        Watch::with(run, Box::new(Live(m.id.clone())))
    }

    pub fn with(run: &Path, printer: Box<dyn Printer + Send>) -> Watch {
        Watch {
            run: run.to_path_buf(),
            printer,
            last: Instant::now() - Duration::from_secs(10),
            since: 0.0,
            started: false,
            klippy_at: 0.0,
            heating: std::collections::HashMap::new(),
        }
    }

    /// Looks about twice a second, and only while the run has faults.
    pub fn tick(&mut self) {
        if self.last.elapsed() < Duration::from_millis(450) {
            return;
        }
        self.last = Instant::now();
        let _ = self.look(unix_now());
    }

    /// One look at `now` (Unix s). Returns what it wrote to the log.
    pub fn look(&mut self, now: f64) -> Vec<String> {
        let began = Instant::now();
        let st = read(&self.run);
        let faults: Vec<Value> = st["faults"].as_array().cloned().unwrap_or_default();
        self.printer.relay(&faults);
        let live: Vec<&Value> = faults.iter().filter(|f| f["state"] != "cleared").collect();
        if live.is_empty() {
            return Vec::new();
        }
        let mut said = Vec::new();
        let waiting: Vec<&Value> = live.iter().copied().filter(|f| f["state"] == "waiting").collect();
        let need_job = waiting.iter().any(|f| f["at"].as_str().is_some_and(|a| a.starts_with("layer=") || a.starts_with("progress=")));
        let need_lines = waiting.iter().any(|f| f["at"].as_str().is_some_and(|a| a.starts_with("log=")))
            || live.iter().any(|f| f["state"] != "waiting" && f["reaction"].is_null() && f["reaction_over"].is_null());
        let job = if need_job { self.printer.job() } else { None };
        if !self.started {
            // Klipper's lines from the first look on
            self.since = now - 1.0;
            self.started = true;
        }
        let lines = if need_lines { self.printer.lines(self.since) } else { Vec::new() };
        if let Some(l) = lines.iter().map(|l| l.0).fold(None, |a: Option<f64>, t| Some(a.map_or(t, |a| a.max(t)))) {
            self.since = self.since.max(l);
        }
        let emu = if live.iter().any(|f| f["state"] != "waiting") || !waiting.is_empty() { self.printer.emulator() } else { None };
        let pt = printer_s(&emu);
        // the faults that wait: their moment
        for f in &waiting {
            let at = When::parse(f["at"].as_str().unwrap_or("")).unwrap_or(When::Now);
            let due = match &at {
                When::Layer(n) => job.as_ref().is_some_and(|j| j["state"] == "printing" && j["layer"].as_f64().unwrap_or(0.0) >= *n as f64),
                When::Progress(p) => {
                    job.as_ref().is_some_and(|j| j["state"] == "printing" && j["progress"].as_f64().unwrap_or(0.0) >= p * 100.0)
                }
                When::Log(r) => regex::Regex::new(r).is_ok_and(|re| lines.iter().any(|(_, t, _)| re.is_match(t))),
                When::After(s) => now - f["set_unix"].as_f64().unwrap_or(now) >= *s,
                When::Now => true,
                When::Height(_) => false,
            };
            if !due {
                continue;
            }
            let id = f["id"].clone();
            let (state, word) = if f["part"] == "power" {
                let hold = f["hold_ms"].as_f64().unwrap_or(30.0);
                let msg = format!("fired #{id} {} ({}; checked about twice a second)", f["words"].as_str().unwrap_or(""), at.words());
                log(&self.run, pt, &msg);
                said.push(msg);
                let _ = change(&self.run, |st| {
                    for g in st["faults"].as_array_mut().into_iter().flatten() {
                        if g["id"] == id {
                            g["state"] = json!("fired");
                            g["fired_utc"] = json!(iso(now));
                        }
                    }
                    Ok(())
                });
                let _ = self.printer.power_cut(hold, f["back_s"].as_f64());
                return said;
            } else {
                // the rule as set, now (its own "for a time" from now)
                let w = f["emu"].as_str().unwrap_or("").to_string();
                ("on", w)
            };
            let ok = if f["how"].is_string() { self.printer.host(f, true) } else { self.printer.control(&word) };
            let msg = match &ok {
                Ok(()) => format!(
                    "fired #{id} {} ({}: checked about twice a second; {:.1} s after it was set)",
                    f["words"].as_str().unwrap_or(""),
                    at.words(),
                    now - f["set_unix"].as_f64().unwrap_or(now)
                ),
                Err(e) => format!("could not fire #{id} {}: {e:#}", f["words"].as_str().unwrap_or("")),
            };
            log(&self.run, pt, &msg);
            said.push(msg);
            let _ = change(&self.run, |st| {
                for g in st["faults"].as_array_mut().into_iter().flatten() {
                    if g["id"] == id && g["state"] == "waiting" {
                        g["state"] = json!(if ok.is_ok() { state } else { "failed" });
                        g["on_unix"] = json!(now);
                        g["fired_utc"] = json!(iso(now));
                    }
                }
                Ok(())
            });
        }
        // armed in the emulator, fired there: written down once
        let rules: Vec<Value> = emu.as_ref().and_then(|e| e["rules"].as_array().cloned()).unwrap_or_default();
        for f in live.iter().filter(|f| f["state"] == "armed") {
            let Some(r) = rules.iter().find(|r| r["id"] == f["id"] && r["slot"] == f["slot"]) else { continue };
            if r["on"] == true || r["fired_ms"].is_number() {
                let msg = format!(
                    "fired #{} {} ({}; in the emulator{})",
                    f["id"],
                    f["words"].as_str().unwrap_or(""),
                    f["at"].as_str().unwrap_or(""),
                    r["fired_ms"].as_f64().map(|ms| format!(", at the printer's {:.3} s, to the step", ms / 1000.0)).unwrap_or_default()
                );
                log(&self.run, r["fired_ms"].as_f64().map(|ms| ms / 1000.0).or(pt), &msg);
                said.push(msg);
                let id = f["id"].clone();
                let _ = change(&self.run, |st| {
                    for g in st["faults"].as_array_mut().into_iter().flatten() {
                        if g["id"] == id && g["state"] == "armed" {
                            g["state"] = json!("on");
                            g["on_unix"] = json!(now);
                            g["fired_utc"] = json!(iso(now));
                        }
                    }
                    Ok(())
                });
            }
        }
        // the cables', networks' and storage's "for a time": over
        for f in live.iter().filter(|f| f["how"].is_string() && f["state"] == "on") {
            let (Some(for_s), Some(on)) = (f["for_s"].as_f64(), f["on_unix"].as_f64()) else { continue };
            if now - on < for_s {
                continue;
            }
            let ok = self.printer.host(f, false);
            let msg = match &ok {
                Ok(()) => {
                    format!("ended #{} {} after {for_s} s (checked about twice a second)", f["id"], f["words"].as_str().unwrap_or(""))
                }
                Err(e) => format!("could not end #{} {}: {e:#}", f["id"], f["words"].as_str().unwrap_or("")),
            };
            log(&self.run, pt, &msg);
            said.push(msg);
            let id = f["id"].clone();
            let _ = change(&self.run, |st| {
                for g in st["faults"].as_array_mut().into_iter().flatten() {
                    if g["id"] == id && g["state"] == "on" {
                        g["state"] = json!("ended");
                        g["ended_utc"] = json!(iso(now));
                    }
                }
                Ok(())
            });
        }
        if live.iter().any(|f| f["how"] == "relay") {
            let st = read(&self.run);
            self.printer.relay(st["faults"].as_array().map(Vec::as_slice).unwrap_or(&[]));
        }
        // Klipper's reaction: within reaction_window() of a fault coming
        let st = read(&self.run);
        let pending: Vec<Value> = st["faults"]
            .as_array()
            .into_iter()
            .flatten()
            .filter(|f| f["state"] == "on" && f["reaction"].is_null() && f["reaction_over"].is_null())
            .cloned()
            .collect();
        if !pending.is_empty() {
            let (klippy, message) = self.printer.klipper();
            let mut errors: Vec<(f64, String)> = lines
                .iter()
                .filter(|(_, _, e)| *e)
                .map(|(t, s, _)| {
                    (*t, s.trim().trim_start_matches("// ").trim_start_matches("!! ").lines().next().unwrap_or("").to_string())
                })
                .collect();
            // a pause is a reaction too: Klipper's filament sensor pauses the print and says so only in its log file
            if self.printer.job().is_some_and(|j| j["state"] == "paused") {
                errors.push((now, PAUSED.to_string()));
            }
            // the printer's devices' own word (its Wi-Fi has left the network)
            let mut devices: Vec<String> = Vec::new();
            for f in pending.iter().filter(|f| f["how"].is_string()) {
                if let Some(s) = self.printer.device_said(f) {
                    if !errors.iter().any(|(_, e)| *e == s) {
                        // (at the time it was seen: a look can take seconds on a busy computer, its Klipper's state read over adb)
                        errors.push((now + began.elapsed().as_secs_f64(), s.clone()));
                        devices.push(s);
                    }
                }
            }
            for f in pending {
                let came = f["on_unix"].as_f64().or(f["set_unix"].as_f64()).unwrap_or(now);
                // (Klipper's own line first, at its own time; its state's message can be a later one's) - only one that
                // plausibly answers this fault; others are written down as "also"
                let after_it: Vec<&(f64, String)> = errors.iter().filter(|(t, _)| *t >= came - 0.5).collect();
                let said_now = after_it
                    .iter()
                    .find(|(_, s)| belongs(&f, s))
                    .map(|(t, s)| (*t, s.clone()))
                    .or_else(|| reaction_of(klippy.as_deref(), &message).filter(|s| belongs(&f, s)).map(|s| (now, s)));
                for (t, s) in after_it.iter().filter(|(_, s)| !belongs(&f, s)) {
                    log(
                        &self.run,
                        pt,
                        &format!("also from Klipper, {:.1} s after #{} (unrelated to it): \"{s}\"", (t - came).max(0.0), f["id"]),
                    );
                }
                let id = f["id"].clone();
                if let Some((t, s)) = said_now.map(|(t, s)| (t, plain_said(&s))) {
                    let after = (t - came).max(0.0);
                    let who = if devices.contains(&s) { "the printer" } else { "Klipper" };
                    let msg = format!(
                        "reaction to #{id} {}: {who} said \"{s}\", {after:.1} s after the fault",
                        f["words"].as_str().unwrap_or("")
                    );
                    log(&self.run, pt, &msg);
                    said.push(msg);
                    let _ = change(&self.run, |st| {
                        for g in st["faults"].as_array_mut().into_iter().flatten() {
                            if g["id"] == id {
                                g["reaction"] = json!({"said": s, "after_s": (after * 10.0).round() / 10.0, "utc": iso(t), "by": if who == "Klipper" { "klipper" } else { "printer" }});
                            }
                        }
                        Ok(())
                    });
                } else if now - came > reaction_window(&f) && !self.still_heating(&f, &rules, came, now) {
                    let msg = format!(
                        "no reaction from Klipper to #{id} {} within {:.0} s{}",
                        f["words"].as_str().unwrap_or(""),
                        now - came,
                        if self.heating.contains_key(&f["id"].as_u64().unwrap_or(0)) { " (the part had stopped heating up)" } else { "" }
                    );
                    log(&self.run, pt, &msg);
                    said.push(msg);
                    let _ = change(&self.run, |st| {
                        for g in st["faults"].as_array_mut().into_iter().flatten() {
                            if g["id"] == id {
                                g["reaction_over"] = json!(true);
                            }
                        }
                        Ok(())
                    });
                }
            }
        }
        // Klipper's state, for the window (a printer without Moonraker says it nowhere else): "klippy" in the record
        if now - self.klippy_at >= 2.0 {
            self.klippy_at = now;
            let (state, message) = self.printer.klipper();
            let k = json!({"state": state, "message": message.lines().next().unwrap_or("").trim()});
            if read(&self.run)["klippy"] != k {
                let _ = change(&self.run, |st| {
                    st["klippy"] = k.clone();
                    Ok(())
                });
            }
        }
        said
    }
}

// ---- run-test: did the firmware catch it?

/// run-test's faults and what it expects: `--fault "WORDS --at WHEN --for TIME"` (any number), `--faults PLAN`,
/// `--expect TEXT` (a regular expression, case ignored; "usual": the catalogue's reaction), `--within TIME`.
#[derive(Clone, Debug, Default)]
pub struct TestFaults {
    pub faults: Vec<Value>,
    pub expect: Option<String>,
    pub within: f64,
}

/// "nozzle_thermistor=open --at layer=2 --for 10s --seed 3" -> a plan step.
pub fn fault_line(s: &str) -> Result<Value> {
    let mut it = s.split_whitespace();
    let words = it.next().ok_or_else(|| anyhow!("--fault \"PART=KIND [--at WHEN] [--for TIME] [--seed N]\""))?;
    let mut step = json!({"set": words});
    while let Some(k) = it.next() {
        let v = it.next().ok_or_else(|| anyhow!("--fault: {k} needs a value"))?;
        match k {
            "--at" => step["at"] = json!(v),
            "--for" => step["for"] = json!(v),
            "--seed" => step["seed"] = json!(v.parse::<u32>().map_err(|_| anyhow!("--seed N"))?),
            _ => bail!("--fault: {k}? (--at, --for, --seed)"),
        }
    }
    Ok(step)
}

/// The verdict of a run-test with --expect, looked at each second of the print.
#[derive(Clone, Debug, PartialEq)]
pub enum Caught {
    Waiting,
    /// the firmware said it: the words, how long after the fault came
    Caught(String, f64),
    /// nothing within the time
    Missed(f64),
}

/// The expected words in Klipper's lines or its state message, after the first fault came (`came`: Unix s).
/// What the watch and run-test write down when the print pauses after a fault.
pub const PAUSED: &str = "print paused";

pub fn caught(expect: &str, within: f64, came: Option<f64>, now: f64, lines: &[(f64, String)], state_message: &str) -> Caught {
    let Some(came) = came else { return Caught::Waiting };
    let re = regex::RegexBuilder::new(expect).case_insensitive(true).build().ok();
    let hit = |t: &str| re.as_ref().map_or_else(|| t.to_lowercase().contains(&expect.to_lowercase()), |r| r.is_match(t));
    if let Some((t, l)) = lines.iter().find(|(t, l)| *t >= came - 0.5 && hit(l)) {
        return Caught::Caught(l.trim().to_string(), (t - came).max(0.0));
    }
    if !state_message.is_empty() && hit(state_message) {
        return Caught::Caught(state_message.lines().next().unwrap_or("").trim().to_string(), (now - came).max(0.0));
    }
    if now - came > within {
        return Caught::Missed(within);
    }
    Caught::Waiting
}

/// When the first of the run's faults came (set now, or fired): Unix s.
pub fn first_on(run: &Path, since: f64) -> Option<f64> {
    read(run)["faults"]
        .as_array()
        .into_iter()
        .flatten()
        .filter(|f| f["set_unix"].as_f64().is_some_and(|t| t >= since - 1.0))
        .filter(|f| f["state"] == "on" || f["state"] == "fired" || f["state"] == "cleared" && f["on_unix"].is_number())
        .filter_map(|f| f["on_unix"].as_f64().or(if f["at"] == "now" { f["set_unix"].as_f64() } else { None }))
        .fold(None, |a: Option<f64>, t| Some(a.map_or(t, |a| a.min(t))))
}

/// run-test's look at its faults, each second of the print: sets them once the print has begun (`start`), then
/// whether the firmware said what was expected within the time after the first one came (`step`).
pub struct TestWatch {
    pub t: TestFaults,
    expect: Option<String>,
    began: f64,
    since: f64,
    lines: Vec<(f64, String)>,
    pub verdict: Option<Caught>,
}

impl TestWatch {
    pub fn new(t: &TestFaults) -> TestWatch {
        TestWatch { t: t.clone(), expect: None, began: 0.0, since: 0.0, lines: Vec::new(), verdict: None }
    }

    /// Sets the faults (by "run-test"); what was refused, as errors.
    pub fn start(&mut self, m: &Machine, say: &mut dyn FnMut(&str)) -> Vec<String> {
        self.began = unix_now();
        self.since = self.began - 1.0;
        let parts = parts_of(m);
        self.expect = match self.t.expect.as_deref() {
            Some("usual") => usual(&parts, &self.t.faults),
            e => e.map(str::to_string),
        };
        let mut errors = Vec::new();
        for f in &self.t.faults {
            let r = if let Some(w) = f["set"].as_str() {
                say(&format!(
                    "fault: {w} at {}{}",
                    f["at"].as_str().unwrap_or("now"),
                    f["for"].as_str().map(|x| format!(" for {x}")).unwrap_or_default()
                ));
                set(
                    m,
                    w,
                    f["at"].as_str().unwrap_or("now"),
                    f["for"].as_str().unwrap_or(""),
                    f["seed"].as_u64().map(|s| s as u32),
                    "run-test",
                )
            } else {
                clear(m, f["clear"].as_str().unwrap_or("all"), "run-test")
            };
            if let Err(e) = r {
                errors.push(format!("fault {}: {e:#}", f["set"].as_str().or(f["clear"].as_str()).unwrap_or("")));
            }
        }
        if self.t.expect.is_some() && self.expect.is_none() {
            errors.push("--expect usual: the fault has no usual reaction of the firmware's (give the words)".into());
        }
        errors
    }

    /// The verdict so far (Waiting without --expect); `state_message`: Klipper's word on its state.
    pub fn step(&mut self, m: &Machine, state_message: &str) -> Caught {
        let Some(expect) = self.expect.clone() else { return Caught::Waiting };
        if let Some(v) = &self.verdict {
            return v.clone();
        }
        let now = unix_now();
        if let Ok(v) = crate::tools::klipper_messages(m, self.since) {
            for x in v["messages"].as_array().into_iter().flatten() {
                let t = x["time"].as_f64().unwrap_or(now);
                self.since = self.since.max(t);
                self.lines.push((t, x["message"].as_str().unwrap_or("").to_string()));
            }
        }
        if !self.lines.iter().any(|(_, l)| l == PAUSED) && Live(m.id.clone()).job().is_some_and(|j| j["state"] == "paused") {
            self.lines.push((now, PAUSED.to_string()));
        }
        // the printer's devices' own word on a cable's, a network's or a storage's fault (its Wi-Fi has left the network)
        for f in read(&m.run_dir())["faults"].as_array().into_iter().flatten().filter(|f| f["how"].is_string() && f["state"] == "on") {
            if let Some(said) = crate::faults_io::device_said(m, f) {
                if !self.lines.iter().any(|(_, l)| *l == said) {
                    self.lines.push((now, said));
                }
            }
        }
        let v = caught(&expect, self.t.within, first_on(&m.run_dir(), self.began), now, &self.lines, state_message);
        if v != Caught::Waiting {
            self.verdict = Some(v.clone());
        }
        v
    }

    /// The result's words: {"expect", "within_s", "verdict", "said", "after_s"}; and the state that ends the test, if
    /// this decides it.
    pub fn result(&self) -> (Value, Option<&'static str>) {
        let Some(expect) = &self.expect else { return (Value::Null, None) };
        match &self.verdict {
            Some(Caught::Caught(said, after)) => (
                json!({"expect": expect, "within_s": self.t.within, "verdict": "caught", "said": said, "after_s": (after * 10.0).round() / 10.0}),
                Some("fault-caught"),
            ),
            Some(Caught::Missed(w)) => {
                (json!({"expect": expect, "within_s": w, "verdict": "missed", "said": Value::Null}), Some("fault-missed"))
            }
            _ => (
                json!({"expect": expect, "within_s": self.t.within, "verdict": "missed", "said": Value::Null,
                       "why": "the print ended before the firmware said it (or before the fault came)"}),
                Some("fault-missed"),
            ),
        }
    }
}

/// The usual reaction of the plan's first fault (for --expect usual).
pub fn usual(parts: &[Part], faults: &[Value]) -> Option<String> {
    faults.iter().filter_map(|f| f["set"].as_str()).find_map(|w| parse(parts, w).ok()).map(|a| a.reaction).filter(|r| !r.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{Arc, Mutex};

    fn k1c() -> Value {
        json!({"mcus": [{"name": "mcu"}, {"name": "nozzle"}, {"name": "bed"}], "corexy": true, "sensorless": true,
               "axes": [{"step": "0:PC2", "stop": null, "driver": 0}, {"step": "0:PB8", "stop": null, "driver": 1},
                        {"step": "0:PB6", "stop": null, "driver": 2}, {"step": "1:PB10", "stop": null, "driver": 3}],
               "drivers": [{"diag": "0:PB12"}, {"diag": "0:PB13"}, {"diag": "0:PB14"}, {"diag": null}],
               "hotend": {"pin": "1:PB7", "adc_mcu": 1, "adc_channel": 0}, "bed": {"pin": "0:PB10", "adc_mcu": 0, "adc_channel": 14},
               "gauges": [{"clock": "2:PA5"}], "held_low": {"0": "0:PC15", "1": "1:PA10"},
               "fans": [{"drive0": "1:PB5", "tach": "1:PB4"}, {"drive0": "0:PB2", "tach": "0:PC6"}, {"drive0": "0:PB3", "tach": null}]})
    }

    fn names(d: &Value) -> Vec<String> {
        parts(d).into_iter().map(|p| p.name).collect()
    }

    #[test]
    fn a_k1c_has_these_parts() {
        let n = names(&k1c());
        for want in [
            "nozzle_thermistor",
            "nozzle_heater",
            "bed_thermistor",
            "bed_heater",
            "fan0",
            "fan1",
            "x_endstop",
            "y_endstop",
            "probe",
            "x_motor",
            "z_motor",
            "filament_switch",
            "filament_switch1",
            "spool",
            "nozzle",
            "power",
        ] {
            assert!(n.contains(&want.to_string()), "{want} missing from {n:?}");
        }
        assert!(!n.contains(&"fan2".to_string()), "a fan without a speed signal cannot be seen to stop");
        assert!(!n.contains(&"z_endstop".to_string()), "the K1C homes Z on its gauges");
        // the groups in the catalogue's order
        let g: Vec<String> = parts(&k1c()).into_iter().map(|p| p.group).collect();
        assert_eq!(g.first().map(String::as_str), Some("Temperature"));
        assert_eq!(g.last().map(String::as_str), Some("Power"));
        let p = parts(&k1c());
        let probe = p.iter().find(|p| p.name == "probe").unwrap();
        assert_eq!(probe.label, "Probe (strain gauge)");
        let x = p.iter().find(|p| p.name == "x_endstop").unwrap();
        assert!(x.footnote.contains("DIAG"), "{}", x.footnote);
        let t = p.iter().find(|p| p.name == "nozzle_thermistor").unwrap();
        assert!(t.footnote.contains("chip \"nozzle\""), "{}", t.footnote);
    }

    #[test]
    fn further_heaters_and_hot_ends_take_their_slots() {
        let d = json!({"mcus": [{"name": "mcu"}], "hotend": {"pin": "0:PA1"}, "bed": {"pin": "0:PA2"},
                       "hotends": [{"pin": "0:PA3"}, {"pin": "0:PA4"}],
                       "heaters": [{"name": "Chamber Heater", "pin": "0:PA5", "role": "chamber"}],
                       "axes": [{"step": "0:PB1", "stop": "0:PC1"}, {"step": "0:PB2", "stop": "0:PC2"}, {"step": "0:PB3", "stop": "0:PC3"}],
                       "probe": {"pin": "0:PC4"}});
        let p = parts(&d);
        let slot = |n: &str| p.iter().find(|x| x.name == n).map(|x| x.index);
        assert_eq!(slot("nozzle3_heater"), Some(3));
        assert_eq!(slot("chamber_heater_heater"), Some(5), "after the World's three further hot ends");
        assert_eq!(slot("z_endstop"), Some(2));
        assert!(p.iter().any(|x| x.label == "Probe (switch)"));
        // off the block only for a hot end
        let a = parse(&p, "bed_thermistor=off_block");
        assert!(a.is_err());
        assert!(parse(&p, "nozzle2_thermistor=off_block").is_ok());
    }

    #[test]
    fn words_parse_with_their_numbers_and_defaults() {
        let p = parts(&k1c());
        let a = parse(&p, "nozzle_heater=weak:40%").unwrap();
        assert_eq!((a.emu.as_str(), a.params.clone()), ("heater_weak", vec![("a".to_string(), 0.4)]));
        let a = parse(&p, "nozzle_heater=weak").unwrap();
        assert_eq!(a.params, vec![("a".to_string(), 0.5)]);
        let a = parse(&p, "x_motor=slip:2%@8000").unwrap();
        assert_eq!(a.params, vec![("a".to_string(), 0.02), ("b".to_string(), 8000.0)]);
        let a = parse(&p, "x_motor=skip:2mm").unwrap();
        assert_eq!(a.params, vec![("a".to_string(), 2.0)]);
        let a = parse(&p, "nozzle_thermistor=intermittent:200ms/5s").unwrap();
        assert_eq!(a.params, vec![("on_ms".to_string(), 200.0), ("every_ms".to_string(), 5000.0)]);
        assert_eq!(a.emu, "thermistor_open");
        assert!(parse(&p, "nozzle_heater=melted").unwrap_err().to_string().contains("weak"));
        assert!(parse(&p, "toaster=open").unwrap_err().to_string().contains("nozzle_thermistor"));
        assert!(parse(&p, "x_motor=skip:2parsecs").is_err());
        // today's control words still mean the same
        assert_eq!(parse(&p, "hotend_sensor=open").unwrap().part.name, "nozzle_thermistor");
        assert_eq!(parse(&p, "bed_heater=dead").unwrap().emu, "heater_dead");
        assert_eq!(parse(&p, "fan1=blocked").unwrap().emu, "fan_held");
        assert_eq!(parse(&p, "filament1=out").unwrap().part.name, "filament_switch1");
        assert_eq!(parse(&p, "filament0=out").unwrap().part.name, "filament_switch");
        // the reaction with the axis' letter
        assert_eq!(parse(&p, "x_endstop=never").unwrap().reaction, "No trigger on x after full movement");
    }

    #[test]
    fn only_a_plausible_line_is_a_faults_reaction() {
        let f = json!({"part": "bed_thermistor", "kind": "short", "reaction_usual": "ADC out of range"});
        assert!(belongs(&f, "{\"code\": \"key516\", \"msg\":\"MCU 'mcu' shutdown: ADC out of range heater_bed_temp:11407.42"));
        assert!(!belongs(&f, "{\"code\": \"key294\", \"msg\": \"Timeout on wait for '3' response\", \"values\":[\"tmcuart_response\"]}"));
        let e = json!({"part": "x_endstop", "kind": "stuck", "reaction_usual": "Endstop x still triggered after retract"});
        assert!(belongs(&e, "Endstop x still triggered after retract"));
        assert!(!belongs(&e, "Move out of range: 0.000 0.000 -1.000"));
    }

    #[test]
    fn creality_codes_in_plain() {
        assert_eq!(
            plain_said("{\"code\": \"key516\", \"msg\":\"MCU 'mcu' shutdown: ADC out of range heater_bed_temp:11407.42"),
            "MCU 'mcu' shutdown: ADC out of range heater_bed_temp:11407.42 (key516)"
        );
        assert_eq!(plain_said("MCU 'nozzle' shutdown: ADC out of range"), "MCU 'nozzle' shutdown: ADC out of range");
    }

    #[test]
    fn klippers_error_lines() {
        assert!(error_line("!! Move out of range: 0.000 0.000 -1.000 [0.000]"));
        assert!(error_line("// {\"code\": \"key516\", \"msg\":\"MCU 'mcu' shutdown: ADC out of range heater_bed_temp:11407.42"));
        assert!(error_line("{\"code\": \"key294\", \"msg\": \"Timeout on wait for '3' response\"}"));
        assert!(!error_line("// Klipper state: Ready"));
        assert!(!error_line("ok"));
    }

    #[test]
    fn times_and_spans() {
        assert_eq!(When::parse("now").unwrap(), When::Now);
        assert_eq!(When::parse("+30s").unwrap(), When::After(30.0));
        assert_eq!(When::parse("2min").unwrap(), When::After(120.0));
        assert_eq!(When::parse("z=2.4").unwrap(), When::Height(2.4));
        assert_eq!(When::parse("layer=5").unwrap(), When::Layer(5));
        assert_eq!(When::parse("progress=40%").unwrap(), When::Progress(0.4));
        assert_eq!(When::parse("log=Move out of range").unwrap(), When::Log("Move out of range".into()));
        assert!(When::parse("log=(").is_err());
        assert!(When::parse("tomorrow").is_err());
        assert!(When::Height(1.0).in_emulator() && !When::Layer(1).in_emulator());
        assert_eq!(Span::parse("").unwrap(), Span::UntilCleared);
        assert_eq!(Span::parse("10s").unwrap(), Span::For(10.0));
        assert_eq!(Span::parse("intermittent:200ms/5s").unwrap(), Span::ComesAndGoes(200.0, 5000.0));
        assert!(Span::parse("intermittent:5s/200ms").is_err());
    }

    #[test]
    fn the_emulator_word() {
        let p = parts(&k1c());
        let a = parse(&p, "nozzle_thermistor=short").unwrap();
        assert_eq!(emu_word(3, 7, &a, &When::Now, &Span::UntilCleared, 1), "fault3=kind=thermistor_short,part=0,seed=1,id=7");
        assert_eq!(
            emu_word(0, 1, &a, &When::After(30.0), &Span::For(10.0), 5),
            "fault0=kind=thermistor_short,part=0,delay_ms=30000,for_ms=10000,seed=5,id=1"
        );
        let a = parse(&p, "x_motor=skip:2mm").unwrap();
        assert_eq!(emu_word(1, 2, &a, &When::Height(2.4), &Span::UntilCleared, 1), "fault1=kind=motor_skip,part=0,a=2,z=2.4,seed=1,id=2");
        let a = parse(&p, "bed_thermistor=open").unwrap();
        assert_eq!(
            emu_word(1, 2, &a, &When::Now, &Span::ComesAndGoes(200.0, 5000.0), 9),
            "fault1=kind=thermistor_open,part=1,on_ms=200,every_ms=5000,seed=9,id=2"
        );
        // its own bursts win over --for intermittent
        let a = parse(&p, "bed_thermistor=intermittent").unwrap();
        assert!(emu_word(1, 2, &a, &When::Now, &Span::ComesAndGoes(1.0, 2.0), 9).matches("every_ms").count() == 1);
    }

    #[test]
    fn plans_are_checked_against_the_parts() {
        let p = parts(&k1c());
        let ok = vec![json!({"set": "x_motor=skip:2mm", "at": "layer=5"}), json!({"clear": "all"})];
        assert!(plan_check(&p, &ok).is_ok());
        let bad = vec![json!({"set": "x_motor=skip:2mm", "at": "yesterday"})];
        assert!(plan_check(&p, &bad).unwrap_err().to_string().contains("step 1"));
        assert_eq!(
            fault_line("nozzle_thermistor=open --at layer=2 --for 10s").unwrap(),
            json!({"set": "nozzle_thermistor=open", "at": "layer=2", "for": "10s"})
        );
        assert!(fault_line("nozzle_thermistor=open --when 2").is_err());
        assert_eq!(usual(&p, &ok), None);
        assert_eq!(usual(&p, &[json!({"set": "nozzle_thermistor=open"})]).as_deref(), Some("ADC out of range"));
    }

    #[test]
    fn caught_or_missed() {
        let lines = vec![(100.0, "Klipper state: Ready".to_string()), (105.3, "MCU 'nozzle' shutdown: ADC out of range".to_string())];
        assert_eq!(caught("adc out of range", 10.0, None, 200.0, &lines, ""), Caught::Waiting);
        assert!(
            matches!(caught("ADC out of range", 10.0, Some(105.0), 106.0, &lines, ""), Caught::Caught(ref l, a) if *l == lines[1].1 && (a - 0.3).abs() < 1e-6)
        );
        assert_eq!(caught("not heating", 10.0, Some(105.0), 110.0, &lines, ""), Caught::Waiting);
        assert_eq!(caught("not heating", 10.0, Some(105.0), 116.0, &lines, ""), Caught::Missed(10.0));
        // the state message counts too; a line before the fault does not
        assert!(matches!(
            caught("heater extruder not heating", 60.0, Some(105.0), 130.0, &[], "Heater extruder not heating at expected rate\nOnce..."),
            Caught::Caught(..)
        ));
        assert_eq!(caught("Ready", 10.0, Some(105.0), 106.0, &lines, ""), Caught::Waiting);
    }

    #[derive(Default)]
    struct Fake {
        job: Mutex<Value>,
        lines: Mutex<Vec<(f64, String, bool)>>,
        klipper: Mutex<(Option<String>, String)>,
        emu: Mutex<Option<Value>>,
        sent: Mutex<Vec<String>>,
        cuts: Mutex<u32>,
        /// the cables', networks' and storage's faults put on (id, on)
        host: Mutex<Vec<(u64, bool)>>,
        device: Mutex<Option<String>>,
    }

    struct Shared(Arc<Fake>);

    impl Printer for Shared {
        fn job(&self) -> Option<Value> {
            Some(self.0.job.lock().unwrap().clone())
        }
        fn lines(&self, since: f64) -> Vec<(f64, String, bool)> {
            self.0.lines.lock().unwrap().iter().filter(|l| l.0 > since).cloned().collect()
        }
        fn klipper(&self) -> (Option<String>, String) {
            self.0.klipper.lock().unwrap().clone()
        }
        fn emulator(&self) -> Option<Value> {
            self.0.emu.lock().unwrap().clone()
        }
        fn control(&self, words: &str) -> Result<()> {
            self.0.sent.lock().unwrap().push(words.to_string());
            Ok(())
        }
        fn power_cut(&self, _hold_ms: f64, _back_s: Option<f64>) -> Result<()> {
            *self.0.cuts.lock().unwrap() += 1;
            Ok(())
        }
        fn host(&self, f: &Value, on: bool) -> Result<()> {
            self.0.host.lock().unwrap().push((f["id"].as_u64().unwrap_or(0), on));
            Ok(())
        }
        fn device_said(&self, _f: &Value) -> Option<String> {
            self.0.device.lock().unwrap().clone()
        }
    }

    fn run_dir(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("scribbler-faults-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_pause_after_a_runout_is_its_reaction() {
        let run = run_dir("pause");
        let fake = Arc::new(Fake::default());
        *fake.job.lock().unwrap() = json!({"state": "printing", "layer": 3, "progress": null});
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(&json!({"next_id": 2, "faults": [{"id": 1, "slot": 0, "words": "spool=runout:50mm", "part": "spool",
                "at": "now", "state": "on", "set_unix": 1000.0, "on_unix": 1000.0, "reaction_usual": "print paused",
                "emu": "fault0=kind=filament_runout,part=0,a=50,seed=1,id=1"}]}))
            .unwrap(),
        )
        .unwrap();
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        assert!(w.look(1003.0).iter().all(|s| !s.contains("reaction")));
        *fake.job.lock().unwrap() = json!({"state": "paused", "layer": 3, "progress": null});
        let said = w.look(1004.0);
        assert!(said.iter().any(|s| s.contains("Klipper said \"print paused\", 4.0 s after")), "{said:?}");
        // and run-test's verdict on the same words
        let lines = vec![(1004.0, PAUSED.to_string())];
        assert_eq!(caught("print paused", 300.0, Some(1000.0), 1005.0, &lines, "Printer is ready"), Caught::Caught(PAUSED.into(), 4.0));
    }

    #[test]
    fn the_watch_fires_at_the_layer_and_writes_klippers_reaction() {
        let run = run_dir("layer");
        let fake = Arc::new(Fake::default());
        *fake.job.lock().unwrap() = json!({"state": "printing", "layer": 3, "progress": 10});
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(
                &json!({"next_id": 2, "faults": [{"id": 1, "slot": 0, "words": "nozzle_thermistor=open", "part": "nozzle_thermistor",
                "at": "layer=5", "state": "waiting", "set_unix": 1000.0, "emu": "fault0=kind=thermistor_open,part=0,seed=1,id=1"}]}),
            )
            .unwrap(),
        )
        .unwrap();
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        assert!(w.look(1010.0).is_empty(), "layer 3: not yet");
        assert!(fake.sent.lock().unwrap().is_empty());
        *fake.job.lock().unwrap() = json!({"state": "printing", "layer": 5, "progress": 12});
        let said = w.look(1020.0);
        assert!(said[0].starts_with("fired #1 nozzle_thermistor=open (layer=5"), "{said:?}");
        assert_eq!(*fake.sent.lock().unwrap(), vec!["fault0=kind=thermistor_open,part=0,seed=1,id=1".to_string()]);
        assert_eq!(read(&run)["faults"][0]["state"], "on");
        // Klipper shuts down 0.4 s later
        fake.lines.lock().unwrap().push((1020.4, "!! MCU 'nozzle' shutdown: ADC out of range".into(), true));
        let said = w.look(1021.0);
        assert!(said.iter().any(|s| s.contains("Klipper said \"MCU 'nozzle' shutdown: ADC out of range\", 0.4 s after")), "{said:?}");
        assert_eq!(read(&run)["faults"][0]["reaction"]["after_s"], 0.4);
        // once only
        assert!(w.look(1022.0).is_empty());
        let log = std::fs::read_to_string(run.join(LOG)).unwrap();
        assert_eq!(log.lines().count(), 2, "{log}");
        let _ = std::fs::remove_dir_all(&run);
    }

    #[test]
    fn the_watch_says_when_klipper_did_not_react() {
        let run = run_dir("quiet");
        let fake = Arc::new(Fake::default());
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(&json!({"next_id": 2, "faults": [{"id": 1, "slot": 0, "words": "x_motor=skip:2mm", "part": "x_motor",
                "at": "now", "state": "on", "set_unix": 1000.0}]}))
            .unwrap(),
        )
        .unwrap();
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        assert!(w.look(1005.0).is_empty());
        let said = w.look(1011.0);
        assert!(said[0].contains("no reaction from Klipper to #1"), "{said:?}");
        assert!(w.look(1012.0).is_empty());
        let _ = std::fs::remove_dir_all(&run);
    }

    #[test]
    fn the_watch_writes_down_a_height_that_fired_in_the_emulator_and_cuts_the_power_at_its_layer() {
        let run = run_dir("armed");
        let fake = Arc::new(Fake::default());
        *fake.emu.lock().unwrap() = Some(
            json!({"now_ms": 5000.0, "rules": [{"slot": 0, "id": 1, "kind": "motor_skip", "on": true, "armed": false, "fired_ms": 4200.0}]}),
        );
        *fake.job.lock().unwrap() = json!({"state": "printing", "layer": 12, "progress": 30});
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(&json!({"next_id": 3, "faults": [
                {"id": 1, "slot": 0, "words": "x_motor=skip:2mm", "part": "x_motor", "at": "z=2.4", "state": "armed", "set_unix": 1000.0},
                {"id": 2, "words": "power=cut:30ms", "part": "power", "at": "layer=12", "state": "waiting", "set_unix": 1000.0, "hold_ms": 30.0}]}))
            .unwrap(),
        )
        .unwrap();
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        let said = w.look(1030.0);
        assert!(said.iter().any(|s| s.starts_with("fired #2 power=cut:30ms")), "{said:?}");
        assert_eq!(*fake.cuts.lock().unwrap(), 1);
        let said = w.look(1031.0);
        assert!(said.iter().any(|s| s.contains("fired #1 x_motor=skip:2mm (z=2.4; in the emulator, at the printer's 4.200 s")), "{said:?}");
        let st = read(&run);
        assert_eq!(st["faults"][0]["state"], "on");
        assert_eq!(st["faults"][1]["state"], "fired");
        let _ = std::fs::remove_dir_all(&run);
    }

    #[test]
    fn the_summary_sorts_by_the_emulators_word() {
        let st = json!({"faults": [
            {"id": 1, "slot": 0, "state": "on"}, {"id": 2, "slot": 1, "state": "armed"}, {"id": 3, "state": "waiting"},
            {"id": 4, "slot": 2, "state": "on"}, {"id": 5, "slot": 3, "state": "cleared"}]});
        let emu = json!({"now_ms": 10000.0, "rules": [
            {"slot": 0, "id": 1, "on": true}, {"slot": 1, "id": 2, "on": false, "armed": true},
            {"slot": 2, "id": 4, "on": false, "armed": false, "from_ms": 0.0, "until_ms": 5000.0}]});
        let s = summarize(&st, Some(&emu), &[]);
        let ids = |k: &str| s[k].as_array().unwrap().iter().map(|f| f["id"].as_u64().unwrap()).collect::<Vec<_>>();
        assert_eq!(ids("on"), vec![1]);
        assert_eq!(ids("armed"), vec![2]);
        assert_eq!(ids("waiting"), vec![3]);
        assert_eq!(ids("ended"), vec![4]);
        // the printer started again since: the emulator has none of them
        let s = summarize(&st, Some(&json!({"now_ms": 1.0, "rules": []})), &[]);
        assert_eq!(s["on"].as_array().unwrap().len(), 0);
    }

    #[test]
    fn numbers_with_units() {
        assert_eq!(number("40%", "pct").unwrap(), 0.4);
        assert_eq!(number("5s", "ms").unwrap(), 5000.0);
        assert_eq!(number("200", "ms").unwrap(), 200.0);
        assert_eq!(number("1.5min", "s").unwrap(), 90.0);
        assert!(number("abc", "mm").is_err());
        assert!(number("3kg", "mm").is_err());
    }

    #[test]
    fn chips_on_a_uart_have_a_line_and_chips_on_usb_a_cable() {
        let d = json!({"mcus": [{"name": "mcu", "serial": "/dev/ttyS1"}, {"name": "Nozzle MCU", "serial": "/dev/ttyACM0"},
                                {"name": "toolhead", "serial": "/dev/serial/by-id/usb-Klipper_stm32-if00"}, {"name": "can0", "canbus_uuid": "x"}],
                       "core": {"name": "core", "serial": "/dev/ttyS2"}});
        let p = parts(&d);
        let get = |n: &str| p.iter().find(|x| x.name == n).cloned();
        let line = get("mcu_line").expect("a line");
        assert_eq!(
            (line.ty.as_str(), line.target.as_str(), line.how(), line.group.as_str()),
            ("chip_line", "mcu", "relay", "Cables and networks")
        );
        assert_eq!(get("nozzle_mcu_usb").map(|x| x.target), Some("Nozzle MCU".to_string()));
        assert!(get("toolhead_usb").is_some());
        assert!(get("core_line").is_some(), "the SoC's own core is on a UART too");
        assert!(!p.iter().any(|x| x.target == "can0"), "no line of scribbler's for a chip on CAN");
        // noise takes a number; a cable's loose plug two
        let a = parse(&p, "mcu_line=noise:500").unwrap();
        assert_eq!(a.params, vec![("every".to_string(), 500.0)]);
        let a = parse(&p, "toolhead_usb=flaky:200ms/3s").unwrap();
        assert_eq!(a.params, vec![("on_ms".to_string(), 200.0), ("every_ms".to_string(), 3000.0)]);
        // the groups stay in the catalogue's order: cables and networks after the power
        let g: Vec<String> = p.iter().map(|x| x.group.clone()).collect();
        assert_eq!(g.last().map(String::as_str), Some("Cables and networks"));
        assert!(g.iter().position(|x| x == "Power") < g.iter().position(|x| x == "Cables and networks"));
    }

    #[test]
    fn a_drive_offers_the_kinds_of_its_role() {
        let drive = |role: &str| Part {
            name: "storage".into(),
            ty: "storage".into(),
            index: -1,
            label: "Storage".into(),
            group: group_of("storage"),
            footnote: String::new(),
            role: role.into(),
            target: "disk.img".into(),
        };
        let kinds = |role: &str| -> Vec<String> {
            drive(role).to_json()["kinds"].as_array().unwrap().iter().map(|k| k["id"].as_str().unwrap().to_string()).collect()
        };
        assert!(kinds("sd").contains(&"slow".to_string()) && kinds("usb").contains(&"slow".to_string()));
        assert!(!kinds("nand").contains(&"slow".to_string()), "the NAND model has no busy state to show");
        assert!(kinds("nand").contains(&"damaged".to_string()));
        assert_eq!(group_of("storage"), "Storage");
    }

    #[test]
    fn the_watch_puts_a_cable_fault_on_at_its_layer_and_takes_it_off_after_its_time() {
        let run = run_dir("host");
        let fake = Arc::new(Fake::default());
        *fake.job.lock().unwrap() = json!({"state": "printing", "layer": 1, "progress": null});
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(&json!({"next_id": 3, "faults": [
                {"id": 1, "words": "ethernet=pulled", "part": "ethernet", "kind": "pulled", "how": "ethernet", "target": "", "at": "layer=2",
                 "for": "10s", "for_s": 10.0, "state": "waiting", "set_unix": 1000.0, "reaction_usual": ""},
                {"id": 2, "words": "wifi=gone", "part": "wifi", "kind": "gone", "how": "wifi", "target": "", "at": "now",
                 "for": "until cleared", "state": "on", "set_unix": 1000.0, "on_unix": 1000.0, "reaction_usual": "Wi-Fi disconnected",
                 "joined_before": "scribbler"}]}))
            .unwrap(),
        )
        .unwrap();
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        w.look(1001.0);
        assert!(fake.host.lock().unwrap().is_empty(), "not at layer 2 yet");
        assert!(fake.sent.lock().unwrap().is_empty(), "nothing goes to the World for these");
        *fake.job.lock().unwrap() = json!({"state": "printing", "layer": 2, "progress": null});
        *fake.device.lock().unwrap() = Some("Wi-Fi disconnected (bcm43430 left \"scribbler\")".into());
        let said = w.look(1003.0);
        assert_eq!(*fake.host.lock().unwrap(), vec![(1, true)]);
        assert!(said.iter().any(|s| s.contains("reaction to #2") && s.contains("Wi-Fi disconnected")), "{said:?}");
        let st = read(&run);
        assert_eq!(st["faults"][0]["state"], "on");
        assert_eq!(st["faults"][0]["on_unix"], 1003.0);
        let s = summarize(&st, Some(&json!({"now_ms": 1.0, "rules": []})), &[]);
        assert_eq!(s["on"].as_array().unwrap().len(), 2, "the record says it, not the emulator's rules");
        // its ten seconds over
        w.look(1009.0);
        assert_eq!(fake.host.lock().unwrap().len(), 1);
        let said = w.look(1013.5);
        assert_eq!(*fake.host.lock().unwrap(), vec![(1, true), (1, false)]);
        assert!(said.iter().any(|s| s.starts_with("ended #1 ethernet=pulled")), "{said:?}");
        let st = read(&run);
        assert_eq!(st["faults"][0]["state"], "ended");
        assert_eq!(summarize(&st, None, &[])["ended"][0]["id"], 1);
    }

    #[test]
    fn reactions_that_belong_to_the_new_kinds() {
        let line = json!({"how": "relay", "part": "nozzle_line", "reaction_usual": ""});
        assert!(belongs(&line, "Lost communication with MCU 'nozzle'"));
        assert!(!belongs(&line, "Heater extruder not heating at expected rate"));
        let sd = json!({"how": "storage", "part": "storage", "reaction_usual": ""});
        assert!(belongs(&sd, PAUSED) && belongs(&sd, "virtual_sdcard: Unable to read file"));
        assert_eq!(reaction_window(&sd), REACTION_LINK_S);
    }

    #[test]
    fn the_watch_waits_while_a_stuck_heater_still_heats_up() {
        let run = run_dir("heating");
        let fake = Arc::new(Fake::default());
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(
                &json!({"next_id": 2, "faults": [{"id": 1, "slot": 0, "words": "nozzle_heater=stuck_on", "part": "nozzle_heater",
                "at": "now", "state": "on", "set_unix": 1000.0, "on_unix": 1000.0, "reaction_usual": "ADC out of range",
                "emu": "fault0=kind=heater_stuck_on,part=0,seed=1,id=1"}]}),
            )
            .unwrap(),
        )
        .unwrap();
        let rule = |c: f64| json!({"now_ms": 1.0, "rules": [{"slot": 0, "id": 1, "on": true, "part_c": c}]});
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        // heating up for two minutes: no "no reaction" yet
        for (i, t) in (1005..1125).step_by(5).enumerate() {
            *fake.emu.lock().unwrap() = Some(rule(220.0 + i as f64 * 2.0));
            let said = w.look(t as f64);
            assert!(said.iter().all(|s| !s.contains("no reaction")), "at {t}: {said:?}");
        }
        // Klipper's max_temp shutdown, 140 s after the fault
        fake.lines.lock().unwrap().push((1140.0, "!! MCU 'nozzle' shutdown: ADC out of range".into(), true));
        let said = w.look(1140.5);
        assert!(said.iter().any(|s| s.contains("reaction to #1") && s.contains("140.0 s after")), "{said:?}");

        // a heater that has stopped heating up (balanced): "no reaction" once it has been quiet for a while
        let run = run_dir("heating2");
        std::fs::write(
            run.join(STATE),
            serde_json::to_vec(
                &json!({"next_id": 2, "faults": [{"id": 1, "slot": 0, "words": "nozzle_heater=stuck_on", "part": "nozzle_heater",
                "at": "now", "state": "on", "set_unix": 1000.0, "on_unix": 1000.0, "reaction_usual": "ADC out of range"}]}),
            )
            .unwrap(),
        )
        .unwrap();
        let fake = Arc::new(Fake::default());
        *fake.emu.lock().unwrap() = Some(rule(260.0));
        let mut w = Watch::with(&run, Box::new(Shared(fake.clone())));
        assert!(w.look(1011.0).iter().all(|s| !s.contains("no reaction")), "it may still be heating: first look");
        let said = w.look(1022.0);
        assert!(said.iter().any(|s| s.contains("no reaction") && s.contains("stopped heating up")), "{said:?}");
    }
}
