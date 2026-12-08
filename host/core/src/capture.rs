//! The logic analyzer (`scribbler capture ID ...`): records chosen signals of a running printer -
//! its chips' pins, Klipper's lines, the stepper drivers' datagrams, converter readings - each at
//! its time on the printer's own clock, and exports them for PulseView/sigrok (.sr), GTKWave (.vcd)
//! and as decoded Klipper messages (messages.txt). Off unless started: until then nothing in the
//! emulators records or costs anything (qemu/hw/arm/scribbler_capture.c.inc: each hook is one test).
//!
//! A capture is a folder, `<printer>/captures/<UTC time>/`:
//! - `capture.json`: the printer, the mode, the chips (index, family, firmware file), the selected
//!   signals with their names (from the hardware file) and groups;
//! - `events/<chip>.evt` and `<chip>.json`: what each chip's emulator recorded (events.rs says how);
//! - after it ends: `messages.txt`, `<chip>.dict.json`, `capture.vcd`, `capture.sr`, `README.txt`
//!   (export.rs).
//!
//! Modes: streaming to the files until `stop`; or a ring (`--ring SECONDS`) that keeps the last
//! seconds in the emulators' memory and is written only by `save-ring`, or when one of its triggers
//! fires (`--on klipper-shutdown,chip-crash`: the printer's run watches them, `watch()`).

pub mod events;
pub mod export;
pub mod klipper;
pub mod view;

use crate::machine::Machine;
use crate::qmp::ask;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

/// The groups of signals, what they are, and whether a capture takes them unless told otherwise.
pub const GROUPS: &[(&str, &str, bool)] = &[
    ("line", "Klipper's serial line in both directions (bytes)", true),
    ("endstops", "endstop, probe, DIAG and other switch and sensor pins (edges)", true),
    ("drivers", "stepper driver UART pins (edges) and their datagrams (transactions)", true),
    ("heaters", "heater pins (edges)", true),
    ("fans", "fan pins and tachometer signals (edges)", true),
    ("motion", "motor direction and enable pins (edges)", true),
    ("steps", "step pins (edges; two per step, up to 160 000 per second per motor)", false),
    ("accel", "accelerometer and other bus pins (edges)", false),
    ("adc", "ADC readings, when the firmware takes them (values)", false),
    ("other", "all other pins of the printer's parts (edges)", false),
];

/// Group bits the emulator knows (scribbler_capture.c.inc CAP_G_*).
const G_LINE: u32 = 1;
const G_TMC: u32 = 2;
const G_ADC: u32 = 4;

/// Captures kept per printer; older ones are removed when a new one starts (not those with a `keep` file).
pub const KEEP: usize = 10;

/// The printer's folder of captures (not copied into snapshots: snapshot.rs).
pub const FOLDER: &str = "captures";

fn folder(m: &Machine) -> PathBuf {
    m.dir.join(FOLDER)
}

fn active_file(m: &Machine) -> PathBuf {
    folder(m).join("active.json")
}

/// A pin's number in the emulator (port * 16 + number; an RP2040's gpio number).
pub fn pin_number(pin: &str) -> Option<u32> {
    if let Some(n) = pin.strip_prefix("gpio") {
        return n.parse().ok();
    }
    let b = pin.as_bytes();
    if b.len() >= 3 && b[0] == b'P' && b[1].is_ascii_uppercase() {
        let n: u32 = pin[2..].parse().ok()?;
        return (n < 16).then_some(u32::from(b[1] - b'A') * 16 + n);
    }
    None
}

/// A pin's group by the key it is under and what it is part of (a part's kind and id, or the path in printer.json).
pub fn group_of(context: &str, key: &str) -> &'static str {
    let c = context.to_ascii_lowercase();
    let k = key.to_ascii_lowercase();
    if k == "step" || k.starts_with("step_") {
        "steps"
    } else if k == "adc" || k == "analog_in" || c.starts_with("thermistor") {
        "adc"
    } else if ["dir", "en", "enable"].contains(&k.as_str()) {
        "motion"
    } else if c.contains("accel") || c.contains("adxl") || c.contains("lis") || c.contains("lsm") {
        "accel"
    } else if (c.contains("driver") || c.contains("tmc")) && ["tx", "rx", "uart"].contains(&k.as_str()) {
        "drivers"
    } else if ["stop", "diag", "probe", "endstop", "sensor", "touch", "filament", "switch", "detect", "signal", "control", "wire"]
        .iter()
        .any(|w| k.contains(w))
        || c.contains("wire")
        || c.contains("held_low")
        || c.contains("probe")
        || c.contains("endstop")
    {
        "endstops"
    } else if c.contains("fan") || k.starts_with("drive") || k == "tach" {
        "fans"
    } else if c.contains("heater") || c.contains("hotend") || (c.contains("bed") && k == "pin") {
        "heaters"
    } else {
        "other"
    }
}

/// The printer's capturable pins: [{"id": "mcu.PC2", "chip", "index", "pin", "number", "names", "group"}],
/// from what its emulators run (run/printer.json, else printer.json: "N:PXn") named by its hardware file.
pub fn signals_of(desc: &Value, hw: &Value) -> Vec<Value> {
    let chips: Vec<String> =
        desc["mcus"].as_array().into_iter().flatten().map(|m| m["name"].as_str().unwrap_or("mcu").to_string()).collect();
    // (chip index, pin) -> (names, group)
    let mut found: std::collections::BTreeMap<(usize, String), (Vec<String>, &'static str)> = Default::default();
    fn walk(v: &Value, path: &str, key: &str, out: &mut Vec<(String, String, String)>) {
        match v {
            Value::String(s) => out.push((path.to_string(), key.to_string(), s.clone())),
            Value::Array(a) => a.iter().enumerate().for_each(|(i, x)| walk(x, &format!("{path}[{i}]"), key, out)),
            Value::Object(o) => o.iter().for_each(|(k, x)| walk(x, &format!("{path}.{k}"), k, out)),
            _ => {}
        }
    }
    // the hardware file's parts: "stepper_x step"
    for p in hw["parts"].as_array().into_iter().flatten() {
        let mut refs = Vec::new();
        walk(&p["sim"], "", "", &mut refs);
        let ctx = format!("{} {} {}", p["kind"].as_str().unwrap_or(""), p["id"].as_str().unwrap_or(""), p["use"].as_str().unwrap_or(""));
        for (_, key, r) in refs {
            let Some((chip, pin)) = r.split_once(':') else { continue };
            let Some(index) = chips.iter().position(|c| c == chip) else { continue };
            if pin_number(pin).is_none() {
                continue;
            }
            let e = found.entry((index, pin.to_string())).or_insert((Vec::new(), group_of(&ctx, &key)));
            let name = format!("{} {key}", p["id"].as_str().unwrap_or("part"));
            if !e.0.contains(&name) {
                e.0.push(name);
            }
        }
    }
    // what the emulators run: every pin of the description ("axes[0].step": "0:PC2")
    let mut refs = Vec::new();
    walk(desc, "", "", &mut refs);
    for (path, key, r) in refs {
        let Some((n, pin)) = r.split_once(':') else { continue };
        let (Ok(index), Some(_)) = (n.parse::<usize>(), pin_number(pin)) else { continue };
        if index >= chips.len().max(1) || path.starts_with(".mcus") {
            continue;
        }
        let path = path.trim_start_matches('.');
        let e = found.entry((index, pin.to_string())).or_insert((Vec::new(), group_of(path, &key)));
        if e.0.is_empty() {
            e.0.push(path.to_string());
        }
    }
    found
        .into_iter()
        .map(|((index, pin), (names, group))| {
            let chip = chips.get(index).cloned().unwrap_or_else(|| format!("chip{index}"));
            json!({"id": format!("{chip}.{pin}"), "chip": chip, "index": index, "pin": pin, "number": pin_number(&pin),
                   "names": names, "group": group})
        })
        .collect()
}

fn run_desc(m: &Machine) -> Value {
    std::fs::read(m.run_dir().join("printer.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_else(|| m.desc())
}

/// The printer's signals and groups (`capture ID signals`).
pub fn signals(m: &Machine) -> Result<Value> {
    let desc = run_desc(m);
    if desc.is_null() {
        bail!("This printer has no hardware description yet. Start it once first.");
    }
    let hw = crate::hw::netlist::view::of_printer(&m.dir);
    let pins = signals_of(&desc, &hw);
    let groups: Vec<Value> = GROUPS
        .iter()
        .map(|(g, about, on)| json!({"group": g, "about": about, "default": on, "pins": pins.iter().filter(|p| p["group"] == *g).count()}))
        .collect();
    let chips: Vec<Value> =
        desc["mcus"].as_array().into_iter().flatten().map(|c| json!({"name": c["name"], "family": c["family"]})).collect();
    Ok(json!({"chips": chips, "groups": groups, "pins": pins}))
}

/// What a capture takes: groups and single signals ("mcu.PC2", or a name: "stepper_x step").
pub fn select(all: &[Value], words: &[String]) -> Result<(Vec<Value>, Vec<String>)> {
    let mut groups: Vec<String> = Vec::new();
    let mut pins: Vec<Value> = Vec::new();
    let words: Vec<String> =
        if words.is_empty() { GROUPS.iter().filter(|g| g.2).map(|g| g.0.to_string()).collect() } else { words.to_vec() };
    for w in &words {
        let w = w.trim();
        if w == "all" {
            groups.extend(GROUPS.iter().map(|g| g.0.to_string()));
            continue;
        }
        if GROUPS.iter().any(|g| g.0 == w) {
            groups.push(w.to_string());
            continue;
        }
        let hit: Vec<&Value> = all
            .iter()
            .filter(|p| {
                p["id"] == w
                    || p["names"].as_array().into_iter().flatten().any(|n| n.as_str().is_some_and(|n| n == w || n.replace(' ', ".") == w))
            })
            .collect();
        if hit.is_empty() {
            bail!(
                "\"{w}\" is neither a group ({}) nor a signal on this printer (see `capture ID signals`)",
                GROUPS.iter().map(|g| g.0).collect::<Vec<_>>().join(", ")
            );
        }
        pins.extend(hit.into_iter().cloned());
    }
    for p in all {
        if groups.iter().any(|g| p["group"] == g.as_str()) && !pins.contains(p) {
            pins.push(p.clone());
        }
    }
    groups.sort();
    groups.dedup();
    Ok((pins, groups))
}

/// How a capture records.
#[derive(Clone, Debug, Default)]
pub struct Start {
    /// Groups and signals (`select`); empty: the default groups.
    pub signals: Vec<String>,
    /// Ring mode: the seconds kept.
    pub ring_s: Option<f64>,
    /// Ring mode: what saves it ("klipper-shutdown", "chip-crash").
    pub on: Vec<String>,
    /// Memory for each chip's emulator, MB (default 64).
    pub mem_mb: Option<u64>,
}

pub const TRIGGERS: &[&str] = &["klipper-shutdown", "chip-crash"];

fn chips_qmp(m: &Machine) -> Result<Vec<(String, crate::qmp::Endpoint)>> {
    if !m.running() {
        bail!("The printer isn't running.");
    }
    let eps = m.endpoints();
    Ok(m.chip_names().into_iter().filter_map(|n| eps.find(&format!("{n}-qmp")).map(|e| (n, e))).collect())
}

fn chip_state(e: &crate::qmp::Endpoint) -> Value {
    ask(e, "qom-get", json!({"path": "/machine", "property": "capture"}))
        .ok()
        .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
        .unwrap_or(Value::Null)
}

fn set(e: &crate::qmp::Endpoint, value: &str) -> Result<Value> {
    ask(e, "qom-set", json!({"path": "/machine", "property": "capture", "value": value}))
}

/// A pin mask as the emulator takes it: hex, pin 0 the lowest bit.
fn mask_hex(pins: &[u32]) -> String {
    let mut words = [0u64; 4];
    for &p in pins.iter().filter(|&&p| p < 256) {
        words[(p / 64) as usize] |= 1 << (p % 64);
    }
    let s: String = words.iter().rev().map(|w| format!("{w:016x}")).collect();
    let t = s.trim_start_matches('0');
    if t.is_empty() {
        "0".into()
    } else {
        t.into()
    }
}

fn utc_now() -> (String, String) {
    crate::flashhist::date(crate::tools::unix_now())
}

/// Removes the oldest captures beyond KEEP (not those marked with a `keep` file). -> what went.
fn prune(m: &Machine) -> Vec<String> {
    let mut all: Vec<PathBuf> = std::fs::read_dir(folder(m))
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.join("capture.json").is_file())
        .collect();
    all.sort();
    let mut gone = Vec::new();
    while all.len() >= KEEP {
        let p = all.remove(0);
        if p.join("keep").exists() {
            continue;
        }
        if std::fs::remove_dir_all(&p).is_ok() {
            gone.push(p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default());
        }
    }
    gone
}

/// Starts a capture. -> {"dir", "chips", "signals", "mode"}.
pub fn start(m: &Machine, st: &Start) -> Result<Value> {
    if let Some(a) = active(m) {
        if chips_qmp(m)?.iter().any(|(_, e)| chip_state(e)["state"].as_str().is_some_and(|s| s != "off")) {
            bail!("A capture is already running ({}). Stop it first with `capture ID stop`.", a["dir"].as_str().unwrap_or(""));
        }
    }
    for t in &st.on {
        if !TRIGGERS.contains(&t.as_str()) {
            bail!("--on {t}: must be one of {}", TRIGGERS.join(", "));
        }
    }
    if !st.on.is_empty() && st.ring_s.is_none() {
        bail!("--on needs --ring SECONDS (a trigger saves the ring buffer)");
    }
    let chips = chips_qmp(m)?;
    if chips.is_empty() {
        bail!("The printer's chip emulators aren't responding.");
    }
    if chip_state(&chips[0].1)["format"].is_null() {
        bail!("This printer's emulators are too old for the logic analyzer. Install a newer scribbler and restart the printer.");
    }
    let sig = signals(m)?;
    let all: Vec<Value> = sig["pins"].as_array().cloned().unwrap_or_default();
    let (pins, groups) = select(&all, &st.signals)?;
    let mut bits = 0;
    for (g, b) in [("line", G_LINE), ("drivers", G_TMC), ("adc", G_ADC)] {
        if groups.iter().any(|x| x == g) {
            bits |= b;
        }
    }
    let gone = prune(m);
    let (when, stamp) = utc_now();
    let dir = folder(m).join(&stamp);
    let dir = if dir.exists() { folder(m).join(format!("{stamp}-{}", std::process::id())) } else { dir };
    let ev = dir.join("events");
    std::fs::create_dir_all(&ev).with_context(|| format!("{}", ev.display()))?;
    let desc = run_desc(m);
    let fw = m.dir.join("fw");
    let chip_info: Vec<Value> = desc["mcus"]
        .as_array()
        .into_iter()
        .flatten()
        .enumerate()
        .map(|(i, c)| {
            json!({"name": c["name"], "index": i, "family": c["family"],
                   "firmware_path": c["firmware"].as_str().map(|f| fw.join(f)).filter(|p| p.is_file())})
        })
        .collect();
    let ring_ns = st.ring_s.map(|s| (s * 1e9) as i64);
    let info = json!({
        "format": 1, "printer": m.id, "model": m.meta["model"], "started_utc": when,
        "mode": if ring_ns.is_some() { "ring" } else { "stream" }, "ring_s": st.ring_s, "on": st.on,
        "groups": groups, "signals": pins, "chips": chip_info,
    });
    std::fs::write(dir.join("capture.json"), serde_json::to_vec_pretty(&info)?)?;
    let evs = ev.to_str().ok_or_else(|| anyhow!("{}: the emulator can't use this path", ev.display()))?.replace('\\', "/");
    let mut started = Vec::new();
    for (name, e) in &chips {
        let mine: Vec<u32> =
            pins.iter().filter(|p| p["chip"] == name.as_str()).filter_map(|p| p["number"].as_u64().map(|n| n as u32)).collect();
        if mine.is_empty() && bits == 0 {
            continue;
        }
        let mask = mask_hex(&mine);
        let mut opts = format!("name={name},out={mask},in={mask},groups={bits}");
        if let Some(r) = ring_ns {
            opts += &format!(",ring={r}");
            if st.on.iter().any(|t| t == "klipper-shutdown") {
                opts += ",on=shutdown"; // (the emulator saves its ring itself when its chip says "shutdown")
            }
        }
        if let Some(mb) = st.mem_mb {
            opts += &format!(",mem={}", mb << 20);
        }
        if let Err(err) = set(e, &format!("start {opts} {evs}")) {
            for (_, e) in chips.iter().filter(|(n, _)| started.contains(n)) {
                let _ = set(e, "stop");
            }
            return Err(err).with_context(|| format!("the {name} chip's emulator"));
        }
        started.push(name.clone());
    }
    let act = json!({"dir": dir, "chips": started, "ring": ring_ns.is_some(), "on": st.on});
    std::fs::write(active_file(m), serde_json::to_vec_pretty(&act)?)?;
    Ok(json!({"dir": dir, "chips": started, "signals": pins.len(), "groups": groups, "mode": info["mode"], "ring_s": st.ring_s,
              "on": st.on, "removed_old": gone}))
}

/// The capture that records (active.json), if any.
pub fn active(m: &Machine) -> Option<Value> {
    std::fs::read(active_file(m)).ok().and_then(|b| serde_json::from_slice(&b).ok())
}

/// Ends the capture: `save` writes a ring (else a ring is let go); a stream is written either way.
/// -> its folder, then exports it (VCD, .sr, messages, README).
pub fn finish(m: &Machine, save: bool, why: Option<&str>) -> Result<Value> {
    let a = active(m).ok_or_else(|| anyhow!("No capture is running (start one with `capture ID start`)."))?;
    let dir = PathBuf::from(a["dir"].as_str().unwrap_or(""));
    let ring = a["ring"] == true;
    let names: Vec<String> = a["chips"].as_array().into_iter().flatten().filter_map(|c| c.as_str().map(str::to_string)).collect();
    let mut errs = Vec::new();
    if let Ok(chips) = chips_qmp(m) {
        for (name, e) in chips.iter().filter(|(n, _)| names.contains(n)) {
            if let Err(err) = set(e, if save { "save" } else { "stop" }) {
                errs.push(format!("{name}: {err:#}"));
            }
        }
    }
    let _ = std::fs::remove_file(active_file(m));
    if ring && !save {
        let _ = std::fs::remove_dir_all(&dir);
        return Ok(json!({"stopped": true, "discarded": true, "errors": errs}));
    }
    if let Some(why) = why {
        let p = dir.join("capture.json");
        if let Some(mut info) = std::fs::read(&p).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok()) {
            info["saved_by"] = json!(why);
            std::fs::write(&p, serde_json::to_vec_pretty(&info)?)?;
        }
    }
    let ex = export::export(&dir, &export::Opts { vcd: true, sr: true, ..Default::default() })?;
    Ok(json!({"stopped": true, "dir": dir, "errors": errs, "export": ex}))
}

/// A mark in every recording chip's events.
pub fn mark(m: &Machine, text: &str) -> Result<Value> {
    let a = active(m).ok_or_else(|| anyhow!("No capture is running."))?;
    let names: Vec<String> = a["chips"].as_array().into_iter().flatten().filter_map(|c| c.as_str().map(str::to_string)).collect();
    // (one chip's stream carries it: the first that records)
    let chips = chips_qmp(m)?;
    let (_, e) = chips.iter().find(|(n, _)| names.contains(n)).ok_or_else(|| anyhow!("None of the recording chips is responding."))?;
    set(e, &format!("mark {}", text.replace(['\n', '\r'], " ")))?;
    Ok(json!({"marked": text}))
}

/// What records now, per chip.
pub fn status(m: &Machine) -> Result<Value> {
    let chips: Vec<Value> = chips_qmp(m)?.iter().map(|(n, e)| json!({"chip": n, "capture": chip_state(e)})).collect();
    Ok(json!({"active": active(m), "chips": chips}))
}

/// The printer's captures, newest first: {"dir", "started_utc", "mode", "bytes", "exported", "keep"}.
pub fn list(m: &Machine) -> Value {
    let mut all: Vec<PathBuf> = std::fs::read_dir(folder(m))
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.join("capture.json").is_file())
        .collect();
    all.sort();
    all.reverse();
    let out: Vec<Value> = all
        .iter()
        .map(|p| {
            let info: Value =
                std::fs::read(p.join("capture.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or(Value::Null);
            let bytes: u64 = std::fs::read_dir(p.join("events"))
                .into_iter()
                .flatten()
                .flatten()
                .filter_map(|e| e.metadata().ok())
                .map(|m| m.len())
                .sum();
            json!({"dir": p, "started_utc": info["started_utc"], "mode": info["mode"], "saved_by": info["saved_by"],
                   "event_bytes": bytes, "exported": p.join("README.txt").is_file(), "keep": p.join("keep").exists()})
        })
        .collect();
    json!(out)
}

/// A capture named on the command line: a folder, a folder's name under the printer's captures, or "last".
fn capture_dir(m: Option<&Machine>, name: &str) -> Result<PathBuf> {
    let p = PathBuf::from(name);
    if p.join("capture.json").is_file() {
        return Ok(p);
    }
    let m = m.ok_or_else(|| anyhow!("{name}: not a capture folder"))?;
    if name == "last" {
        let l = list(m);
        return l[0]["dir"].as_str().map(PathBuf::from).ok_or_else(|| anyhow!("This printer has no captures."));
    }
    let q = folder(m).join(name);
    if q.join("capture.json").is_file() {
        return Ok(q);
    }
    bail!("{name}: no such capture (see `capture ID list`)")
}

/// The ring's triggers, looked at by the printer's run every 200 ms (runner.rs): saves the ring when one fires.
pub struct Watch {
    last_look: std::time::Instant,
    crash_seen: Option<std::time::SystemTime>,
    /// The capture a trigger already saves.
    fired: Option<Value>,
    /// Klipper's state at the look before: a shutdown is one when it comes, not one that was there at the start.
    klipper_was: Option<String>,
}

impl Default for Watch {
    fn default() -> Self {
        Watch { last_look: std::time::Instant::now(), crash_seen: None, fired: None, klipper_was: None }
    }
}

impl Watch {
    pub fn tick(&mut self, m: &Machine) {
        if self.last_look.elapsed() < std::time::Duration::from_millis(200) {
            return;
        }
        self.last_look = std::time::Instant::now();
        let crash_file = m.run_dir().join("chip-crash.json");
        let crash_time = std::fs::metadata(&crash_file).and_then(|md| md.modified()).ok();
        let Some(a) = active(m) else {
            self.crash_seen = crash_time;
            self.klipper_was = None;
            return;
        };
        let on: Vec<&str> = a["on"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
        if on.is_empty() || self.fired.as_ref() == Some(&a["dir"]) {
            return;
        }
        let mut why = None;
        // a chip's emulator saved its ring itself (its chip said "shutdown"): the others' rings are saved with it
        let dir = PathBuf::from(a["dir"].as_str().unwrap_or(""));
        for chip in a["chips"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            let st: Value = std::fs::read(dir.join("events").join(format!("{chip}.json")))
                .ok()
                .and_then(|b| serde_json::from_slice(&b).ok())
                .unwrap_or(Value::Null);
            if st["state"] == "saved" && why.is_none() {
                why = Some(format!("{} ({chip})", st["saved_by"].as_str().unwrap_or("its chip's emulator saved its ring")));
            }
        }
        if why.is_none() && on.contains(&"chip-crash") && crash_time.is_some() && crash_time != self.crash_seen {
            why = Some("a chip crashed (run/chip-crash.json)".to_string());
        }
        if why.is_none() && on.contains(&"klipper-shutdown") {
            if let Some(k) = crate::tools::moonraker(m).and_then(|k| k.objects(&["webhooks"]).ok()) {
                let state = k["webhooks"]["state"].as_str().unwrap_or("").to_string();
                let was = self.klipper_was.replace(state.clone());
                if (state == "shutdown" || state == "error") && was.is_some_and(|w| w != state) {
                    why = Some(format!("Klipper: {state} ({})", k["webhooks"]["state_message"].as_str().unwrap_or("").trim()));
                }
            }
        }
        self.crash_seen = crash_time;
        if let Some(why) = why {
            self.fired = Some(a["dir"].clone());
            // (saved and exported beside the run's loop, which goes on looking at the emulators)
            let id = m.id.clone();
            std::thread::spawn(move || match Machine::open(&id).and_then(|m| finish(&m, true, Some(&why))) {
                Ok(v) => eprintln!("capture: the ring was saved ({why}): {}", v["dir"].as_str().unwrap_or("")),
                Err(e) => eprintln!("capture: the ring could not be saved ({why}): {e:#}"),
            });
        }
    }
}

// ---- the PulseView decoder ----

const DECODER_INIT: &str = include_str!("../../../tools/sigrok/klipper/__init__.py");
const DECODER_PD: &str = include_str!("../../../tools/sigrok/klipper/pd.py");

/// Where PulseView and sigrok-cli look for a user's own decoders (libsigrokdecode: GLib's user data
/// folder + libsigrokdecode/decoders).
pub fn decoder_dir() -> PathBuf {
    let base = if cfg!(windows) {
        std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(std::env::temp_dir)
    } else {
        std::env::var_os("XDG_DATA_HOME")
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from(std::env::var_os("HOME").unwrap_or_default()).join(".local").join("share"))
    };
    base.join("libsigrokdecode").join("decoders")
}

/// Copies the Klipper decoder into `dir` (default: decoder_dir()) as `klipper/`. -> the folder.
pub fn install_decoder(dir: Option<&Path>) -> Result<PathBuf> {
    let to = dir.map(Path::to_path_buf).unwrap_or_else(decoder_dir).join("klipper");
    std::fs::create_dir_all(&to).with_context(|| format!("{}", to.display()))?;
    std::fs::write(to.join("__init__.py"), DECODER_INIT)?;
    std::fs::write(to.join("pd.py"), DECODER_PD)?;
    Ok(to)
}

// ---- the command line ----

const USAGE: &str = "capture ID signals | start [--signals G,..] [--for S] [--ring S [--on klipper-shutdown,chip-crash]] [--mem MB] \
                     | mark TEXT | stop | save-ring | status | list | keep CAPTURE | export CAPTURE [--vcd] [--sr] [--rate HZ] [--from S] [--to S] [--out F] \
                     | messages CAPTURE [--chip C] [--grep TEXT] | decoder [--install [DIR]|--path]";

fn value_of<'a>(args: &'a [String], flag: &str) -> Option<&'a str> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1)).map(String::as_str)
}

fn secs_arg(args: &[String], flag: &str) -> Result<Option<f64>> {
    value_of(args, flag)
        .map(|v| v.trim_end_matches('s').parse::<f64>().map_err(|_| anyhow!("{flag} {v}: expected a number of seconds")))
        .transpose()
}

/// `capture ID ...` (m: the printer; None where the command needs none: export, messages, decoder with a folder).
pub fn cli(m: Option<&Machine>, args: &[String]) -> Result<Value> {
    let need = || m.ok_or_else(|| anyhow!("Which printer? {USAGE}"));
    match args.first().map(String::as_str) {
        Some("signals") => signals(need()?),
        Some("start") => {
            let st = Start {
                signals: value_of(args, "--signals").map(|s| s.split(',').map(str::to_string).collect()).unwrap_or_default(),
                ring_s: secs_arg(args, "--ring")?,
                on: value_of(args, "--on").map(|s| s.split(',').map(str::to_string).collect()).unwrap_or_default(),
                mem_mb: value_of(args, "--mem").map(|v| v.parse()).transpose().map_err(|_| anyhow!("--mem MB"))?,
            };
            let m = need()?;
            let out = start(m, &st)?;
            if let Some(s) = secs_arg(args, "--for")? {
                std::thread::sleep(std::time::Duration::from_secs_f64(s));
                return finish(m, st.ring_s.is_some(), None);
            }
            Ok(out)
        }
        Some("stop") => finish(need()?, false, None),
        Some("save-ring") => finish(need()?, true, Some("save-ring")),
        Some("mark") => mark(need()?, &args[1..].join(" ")),
        Some("status") | None => status(need()?),
        Some("list") => Ok(list(need()?)),
        Some("keep") => {
            let d = capture_dir(m, args.get(1).map(String::as_str).unwrap_or("last"))?;
            std::fs::write(d.join("keep"), "kept: not removed with older captures\n")?;
            Ok(json!({"kept": d}))
        }
        Some("export") => {
            let d = capture_dir(m, args.get(1).map(String::as_str).unwrap_or("last"))?;
            let (vcd, sr) = (args.iter().any(|a| a == "--vcd"), args.iter().any(|a| a == "--sr"));
            let o = export::Opts {
                vcd: vcd || !sr,
                sr: sr || !vcd,
                rate: value_of(args, "--rate").map(|v| v.parse()).transpose().map_err(|_| anyhow!("--rate HZ"))?,
                from_ns: secs_arg(args, "--from")?.map(|s| (s * 1e9) as i64),
                to_ns: secs_arg(args, "--to")?.map(|s| (s * 1e9) as i64),
                out: value_of(args, "--out").map(PathBuf::from),
                all_channels: args.iter().any(|a| a == "--all-channels"),
            };
            export::export(&d, &o)
        }
        Some("messages") => {
            let d = capture_dir(m, args.get(1).map(String::as_str).unwrap_or("last"))?;
            if !d.join("messages.txt").is_file() {
                let mut cap = export::Capture::open(&d)?;
                export::messages(&mut cap, (0, i64::MAX))?;
            }
            let text = std::fs::read_to_string(d.join("messages.txt"))?;
            let chip = value_of(args, "--chip");
            let grep = value_of(args, "--grep");
            for l in text.lines().filter(|l| !l.starts_with('#')) {
                let mut f = l.split_whitespace();
                let (_, c) = (f.next(), f.next());
                if chip.is_some_and(|ch| c != Some(ch)) || grep.is_some_and(|g| !l.contains(g)) {
                    continue;
                }
                println!("{l}");
            }
            Ok(json!({"messages": d.join("messages.txt")}))
        }
        Some("decoder") => {
            if args.iter().any(|a| a == "--install") {
                let dir = value_of(args, "--install").filter(|v| !v.starts_with("--")).map(Path::new);
                let to = install_decoder(dir)?;
                Ok(
                    json!({"installed": to, "note": "PulseView and sigrok-cli load it at their next start: protocol decoder \"Klipper\", stacked on UART"}),
                )
            } else {
                Ok(json!({"path": decoder_dir().join("klipper")}))
            }
        }
        Some(other) => bail!("Unknown command \"{other}\". {USAGE}"),
    }
}

#[cfg(test)]
mod tests;
