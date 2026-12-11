//! Faults on a printer's cables, networks and storage (F3, stage 2): set by scribbler on the
//! emulators' devices rather than as rules in the World (faults.rs has the catalogue, the words,
//! the record and the run's watch for both).
//!
//! - A chip's serial line ("relay"): noise or a cut, in the host's relay between the board's
//!   socket and the chip's (runner.rs `tap`) - one place for emulated and simulated chips. The
//!   run's watch keeps this run's table of line faults from the record (`sync_relay`); the relay
//!   looks at it for every piece it passes on. Noise is drawn from the seed, byte by byte.
//! - A chip on USB ("usb_chip"): its cable pulled or loose - the board's `scribbler-usb-chip`
//!   device's "cable" (qemu/hw/arm/usb_chip_link.c); the chip runs on.
//! - An adapter the user attached ("adapter"): its plug pulled from the printer's USB socket - its
//!   device's control "usb=off" (usb_adapter.c, usb_can.c).
//! - A camera, the printer's own or attached ("camera"): its plug pulled - scribbler-uvc's
//!   control "usb=off".
//! - Ethernet ("ethernet"): the cable pulled - QEMU's link of the board's network chip (set_link).
//! - Wi-Fi ("wifi"): the access points off the air - the board's machine property "wifi-aps"
//!   (qemu/hw/misc/scribbler_wifi_ap.c); each Wi-Fi chip model finds out as its real one does. Its
//!   word on what it has joined is the printer's reaction ("Wi-Fi disconnected").
//! - Storage ("storage"): the block filter under every drive (qemu/hw/misc/scribbler_storage_faults.c,
//!   `drive`), its rules on the machine property "storage-faults".
//!
//! Their times are the run's watch's: "now" at once, "after", a layer, a progress or a line of
//! Klipper's about half a second late, "for a time" cleared by the watch; "comes and goes" only
//! where the device does it itself (a loose USB plug, in the emulator's time). Faults end at power
//! off: the emulators start without them.

use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

use crate::faults::Part;
use crate::machine::Machine;
use crate::qmp::{ask, Endpoint};

// ---- the drives' block filter (every -drive goes through it)

/// The -drive options of an image under the fault filter: `rest` the options after the file
/// ("if=sd,cache=writeback"); `file` already in QEMU's syntax (a comma doubled). With no fault set
/// the filter passes every request through.
pub fn drive(file: &str, rest: &str) -> String {
    format!("driver=scribbler-faults,file.filename={file},{rest}")
}

// ---- the parts

fn part(name: String, ty: &str, index: i64, label: String, footnote: String, role: &str, target: &str) -> Part {
    Part {
        name,
        ty: ty.to_string(),
        index,
        label,
        group: crate::faults::group_of(ty),
        footnote,
        role: role.to_string(),
        target: target.to_string(),
    }
}

/// The chips' lines and USB cables, from the printer's description: a chip on one of the SoC's
/// UARTs (or the SoC's own RISC-V core) has a line through the relay; one on USB has a cable.
pub fn chip_parts(desc: &Value) -> Vec<Part> {
    let mut out = Vec::new();
    let mut chips: Vec<(usize, Value)> = desc["mcus"].as_array().into_iter().flatten().cloned().enumerate().collect();
    if desc["core"].is_object() {
        chips.push((chips.len(), desc["core"].clone()));
    }
    for (n, c) in chips {
        let name = c["name"].as_str().unwrap_or("mcu");
        let serial = c["serial"].as_str().unwrap_or("");
        let word: String = name.chars().map(|ch| if ch.is_ascii_alphanumeric() { ch.to_ascii_lowercase() } else { '_' }).collect();
        if serial.starts_with("/dev/ttyS") {
            out.push(part(
                format!("{word}_line"),
                "chip_line",
                n as i64,
                format!("Line to chip \"{name}\""),
                format!("Klipper's {serial}"),
                "",
                name,
            ));
        } else if serial.starts_with("/dev/ttyACM") || serial.starts_with("/dev/serial/") {
            out.push(part(
                format!("{word}_usb"),
                "chip_usb",
                n as i64,
                format!("USB cable to chip \"{name}\""),
                format!("Klipper's {serial}"),
                "",
                name,
            ));
        }
    }
    out
}

/// The image file names of the printer's drives: (part word, label, role, file name, footnote).
/// Role: "sd" (an SD card or eMMC), "nand", "usb" (a stick).
fn drives(m: &Machine) -> Vec<(String, String, &'static str, String, String)> {
    let mut out = Vec::new();
    let Ok(board) = m.board() else { return out };
    if board.nand() {
        out.push(("nand".into(), "NAND flash".into(), "nand", "disk.img".into(), "the board's flash chip (disk.img)".into()));
        if let Some(card) = board.card() {
            out.push(("sd_card".into(), "SD card".into(), "sd", card.to_string(), format!("the board's SD card ({card})")));
        }
    } else {
        out.push(("storage".into(), "Built-in storage".into(), "sd", "disk.img".into(), "the board's eMMC or SD card (disk.img)".into()));
    }
    for s in m.meta["usb"]["sticks"].as_array().into_iter().flatten() {
        let slot = s["slot"].as_str().unwrap_or("");
        let file = match s["kind"].as_str() {
            Some("folder") | Some("file-stick") => format!("{slot}.img"),
            _ => std::path::Path::new(s["path"].as_str().unwrap_or(""))
                .file_name()
                .map(|f| f.to_string_lossy().to_string())
                .unwrap_or_default(),
        };
        if !slot.is_empty() && !file.is_empty() {
            out.push((
                format!("stick_{slot}"),
                format!("USB stick {slot}"),
                "usb",
                file.clone(),
                format!("{} ({file})", s["name"].as_str().unwrap_or("a USB stick")),
            ));
        }
    }
    out
}

/// The parts that come from the printer's settings and what is plugged into it: the adapters
/// the user attached, its network, its drives.
pub fn machine_parts(m: &Machine) -> Vec<Part> {
    let mut out = Vec::new();
    for a in m.meta["attachments"]["adapters"].as_array().into_iter().flatten() {
        let name = a["name"].as_str().unwrap_or("");
        let ty = a["type"].as_str().unwrap_or("");
        if name.is_empty() || a["port"] == "native" {
            continue;
        }
        let what = if ty == "usb-can" { "USB to CAN".to_string() } else { format!("USB to RS-485, {}", a["chip"].as_str().unwrap_or("?")) };
        let word: String = name.chars().map(|c| if c.is_ascii_alphanumeric() { c.to_ascii_lowercase() } else { '_' }).collect();
        out.push(part(
            format!("{word}_adapter"),
            "adapter",
            -1,
            format!("Adapter \"{name}\" ({what})"),
            "in the printer's USB socket (scribbler attach)".into(),
            "",
            name,
        ));
    }
    for c in crate::webcam::all(m) {
        let name = c["name"].as_str().unwrap_or("");
        let word: String = name.chars().map(|c| if c.is_ascii_alphanumeric() { c.to_ascii_lowercase() } else { '_' }).collect();
        out.push(part(
            format!("{word}_camera"),
            "camera",
            -1,
            format!("Camera \"{name}\""),
            if c["part"] == true {
                "the printer's own (its hardware file)".into()
            } else {
                "in the printer's USB socket (scribbler attach)".into()
            },
            "",
            name,
        ));
    }
    let network = m.meta["settings"]["network"].as_str().unwrap_or("none");
    if matches!(network, "ethernet" | "both") {
        out.push(part("ethernet".into(), "ethernet", -1, "Ethernet cable".into(), "the board's network chip".into(), "", ""));
    }
    if matches!(network, "wifi" | "both") {
        out.push(part(
            "wifi".into(),
            "wifi",
            -1,
            "Wi-Fi network".into(),
            "scribbler's access points \"scribbler\" and \"scribbler-open\"".into(),
            "",
            "",
        ));
    }
    for (word, label, role, file, foot) in drives(m) {
        out.push(part(word, "storage", -1, label, foot, role, &file));
    }
    out
}

// ---- on and off

fn pad(m: &Machine) -> Result<Endpoint> {
    m.endpoints().find("pad-qmp").ok_or_else(|| anyhow!("the printer is not running"))
}

fn qom_set(pad: &Endpoint, path: &str, property: &str, value: &str) -> Result<()> {
    ask(pad, "qom-set", json!({"path": path, "property": property, "value": value})).map(|_| ())
}

fn hmp(pad: &Endpoint, line: &str) -> Result<String> {
    Ok(ask(pad, "human-monitor-command", json!({"command-line": line}))?.as_str().unwrap_or("").to_string())
}

/// The board's device that is the USB port of this chip (its cable's chardev "usb-NAME").
fn usb_chip_path(pad: &Endpoint, chip: &str) -> Result<String> {
    for top in ["/machine/peripheral-anon", "/machine/peripheral"] {
        let Ok(list) = ask(pad, "qom-list", json!({"path": top})) else { continue };
        for c in list.as_array().into_iter().flatten() {
            if c["type"].as_str() != Some("child<scribbler-usb-chip>") {
                continue;
            }
            let path = format!("{top}/{}", c["name"].as_str().unwrap_or(""));
            if ask(pad, "qom-get", json!({"path": path, "property": "chardev"})).ok().and_then(|v| v.as_str().map(str::to_string))
                == Some(format!("usb-{chip}"))
            {
                return Ok(path);
            }
        }
    }
    bail!("the board has no USB port for chip \"{chip}\" (is the printer's emulator older than this scribbler?)")
}

/// The board's wired network chip, by QEMU's name for it: from "info network", the NIC that is not
/// a Wi-Fi chip and not the development adb link.
pub fn ethernet_nic(info: &str) -> Option<String> {
    let lines: Vec<&str> = info.lines().collect();
    for (i, l) in lines.iter().enumerate() {
        if l.starts_with(' ') || !l.contains("type=nic") {
            continue;
        }
        let name = l.split(':').next()?.trim();
        let model = l.split("model=").nth(1).map(|r| r.split(',').next().unwrap_or("")).unwrap_or("");
        let peer = lines
            .get(i + 1)
            .filter(|p| p.trim_start().starts_with('\\'))
            .and_then(|p| p.trim_start().trim_start_matches('\\').split(':').next())
            .map(str::trim);
        if model.contains("wifi") || model.contains("rtl8") || model.contains("bcm") || peer == Some("adb") || name == "wifi" {
            continue;
        }
        return Some(name.to_string());
    }
    None
}

/// The words of a storage fault on the filter: "disk.img read_errors=1000 seed=3".
pub fn storage_words(rec: &Value, on: bool) -> String {
    let target = rec["target"].as_str().unwrap_or("");
    let p = |k: &str| rec["params"][k].as_f64().unwrap_or(0.0).round() as u64;
    let seed = rec["seed"].as_u64().unwrap_or(1);
    let w = match rec["kind"].as_str().unwrap_or("") {
        "read_errors" => format!("read_errors={}", if on { p("every") } else { 0 }),
        "write_errors" => format!("write_errors={}", if on { p("every") } else { 0 }),
        "damaged" => format!("damaged={}", if on { p("every") } else { 0 }),
        "full" => format!("full={}", u8::from(on)),
        // an SD card or eMMC: busy after each write (its model reads and writes at once); a stick: every request later
        "slow" if rec["role"] == "usb" => format!("slow={}", if on { p("ms") } else { 0 }),
        "slow" => format!("busy={}", if on { p("ms") } else { 0 }),
        k => format!("{k}=0"),
    };
    if on {
        format!("{target} {w} seed={seed}")
    } else {
        format!("{target} {w}")
    }
}

/// Puts a fault of the record on the emulators' devices, or takes it off.
pub fn apply(m: &Machine, rec: &Value, on: bool) -> Result<()> {
    let target = rec["target"].as_str().unwrap_or("");
    match rec["how"].as_str().unwrap_or("") {
        // the run's watch keeps the relay's table (sync_relay)
        "relay" => Ok(()),
        "usb_chip" => {
            let pad = pad(m)?;
            let path = usb_chip_path(&pad, target)?;
            let value = if !on {
                "in".to_string()
            } else if rec["kind"] == "flaky" {
                let p = |k: &str| rec["params"][k].as_f64().unwrap_or(0.0).round() as u64;
                format!("flaky:{}/{}/{}", p("on_ms"), p("every_ms"), rec["seed"].as_u64().unwrap_or(1))
            } else {
                "out".to_string()
            };
            qom_set(&pad, &path, "cable", &value)
        }
        "adapter" => qom_set(&pad(m)?, &format!("/machine/peripheral/{target}"), "control", if on { "usb=off" } else { "usb=on" })
            .map_err(|e| anyhow!("the adapter \"{target}\" is not in the running printer ({e:#})")),
        "camera" => {
            qom_set(&pad(m)?, &format!("/machine/peripheral/{target}"), "control", if on { "usb=off" } else { "usb=on" }).map_err(|e| {
                anyhow!("the camera \"{target}\" is not in the running printer, or its emulator is older than this scribbler ({e:#})")
            })
        }
        "ethernet" => {
            let pad = pad(m)?;
            let nic =
                ethernet_nic(&hmp(&pad, "info network")?).ok_or_else(|| anyhow!("the printer's emulator has no wired network chip"))?;
            ask(&pad, "set_link", json!({"name": nic, "up": !on})).map(|_| ())
        }
        "wifi" => qom_set(&pad(m)?, "/machine", "wifi-aps", if on { "all=off" } else { "all=on" })
            .map_err(|e| anyhow!("this printer's Wi-Fi chip has no access points to take away ({e:#})")),
        "storage" => qom_set(&pad(m)?, "/machine", "storage-faults", &storage_words(rec, on))
            .map_err(|e| anyhow!("the drive {target} does not take faults ({e:#}; is the printer's emulator older than this scribbler?)")),
        h => bail!("no such kind of fault: {h}"),
    }
}

/// The printer's Wi-Fi as its emulator says it: {"aps": {...}, "chip", "joined"}.
pub fn wifi_state(m: &Machine) -> Option<Value> {
    let v = ask(&pad(m).ok()?, "qom-get", json!({"path": "/machine", "property": "wifi-aps"})).ok()?;
    serde_json::from_str(v.as_str()?).ok()
}

/// What the device says of a fault now (for the status): the drive's counts, the cable, the access points.
pub fn live(m: &Machine, rec: &Value) -> Option<Value> {
    let pad = pad(m).ok()?;
    let target = rec["target"].as_str().unwrap_or("");
    match rec["how"].as_str()? {
        "storage" => {
            let v = ask(&pad, "qom-get", json!({"path": "/machine", "property": "storage-faults"})).ok()?;
            let all: Value = serde_json::from_str(v.as_str()?).ok()?;
            all.as_array()?.iter().find(|d| d["name"] == target).cloned()
        }
        "usb_chip" => {
            let path = usb_chip_path(&pad, target).ok()?;
            let v = ask(&pad, "qom-get", json!({"path": path, "property": "cable"})).ok()?;
            serde_json::from_str(v.as_str()?).ok()
        }
        "wifi" => wifi_state(m),
        "adapter" | "camera" => {
            let v = ask(&pad, "qom-get", json!({"path": format!("/machine/peripheral/{target}"), "property": "status"})).ok()?;
            serde_json::from_str(v.as_str()?).ok()
        }
        _ => None,
    }
}

/// What a device of the printer says that is its reaction to the fault: its Wi-Fi has left the network
/// it had joined.
pub fn device_said(m: &Machine, f: &Value) -> Option<String> {
    match f["how"].as_str()? {
        "wifi" if f["joined_before"].is_string() => {
            let w = wifi_state(m)?;
            w["joined"].is_null().then(|| {
                format!(
                    "Wi-Fi disconnected ({} left \"{}\")",
                    w["chip"].as_str().unwrap_or("the chip"),
                    f["joined_before"].as_str().unwrap_or("")
                )
            })
        }
        _ => None,
    }
}

/// In the log: what scribbler does for the fault.
pub fn how_words(rec: &Value) -> String {
    let target = rec["target"].as_str().unwrap_or("");
    match rec["how"].as_str().unwrap_or("") {
        "relay" => format!("in scribbler's relay to chip \"{target}\""),
        "usb_chip" => format!("the USB port of chip \"{target}\""),
        "adapter" => format!("adapter \"{target}\" out of the USB socket"),
        "camera" => format!("camera \"{target}\" out of the printer's USB"),
        "ethernet" => "the network chip's link".into(),
        "wifi" => "the access points off the air".into(),
        "storage" => format!("on the drive {}", storage_words(rec, true)),
        h => h.to_string(),
    }
}

/// Before damaged data: a snapshot of the printer as it is (every emulator paused for the copy, its writes
/// on disk; copy-on-write where the file system can). Its name.
pub fn snapshot_before_damage(m: &Machine) -> Result<String> {
    let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    let id: String = m.id.chars().map(|c| if c.is_ascii_alphanumeric() { c.to_ascii_lowercase() } else { '-' }).collect();
    let name = format!("{}-before-damage-{t}", id.trim_matches('-'));
    let mut monitors: Vec<crate::qmp::Qmp> =
        m.endpoints().all_qmp().iter().filter_map(|e| crate::qmp::Qmp::connect(e, std::time::Duration::from_secs(3)).ok()).collect();
    if monitors.is_empty() {
        bail!("the printer is not running");
    }
    for q in monitors.iter_mut() {
        let _ = q.cmd("stop", Value::Null);
    }
    let taking = crate::snapshot::Taking {
        note: Some(
            "taken by scribbler before a \"damaged data\" fault, with the printer running: its drives as after a power cut at that moment"
                .into(),
        ),
        ..Default::default()
    };
    let r = crate::snapshot::take_paused(m, &name, &taking, &|_| {});
    for q in monitors.iter_mut().rev() {
        let _ = q.cmd("cont", Value::Null);
    }
    r.map(|_| name).map_err(|e| anyhow!("the snapshot before damaging the data failed, so the fault was not set: {e:#}"))
}

// ---- the relay's faults (this run's, in its own process)

/// A fault on a chip's line, as the relay applies it.
#[derive(Clone, Debug, PartialEq)]
pub struct LineFault {
    /// the record's number: a new fault starts its noise anew from its seed
    pub id: u64,
    pub cut: bool,
    /// one byte in this many damaged (0: none)
    pub every: u64,
    pub seed: u64,
}

/// What the relay did to a line: bytes damaged, bytes lost.
#[derive(Default, Debug)]
pub struct Counts {
    pub damaged: AtomicU64,
    pub dropped: AtomicU64,
}

static RELAY_ANY: AtomicBool = AtomicBool::new(false);
type Lines = Vec<(String, LineFault, Arc<Counts>)>;
static RELAY: Mutex<Lines> = Mutex::new(Vec::new());

/// The relay's table from the run's record: the line faults that are on.
pub fn sync_relay(faults: &[Value]) {
    let want: Vec<(String, LineFault)> = faults
        .iter()
        .filter(|f| f["how"] == "relay" && f["state"] == "on")
        .map(|f| {
            (
                f["target"].as_str().unwrap_or("").to_string(),
                LineFault {
                    id: f["id"].as_u64().unwrap_or(0),
                    cut: f["kind"] == "cut",
                    every: f["params"]["every"].as_f64().unwrap_or(0.0).round() as u64,
                    seed: f["seed"].as_u64().unwrap_or(1),
                },
            )
        })
        .collect();
    let Ok(mut t) = RELAY.lock() else { return };
    t.retain(|(c, l, _)| want.iter().any(|(wc, wl)| wc == c && wl == l));
    for (c, l) in want {
        if !t.iter().any(|(tc, tl, _)| *tc == c && *tl == l) {
            t.push((c, l, Arc::new(Counts::default())));
        }
    }
    RELAY_ANY.store(!t.is_empty(), Ordering::Release);
}

/// What the relay did to each faulted line so far: (chip, fault's number, damaged, dropped).
pub fn relay_counts() -> Vec<(String, u64, u64, u64)> {
    RELAY
        .lock()
        .map(|t| {
            t.iter().map(|(c, l, n)| (c.clone(), l.id, n.damaged.load(Ordering::Relaxed), n.dropped.load(Ordering::Relaxed))).collect()
        })
        .unwrap_or_default()
}

/// One direction of one chip's line in the relay: what passes it, damaged or held back.
pub struct Pump {
    chip: String,
    /// 0 to the chip, 1 from it (the noise of the two ways is drawn apart)
    way: u64,
    fault: Option<(u64, u64)>,
    rng: u64,
}

fn splitmix(z: &mut u64) -> u64 {
    *z = z.wrapping_add(0x9e37_79b9_7f4a_7c15);
    let mut x = *z;
    x = (x ^ (x >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    x = (x ^ (x >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    x ^ (x >> 31)
}

impl Pump {
    pub fn new(chip: &str, to_chip: bool) -> Pump {
        Pump { chip: chip.to_string(), way: if to_chip { 0 } else { 1 }, fault: None, rng: 0 }
    }

    /// The bytes as they arrive at the other end: damaged where noise hits them; false: nothing
    /// arrives (the line is cut).
    pub fn pass(&mut self, buf: &mut [u8]) -> bool {
        if !RELAY_ANY.load(Ordering::Acquire) {
            self.fault = None;
            return true;
        }
        let found = RELAY.lock().ok().and_then(|t| t.iter().find(|(c, _, _)| *c == self.chip).map(|(_, l, n)| (l.clone(), n.clone())));
        let Some((f, counts)) = found else {
            self.fault = None;
            return true;
        };
        if f.cut {
            counts.dropped.fetch_add(buf.len() as u64, Ordering::Relaxed);
            return false;
        }
        if self.fault != Some((f.id, f.seed)) {
            self.fault = Some((f.id, f.seed));
            self.rng = f.seed.wrapping_mul(0x2545_f491_4f6c_dd1d) ^ (self.way << 63);
        }
        let mut n = 0;
        if f.every > 0 {
            for b in buf.iter_mut() {
                let r = splitmix(&mut self.rng);
                if r.is_multiple_of(f.every) {
                    *b ^= 1 << ((r >> 59) & 7);
                    n += 1;
                }
            }
        }
        if n > 0 {
            counts.damaged.fetch_add(n, Ordering::Relaxed);
        }
        true
    }
}

/// The board's side of a chip's serial line with the line's fault done on it: what the board sends, as it is read
/// from here; what reaches the board, as it is written to the clone (the line's other way). For a line that the
/// relay keeps up on its own (runner_live.rs) - its code stays as it is.
pub struct FaultyLine {
    inner: Box<dyn crate::qmp::Stream>,
    pump: Pump,
    chip: String,
}

impl FaultyLine {
    pub fn new(pad: Box<dyn crate::qmp::Stream>, chip: &str) -> FaultyLine {
        FaultyLine { inner: pad, pump: Pump::new(chip, true), chip: chip.to_string() }
    }
}

impl std::io::Read for FaultyLine {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        loop {
            let n = self.inner.read(buf)?;
            if n == 0 || self.pump.pass(&mut buf[..n]) {
                return Ok(n);
            }
        }
    }
}

impl std::io::Write for FaultyLine {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let mut b = buf.to_vec();
        if self.pump.pass(&mut b) {
            self.inner.write_all(&b)?;
        }
        Ok(buf.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        self.inner.flush()
    }
}

impl crate::qmp::Stream for FaultyLine {
    fn try_clone_box(&self) -> std::io::Result<Box<dyn crate::qmp::Stream>> {
        Ok(Box::new(FaultyLine { inner: self.inner.try_clone_box()?, pump: Pump::new(&self.chip, false), chip: self.chip.clone() }))
    }
    fn set_timeout(&self, t: Option<std::time::Duration>) -> std::io::Result<()> {
        self.inner.set_timeout(t)
    }
    fn shutdown(&self) {
        self.inner.shutdown()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_wired_network_chip_is_found_among_the_others() {
        let k1max = "hub 0\n\
            npcm-gmac.0: index=0,type=nic,model=npcm-gmac,macaddr=52:54:00:12:34:56\n \\ ethernet: index=0,type=user,net=10.0.2.0,restrict=off\n\
            wifi: index=0,type=nic,model=x2000-wifi,macaddr=52:54:00:12:34:57\n \\ wifi: index=0,type=user,net=10.0.3.0,restrict=off\n";
        assert_eq!(ethernet_nic(k1max).as_deref(), Some("npcm-gmac.0"));
        let c5 = "adbnet: index=0,type=nic,model=usb-net,macaddr=40:54:00:12:34:56\n \\ adb: index=0,type=user,net=10.0.2.0\n\
            usb-net.1: index=0,type=nic,model=usb-net,macaddr=40:54:00:12:34:57\n \\ net0: index=0,type=user,net=10.0.2.0\n";
        assert_eq!(ethernet_nic(c5).as_deref(), Some("usb-net.1"));
        assert_eq!(ethernet_nic("wifi: index=0,type=nic,model=t113-wifi,macaddr=x\n \\ __org.qemu.nic0: index=0,type=user\n"), None);
    }

    #[test]
    fn the_storage_words() {
        let r =
            json!({"how": "storage", "target": "disk.img", "kind": "read_errors", "params": {"every": 1000.0}, "seed": 3, "role": "sd"});
        assert_eq!(storage_words(&r, true), "disk.img read_errors=1000 seed=3");
        assert_eq!(storage_words(&r, false), "disk.img read_errors=0");
        let s = json!({"how": "storage", "target": "disk.img", "kind": "slow", "params": {"ms": 200.0}, "seed": 1, "role": "sd"});
        assert_eq!(storage_words(&s, true), "disk.img busy=200 seed=1", "an SD card or eMMC: busy after writes");
        let u = json!({"how": "storage", "target": "a.img", "kind": "slow", "params": {"ms": 50.0}, "seed": 1, "role": "usb"});
        assert_eq!(storage_words(&u, true), "a.img slow=50 seed=1");
        let f = json!({"how": "storage", "target": "disk.img", "kind": "full", "seed": 1});
        assert_eq!((storage_words(&f, true).as_str(), storage_words(&f, false).as_str()), ("disk.img full=1 seed=1", "disk.img full=0"));
    }

    #[test]
    fn noise_is_seeded_and_a_cut_holds_everything_back() {
        let rec = |id: u64, kind: &str, every: f64, seed: u64| json!({"id": id, "how": "relay", "state": "on", "target": "nozzle", "kind": kind, "params": {"every": every}, "seed": seed});
        sync_relay(&[rec(1, "noise", 50.0, 7)]);
        let run = || {
            let mut p = Pump::new("nozzle", true);
            let mut b = vec![0u8; 10000];
            assert!(p.pass(&mut b));
            b
        };
        let (a, b) = (run(), run());
        assert_eq!(a, b, "the same seed: the same damage");
        let hit = a.iter().filter(|x| **x != 0).count();
        assert!((120..=280).contains(&hit), "about one byte in 50: {hit}");
        // the other way is drawn apart; another chip's line is untouched
        let mut back = vec![0u8; 10000];
        assert!(Pump::new("nozzle", false).pass(&mut back));
        assert_ne!(a, back);
        let mut other = vec![0u8; 100];
        assert!(Pump::new("mcu", true).pass(&mut other) && other.iter().all(|x| *x == 0));
        sync_relay(&[rec(2, "cut", 0.0, 1)]);
        assert!(!Pump::new("nozzle", true).pass(&mut [1, 2, 3]));
        assert!(relay_counts().iter().any(|(c, id, _, dropped)| c == "nozzle" && *id == 2 && *dropped == 3));
        sync_relay(&[]);
        assert!(Pump::new("nozzle", true).pass(&mut [1, 2, 3]));
    }
}
