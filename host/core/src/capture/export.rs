//! A capture's files for other programs, made from its event files:
//! - `messages.txt`: every Klipper message on every chip's line, decoded with the chip's dictionary
//!   (learnt from `identify` in the capture, else the chip's firmware file), with its time;
//! - `<chip>.dict.json`: that dictionary, for the PulseView decoder (tools/sigrok/klipper);
//! - `capture.vcd`: every signal at its nanosecond (GTKWave and others);
//! - `capture.sr`: sigrok's session file (srzip, version 2) for PulseView and sigrok-cli: the pins
//!   and the lines' bytes drawn as UART bits, at a sample rate the fastest line needs, without the
//!   channels that never change;
//! - `README.txt`: what was captured, how each signal was taken, what was drawn or widened.
//!
//! Times in the exports are from the capture's start (the earliest chip's), in the clock the
//! printer's emulators share.

use super::events::{Ev, EvFile, Merge, Ordered, Timed};
use super::klipper::{field, Blocks, Identify};
use crate::proto::Dictionary;
use anyhow::{anyhow, Context, Result};
use serde_json::{json, Value};
use std::cmp::Reverse;
use std::collections::{BTreeMap, BinaryHeap, HashMap};
use std::io::{BufWriter, Write};
use std::path::{Path, PathBuf};

/// A line without a baud rate of its own (USB, CAN) is drawn as a UART at this rate.
pub const NOMINAL_BAUD: u64 = 1_000_000;
/// The .sr's sample rate unless asked otherwise: the lowest of these that gives the fastest line in
/// the export `SAMPLES_PER_BIT` samples a bit. PulseView's UART decoder reads a 230400 baud line
/// right at 1 MHz (4.3 samples a bit) and loses bytes at 500 kHz (2.2), and PulseView's time to
/// re-run a decoder grows with the number of samples, so no faster than that.
pub const RATES: [u64; 6] = [1_000_000, 2_000_000, 4_000_000, 8_000_000, 16_000_000, 32_000_000];
pub const SAMPLES_PER_BIT: u64 = 4;
/// Above this many samples the .sr's result and README.txt warn that PulseView takes seconds to
/// re-run its decoders (it decodes the whole file again each time one is added or changed: about
/// 0.08 s a million samples on a fast desktop), and say how to export a part.
pub const SR_SAMPLES_WARN: u64 = 20_000_000;

/// The .sr's sample rate for lines up to `baud` (0: no line).
pub fn rate_for(baud: u64) -> u64 {
    RATES.iter().copied().find(|&r| r >= baud * SAMPLES_PER_BIT).unwrap_or(RATES[RATES.len() - 1])
}
/// A simulated chip's step pulse (made with no width by its engine) where the capture did not see
/// Klipper's `config_stepper` give one: Klipper's own default step_pulse_duration.
pub const DEFAULT_PULSE_NS: i64 = 2_000;
/// Samples in one `logic-1-N` file of the .sr.
const SR_CHUNK: usize = 4 << 20;

/// What to export.
#[derive(Clone, Debug, Default)]
pub struct Opts {
    pub vcd: bool,
    pub sr: bool,
    /// The .sr's sample rate (Hz); None: `rate_for` the fastest line.
    pub rate: Option<u64>,
    /// Keep the channels that never change in the .sr (left out by default: each one only fills
    /// PulseView's window, which it draws again for every movement of the pointer).
    pub all_channels: bool,
    /// The part to export: from, to (ns since the capture's start).
    pub from_ns: Option<i64>,
    pub to_ns: Option<i64>,
    /// Where the .vcd/.sr go (a folder, or a file stem); default the capture's folder.
    pub out: Option<PathBuf>,
}

/// A chip of the capture, as its event file and capture.json describe it.
#[derive(Clone, Debug, Default)]
pub struct Chip {
    pub name: String,
    pub index: u32,
    pub family: String,
    pub simulated: bool,
    pub evt: PathBuf,
    pub t0: i64,
    pub t_end: i64,
    pub events: u64,
    pub waited_ns: i64,
    pub firmware: Option<PathBuf>,
    /// Its dictionary and where it came from ("identify in the capture", "the firmware file").
    pub dict: Option<Value>,
    pub dict_from: &'static str,
    /// The line's baud (from the dictionary's SERIAL_BAUD); nominal: drawn at NOMINAL_BAUD.
    pub baud: u64,
    pub baud_nominal: bool,
    pub clock_freq: f64,
    /// Width given to a pulse that had none (ns): Klipper's step_pulse_ticks if seen, else DEFAULT_PULSE_NS.
    pub pulse_ns: i64,
    pub pulse_from: &'static str,
}

/// A capture's folder read: capture.json and the chips' files.
pub struct Capture {
    pub dir: PathBuf,
    pub info: Value,
    pub chips: Vec<Chip>,
    pub t0: i64,
}

impl Capture {
    pub fn open(dir: &Path) -> Result<Capture> {
        let info: Value = std::fs::read(dir.join("capture.json"))
            .ok()
            .and_then(|b| serde_json::from_slice(&b).ok())
            .ok_or_else(|| anyhow!("{}: not a capture (no capture.json)", dir.display()))?;
        let mut chips = Vec::new();
        for c in info["chips"].as_array().into_iter().flatten() {
            let name = c["name"].as_str().unwrap_or("").to_string();
            let evt = dir.join("events").join(format!("{name}.evt"));
            if !evt.is_file() {
                continue;
            }
            let st: Value = std::fs::read(dir.join("events").join(format!("{name}.json")))
                .ok()
                .and_then(|b| serde_json::from_slice(&b).ok())
                .unwrap_or(Value::Null);
            chips.push(Chip {
                name,
                index: c["index"].as_u64().unwrap_or(0) as u32,
                family: c["family"].as_str().unwrap_or("").to_string(),
                simulated: st["simulated"].as_bool().or(c["simulated"].as_bool()).unwrap_or(false),
                evt,
                t0: st["t0"].as_i64().unwrap_or(0),
                t_end: st["t_end"].as_i64().unwrap_or(0),
                events: st["events"].as_u64().unwrap_or(0),
                waited_ns: st["waited_ns"].as_i64().unwrap_or(0),
                firmware: c["firmware_path"].as_str().map(PathBuf::from),
                pulse_ns: DEFAULT_PULSE_NS,
                pulse_from: "Klipper's default step_pulse_duration (2 us), as the capture has no config_stepper",
                ..Default::default()
            });
        }
        let t0 = chips.iter().map(|c| c.t0).filter(|&t| t != 0).min().unwrap_or(0);
        Ok(Capture { dir: dir.to_path_buf(), info, chips, t0 })
    }

    /// The chips' events, merged by time: (ns since the capture's start, chip, event).
    pub fn events(&self) -> Result<impl Iterator<Item = (i64, usize, Ev)>> {
        let mut streams = Vec::new();
        for c in &self.chips {
            streams.push(Ordered::new(EvFile::open(&c.evt)?));
        }
        let t0 = self.t0;
        Ok(Merge::new(streams).map(move |(t, i, e)| (t - t0, i, e)))
    }

    /// The names the capture gave a chip's pin: "stepper_x step" ...
    fn pin_names(&self, chip: &Chip, number: u32) -> (String, Vec<String>, String) {
        for s in self.info["signals"].as_array().into_iter().flatten() {
            if s["chip"] == chip.name.as_str() && s["number"].as_u64() == Some(u64::from(number)) {
                let names = s["names"].as_array().into_iter().flatten().filter_map(Value::as_str).map(str::to_string).collect();
                return (s["pin"].as_str().unwrap_or("").to_string(), names, s["group"].as_str().unwrap_or("other").to_string());
            }
        }
        (pin_name(&chip.family, number), Vec::new(), "other".into())
    }
}

/// A chip's pin number (port * 16 + number; an RP2040's gpio number) as the chip names it.
pub fn pin_name(family: &str, n: u32) -> String {
    if family.starts_with("rp2040") {
        format!("gpio{n}")
    } else {
        format!("P{}{}", (b'A' + (n / 16) as u8) as char, n % 16)
    }
}

// ---- messages.txt and the dictionaries ----

/// Learns each chip's dictionary (and the step pulse Klipper configured) and writes messages.txt.
/// -> the summary {"messages", "blocks", "skipped_bytes", "marks"}.
pub fn messages(cap: &mut Capture, range: (i64, i64)) -> Result<Value> {
    // the dictionaries: from identify in the capture, else the firmware file
    let mut ids: Vec<Identify> = cap.chips.iter().map(|_| Identify::default()).collect();
    let mut blocks: Vec<[Blocks; 2]> = cap.chips.iter().map(|_| Default::default()).collect();
    for (t, i, ev) in cap.events()? {
        if let Ev::Line { from_chip: true, bytes } = ev {
            for b in blocks[i][1].push(t, &bytes) {
                ids[i].take(&b.payload);
            }
        }
    }
    for (c, id) in cap.chips.iter_mut().zip(&ids) {
        if let Some(d) = id.dictionary() {
            c.dict = Some(d);
            c.dict_from = "learnt from identify in the capture";
        } else if let Some(d) = c.firmware.as_deref().and_then(crate::firmware::dictionary) {
            c.dict = Some(d);
            c.dict_from = "from the chip's firmware file";
        } else {
            c.dict_from = "none: messages shown by number";
        }
        let config = c.dict.as_ref().map(|d| d["config"].clone()).unwrap_or(Value::Null);
        c.clock_freq = num(&config["CLOCK_FREQ"]).unwrap_or(0.0);
        match num(&config["SERIAL_BAUD"]) {
            Some(b) if b > 0.0 => c.baud = b as u64,
            _ => {
                c.baud = NOMINAL_BAUD;
                c.baud_nominal = true;
            }
        }
        if let Some(d) = &c.dict {
            std::fs::write(cap.dir.join(format!("{}.dict.json", c.name)), serde_json::to_vec_pretty(d)?)?;
        }
    }
    // the messages
    let dicts: Vec<Dictionary> = cap.chips.iter().map(|c| Dictionary::new(c.dict.as_ref().unwrap_or(&Value::Null))).collect();
    let mut blocks: Vec<[Blocks; 2]> = cap.chips.iter().map(|_| Default::default()).collect();
    let mut out = BufWriter::new(std::fs::File::create(cap.dir.join("messages.txt"))?);
    writeln!(
        out,
        "# Klipper's messages on the chips' lines, decoded. Time: seconds since the capture's start (the printer's shared clock)."
    )?;
    writeln!(
        out,
        "# -> from Klipper to the chip, <- from the chip; seq: the block's sequence number; the time is the block's last byte's."
    )?;
    let (mut n_msg, mut n_blk, mut marks) = (0u64, 0u64, Vec::new());
    for (t, i, ev) in cap.events()? {
        match ev {
            Ev::Line { from_chip, bytes } => {
                for b in blocks[i][usize::from(from_chip)].push(t, &bytes) {
                    n_blk += 1;
                    if b.t1 < range.0 || b.t1 > range.1 {
                        continue;
                    }
                    let arrow = if from_chip { "<-" } else { "->" };
                    let head = format!("{:>14.9} {:<8} {arrow} seq={:x}", secs(b.t1), cap.chips[i].name, b.seq);
                    if b.payload.is_empty() {
                        writeln!(out, "{head} (acknowledgement)")?;
                        continue;
                    }
                    for m in dicts[i].decode(&b.payload) {
                        n_msg += 1;
                        if !from_chip && m.starts_with("config_stepper ") {
                            let c = &mut cap.chips[i];
                            if let (Some(ticks), true) = (field(&m, "step_pulse_ticks"), c.clock_freq > 0.0) {
                                c.pulse_ns = ((ticks as f64) * 1e9 / c.clock_freq).round().max(1.0) as i64;
                                c.pulse_from = "Klipper's step_pulse_ticks in config_stepper";
                            }
                        }
                        writeln!(out, "{head} {m}")?;
                    }
                }
            }
            Ev::Mark(text) => {
                writeln!(out, "{:>14.9} --       mark: {text}", secs(t))?;
                marks.push(json!({"t": secs(t), "text": text}));
            }
            _ => {}
        }
    }
    for (c, b) in cap.chips.iter().zip(blocks.iter_mut()) {
        for (dir, bl) in b.iter_mut().enumerate() {
            bl.end();
            for (t, n) in &bl.skipped_at {
                writeln!(
                    out,
                    "{:>14.9} {:<8} {} {n} bytes outside a block (noise, a cut-off start, or a resync)",
                    secs(*t),
                    c.name,
                    ["->", "<-"][dir]
                )?;
            }
        }
    }
    out.flush()?;
    let skipped: u64 = blocks.iter().flat_map(|b| b.iter().map(|x| x.skipped)).sum();
    Ok(json!({"messages": n_msg, "blocks": n_blk, "skipped_bytes": skipped, "marks": marks}))
}

fn num(v: &Value) -> Option<f64> {
    v.as_f64().or_else(|| v.as_str()?.trim().parse().ok())
}

fn secs(ns: i64) -> f64 {
    ns as f64 / 1e9
}

// ---- the signals of the exports ----

#[derive(Clone, Copy, Debug, Hash, PartialEq, Eq, PartialOrd, Ord)]
enum Key {
    Line(bool),
    LineByte(bool),
    Pin(u32),
    TmcReg(u32),
    TmcData(u32),
    Adc(u32),
    Mark,
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum Kind {
    Wire,
    Vector(u8),
    Real,
}

#[derive(Clone, Debug)]
struct Sig {
    scope: String,
    vcd_name: String,
    sr_name: String,
    kind: Kind,
    how: &'static str,
    /// In the .sr (logic channels only).
    sr: bool,
    about: String,
}

#[derive(Clone, Debug, PartialEq)]
enum Val {
    Bit(u8),
    Bits(u64),
    Real(f64),
}

fn ident(s: &str) -> String {
    let mut o: String = s.chars().map(|c| if c.is_ascii_alphanumeric() || c == '_' { c } else { '_' }).collect();
    while o.contains("__") {
        o = o.replace("__", "_");
    }
    o.trim_matches('_').to_string()
}

/// The signals, in the order the exports list them: per chip its line, then its pins, then the rest.
fn signals(cap: &Capture, present: &BTreeMap<(usize, Key), ()>) -> (Vec<Sig>, HashMap<(usize, Key), usize>) {
    let mut sigs = Vec::new();
    let mut of = HashMap::new();
    for &(i, key) in present.keys() {
        let scope = if key == Key::Mark { "scribbler".to_string() } else { cap.chips[i].name.clone() };
        let c = &cap.chips[i];
        let sig = match key {
            Key::Line(from) => {
                // in the .sr named for the chip's side, RX the line to it and TX the line from it: PulseView gives a new UART
                // decoder the first channels whose names hold "rx" and "tx" (the first chip's lines come first), not the
                // stepper drivers' single-wire pins ("stepper_x_driver tx / stepper_x_driver rx PA9")
                let (dir, way, side) = if from { ("from_chip", "from the chip", "TX") } else { ("to_chip", "to the chip", "RX") };
                let drawn = if c.baud_nominal {
                    format!("drawn as a UART at {} baud, although this line is USB or CAN", NOMINAL_BAUD)
                } else {
                    format!("drawn as a UART at {} baud", c.baud)
                };
                Sig {
                    scope,
                    vcd_name: format!("line_{dir}"),
                    sr_name: format!("{} line {way} ({side})", c.name),
                    kind: Kind::Wire,
                    how: "byte",
                    sr: true,
                    about: format!("Klipper's line {way}: the exact bytes, at the time the chip received or sent them; the bits {drawn}"),
                }
            }
            Key::LineByte(from) => {
                let dir = if from { "from_chip" } else { "to_chip" };
                Sig {
                    scope,
                    vcd_name: format!("line_{dir}_byte"),
                    sr_name: String::new(),
                    kind: Kind::Vector(8),
                    how: "byte",
                    sr: false,
                    about: "each byte's value, from the start of its start bit as drawn".into(),
                }
            }
            Key::Pin(n) => {
                let (pin, names, group) = cap.pin_names(c, n);
                let label = if names.is_empty() { pin.clone() } else { format!("{} {pin}", names.join(" / ")) };
                let taken = if c.simulated {
                    "edge (simulated chip: timed by Klipper's clock; pulses the engine makes with no width are widened, \"reconstructed\")"
                } else {
                    "edge (as the chip drove it, at the time of the instruction)"
                };
                Sig {
                    scope,
                    vcd_name: ident(&if names.is_empty() { pin.clone() } else { format!("{}_{pin}", names[0]) }),
                    sr_name: format!("{} {label}", c.name),
                    kind: Kind::Wire,
                    how: "edge",
                    sr: true,
                    about: format!("{label} [{group}]: {taken}"),
                }
            }
            Key::TmcReg(d) => Sig {
                scope,
                vcd_name: format!("tmc{d}_reg"),
                sr_name: String::new(),
                kind: Kind::Vector(8),
                how: "transaction",
                sr: false,
                about: format!("stepper driver {d}: the register of each datagram (bit 7 set: a write); individual bits not seen"),
            },
            Key::TmcData(d) => Sig {
                scope,
                vcd_name: format!("tmc{d}_data"),
                sr_name: String::new(),
                kind: Kind::Vector(32),
                how: "transaction",
                sr: false,
                about: format!("stepper driver {d}: the value written or returned"),
            },
            Key::Adc(ch) => Sig {
                scope,
                vcd_name: format!("adc{ch}"),
                sr_name: String::new(),
                kind: Kind::Real,
                how: "value",
                sr: false,
                about: format!("ADC input {ch}: each reading, at the moment the firmware took it"),
            },
            Key::Mark => Sig {
                scope,
                vcd_name: "mark".into(),
                sr_name: "scribbler mark".into(),
                kind: Kind::Wire,
                how: "value",
                sr: true,
                about: "toggles at each mark added from the host (their text is in messages.txt and README.txt)".into(),
            },
        };
        of.insert((i, key), sigs.len());
        sigs.push(sig);
    }
    (sigs, of)
}

// ---- the sinks: VCD and .sr ----

trait Sink {
    fn change(&mut self, t: i64, sig: usize, v: &Val) -> Result<()>;
    fn finish(&mut self, t_end: i64) -> Result<Value>;
}

/// Which logic signals change after the start, and the level of each.
struct Probe {
    level: Vec<Option<u8>>,
    changed: Vec<bool>,
}

impl Sink for Probe {
    fn change(&mut self, t: i64, sig: usize, v: &Val) -> Result<()> {
        if let Val::Bit(b) = v {
            let b = u8::from(*b != 0);
            // a level seen first after the start is not a change: what came before it is unknown
            if t > 0 && self.level[sig].is_some_and(|l| l != b) {
                self.changed[sig] = true;
            }
            self.level[sig] = Some(b);
        }
        Ok(())
    }

    fn finish(&mut self, _t_end: i64) -> Result<Value> {
        Ok(Value::Null)
    }
}

struct Vcd {
    w: BufWriter<std::fs::File>,
    ids: Vec<String>,
    kinds: Vec<Kind>,
    last: Vec<Option<Val>>,
    now: i64,
    path: PathBuf,
    changes: u64,
}

fn vcd_id(mut n: usize) -> String {
    let mut s = String::new();
    loop {
        s.push((33 + (n % 94) as u8) as char);
        n /= 94;
        if n == 0 {
            return s;
        }
        n -= 1;
    }
}

impl Vcd {
    fn new(path: &Path, sigs: &[Sig], about: &str) -> Result<Vcd> {
        let mut w = BufWriter::with_capacity(1 << 20, std::fs::File::create(path).with_context(|| format!("{}", path.display()))?);
        writeln!(w, "$date {} $end", crate::flashhist::date(crate::tools::unix_now()).0)?;
        writeln!(w, "$version scribbler {} logic analyzer $end", env!("CARGO_PKG_VERSION"))?;
        writeln!(w, "$comment {about} $end")?;
        writeln!(w, "$timescale 1 ns $end")?;
        let mut ids = Vec::new();
        let mut scope: Option<&str> = None;
        for (n, s) in sigs.iter().enumerate() {
            if scope != Some(s.scope.as_str()) {
                if scope.is_some() {
                    writeln!(w, "$upscope $end")?;
                }
                writeln!(w, "$scope module {} $end", ident(&s.scope))?;
                scope = Some(&s.scope);
            }
            let id = vcd_id(n);
            match s.kind {
                Kind::Wire => writeln!(w, "$var wire 1 {id} {} $end", s.vcd_name)?,
                Kind::Vector(b) => writeln!(w, "$var reg {b} {id} {} [{}:0] $end", s.vcd_name, b - 1)?,
                Kind::Real => writeln!(w, "$var real 64 {id} {} $end", s.vcd_name)?,
            }
            ids.push(id);
        }
        if scope.is_some() {
            writeln!(w, "$upscope $end")?;
        }
        writeln!(w, "$enddefinitions $end")?;
        writeln!(w, "#0")?;
        writeln!(w, "$dumpvars")?;
        for (s, id) in sigs.iter().zip(&ids) {
            match s.kind {
                Kind::Wire if s.how == "byte" => writeln!(w, "1{id}")?,
                Kind::Wire => writeln!(w, "x{id}")?,
                Kind::Vector(_) => writeln!(w, "bx {id}")?,
                Kind::Real => writeln!(w, "r0 {id}")?,
            }
        }
        writeln!(w, "$end")?;
        Ok(Vcd {
            w,
            kinds: sigs.iter().map(|s| s.kind).collect(),
            last: vec![None; sigs.len()],
            ids,
            now: 0,
            path: path.to_path_buf(),
            changes: 0,
        })
    }
}

impl Sink for Vcd {
    fn change(&mut self, t: i64, sig: usize, v: &Val) -> Result<()> {
        if self.last[sig].as_ref() == Some(v) {
            return Ok(());
        }
        self.last[sig] = Some(v.clone());
        if t != self.now {
            writeln!(self.w, "#{t}")?;
            self.now = t;
        }
        self.changes += 1;
        let id = &self.ids[sig];
        match (v, self.kinds[sig]) {
            (Val::Bit(b), _) => writeln!(self.w, "{}{id}", ['0', '1', 'z'][usize::from((*b).min(2))])?,
            (Val::Bits(b), Kind::Vector(w)) => writeln!(self.w, "b{:0w$b} {id}", b, w = usize::from(w))?,
            (Val::Bits(b), _) => writeln!(self.w, "b{b:b} {id}")?,
            (Val::Real(r), _) => writeln!(self.w, "r{r} {id}")?,
        }
        Ok(())
    }

    fn finish(&mut self, t_end: i64) -> Result<Value> {
        if t_end > self.now {
            writeln!(self.w, "#{t_end}")?;
        }
        self.w.flush()?;
        Ok(json!({"path": self.path, "changes": self.changes}))
    }
}

/// sigrok's srzip (version 2): "version", "metadata", "logic-1-1", "logic-1-2" ... in a zip.
struct Sr {
    z: zip::ZipWriter<std::fs::File>,
    rate: u64,
    unit: usize,
    ch_of: Vec<Option<usize>>,
    state: Vec<u8>,
    /// The next sample to write; each channel's last change's sample.
    next: u64,
    last_idx: Vec<Option<u64>>,
    pending: BinaryHeap<Reverse<Timed<(usize, u8)>>>,
    seq: u64,
    buf: Vec<u8>,
    chunks: u32,
    widened: Vec<u64>,
    names: Vec<String>,
    path: PathBuf,
}

/// sigrok's way of writing a rate ("2 MHz").
fn rate_text(hz: u64) -> String {
    if hz.is_multiple_of(1_000_000_000) {
        format!("{} GHz", hz / 1_000_000_000)
    } else if hz.is_multiple_of(1_000_000) {
        format!("{} MHz", hz / 1_000_000)
    } else if hz.is_multiple_of(1000) {
        format!("{} kHz", hz / 1000)
    } else {
        format!("{hz} Hz")
    }
}

impl Sr {
    fn new(path: &Path, sigs: &[Sig], rate: u64) -> Result<Sr> {
        let f = std::fs::File::create(path).with_context(|| format!("{}", path.display()))?;
        let mut z = zip::ZipWriter::new(f);
        let opt = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
        let mut ch_of = vec![None; sigs.len()];
        let mut names = Vec::new();
        for (n, s) in sigs.iter().enumerate() {
            if s.sr {
                ch_of[n] = Some(names.len());
                names.push(s.sr_name.replace(['\n', '\r', '='], " "));
            }
        }
        let unit = names.len().div_ceil(8).max(1);
        z.start_file("version", opt)?;
        z.write_all(b"2")?;
        z.start_file("metadata", opt)?;
        let mut meta = String::from("[global]\nsigrok version=0.5.2\n\n[device 1]\ncapturefile=logic-1\n");
        meta += &format!("total probes={}\nsamplerate={}\ntotal analog=0\n", names.len(), rate_text(rate));
        for (k, n) in names.iter().enumerate() {
            meta += &format!("probe{}={n}\n", k + 1);
        }
        meta += &format!("unitsize={unit}\n");
        z.write_all(meta.as_bytes())?;
        let mut state = vec![0u8; unit];
        // the lines idle high; the pins start low until their first change
        for (n, s) in sigs.iter().enumerate() {
            if let (Some(c), "byte") = (ch_of[n], s.how) {
                state[c / 8] |= 1 << (c % 8);
            }
        }
        Ok(Sr {
            z,
            rate,
            unit,
            ch_of,
            state,
            next: 0,
            last_idx: vec![None; names.len()],
            pending: BinaryHeap::new(),
            seq: 0,
            buf: Vec::with_capacity(SR_CHUNK * unit),
            chunks: 0,
            widened: vec![0; names.len()],
            names,
            path: path.to_path_buf(),
        })
    }

    fn sample_of(&self, t: i64) -> u64 {
        (t.max(0) as u128 * self.rate as u128 / 1_000_000_000) as u64
    }

    /// Samples up to (not including) `upto`, each the state now.
    fn fill(&mut self, upto: u64) -> Result<()> {
        while self.next < upto {
            let room = (SR_CHUNK - self.buf.len() / self.unit) as u64;
            let n = room.min(upto - self.next);
            for _ in 0..n {
                self.buf.extend_from_slice(&self.state);
            }
            self.next += n;
            if self.buf.len() / self.unit >= SR_CHUNK {
                self.flush()?;
            }
        }
        Ok(())
    }

    fn flush(&mut self) -> Result<()> {
        if self.buf.is_empty() {
            return Ok(());
        }
        self.chunks += 1;
        let opt = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
        self.z.start_file(format!("logic-1-{}", self.chunks), opt)?;
        self.z.write_all(&self.buf)?;
        self.buf.clear();
        Ok(())
    }

    /// The pending changes before sample `before`, in order.
    fn apply_until(&mut self, before: u64) -> Result<()> {
        while self.pending.peek().is_some_and(|Reverse(p)| (p.t as u64) < before) {
            let Reverse(p) = self.pending.pop().unwrap();
            self.fill(p.t as u64)?;
            let (c, b) = p.v;
            if b == 0 {
                self.state[c / 8] &= !(1 << (c % 8));
            } else {
                self.state[c / 8] |= 1 << (c % 8);
            }
        }
        Ok(())
    }
}

impl Sink for Sr {
    fn change(&mut self, t: i64, sig: usize, v: &Val) -> Result<()> {
        let Some(c) = self.ch_of[sig] else { return Ok(()) };
        let b = match v {
            Val::Bit(b) => u8::from(*b != 0), // (let go: drawn high, as the pull-ups most such pins have)
            _ => return Ok(()),
        };
        let raw = self.sample_of(t);
        self.apply_until(raw)?;
        // a change in the same sample as this channel's last one would hide that one: a sample later
        let idx = match self.last_idx[c] {
            Some(l) if l >= raw => {
                self.widened[c] += 1;
                l + 1
            }
            _ => raw,
        };
        self.last_idx[c] = Some(idx);
        self.seq += 1;
        self.pending.push(Reverse(Timed { t: idx as i64, seq: self.seq, v: (c, b) }));
        Ok(())
    }

    fn finish(&mut self, t_end: i64) -> Result<Value> {
        self.apply_until(u64::MAX)?;
        let end = self.sample_of(t_end).max(self.next + 1);
        self.fill(end)?;
        self.flush()?;
        let z = std::mem::replace(&mut self.z, zip::ZipWriter::new(tempfile_null()?));
        z.finish()?;
        let widened: Vec<Value> =
            self.names.iter().zip(&self.widened).filter(|(_, &w)| w > 0).map(|(n, &w)| json!({"channel": n, "pulses": w})).collect();
        Ok(json!({"path": self.path, "samples": self.next, "rate": self.rate, "channels": self.last_idx.len(), "widened": widened}))
    }
}

/// A file to put in the place of the finished zip writer (it is not written to).
fn tempfile_null() -> Result<std::fs::File> {
    let p = std::env::temp_dir().join(format!("scribbler-capture-{}.tmp", std::process::id()));
    let f = std::fs::OpenOptions::new().create(true).truncate(true).write(true).read(true).open(&p)?;
    let _ = std::fs::remove_file(&p);
    Ok(f)
}

// ---- events -> changes, in time order ----

struct Gen<'a> {
    pending: BinaryHeap<Reverse<Timed<(usize, Val)>>>,
    seq: u64,
    last: Vec<i64>,
    line_free: Vec<i64>,
    widened: Vec<u64>,
    sinks: Vec<&'a mut dyn Sink>,
    range: (i64, i64),
}

impl Gen<'_> {
    fn push(&mut self, t: i64, sig: usize, v: Val) {
        self.seq += 1;
        self.pending.push(Reverse(Timed { t, seq: self.seq, v: (sig, v) }));
    }

    fn flush(&mut self, upto: i64) -> Result<()> {
        while self.pending.peek().is_some_and(|Reverse(p)| p.t <= upto) {
            let Reverse(p) = self.pending.pop().unwrap();
            if p.t > self.range.1 {
                continue;
            }
            let t = p.t.max(self.range.0) - self.range.0;
            for s in self.sinks.iter_mut() {
                s.change(t, p.v.0, &p.v.1)?;
            }
        }
        Ok(())
    }
}

fn key_of(ev: &Ev) -> Vec<Key> {
    match ev {
        Ev::Out { pin, .. } | Ev::In { pin, .. } | Ev::Start { pin, .. } => vec![Key::Pin(*pin)],
        Ev::Line { from_chip, .. } => vec![Key::Line(*from_chip), Key::LineByte(*from_chip)],
        Ev::Tmc { driver, bytes, .. } if bytes.len() >= 7 => vec![Key::TmcReg(*driver), Key::TmcData(*driver)],
        Ev::Tmc { driver, .. } => vec![Key::TmcReg(*driver)],
        Ev::Adc { channel, .. } => vec![Key::Adc(*channel)],
        Ev::Mark(_) => vec![Key::Mark],
    }
}

impl<'a> Gen<'a> {
    fn new(sinks: Vec<&'a mut dyn Sink>, n: usize, range: (i64, i64)) -> Gen<'a> {
        Gen { pending: BinaryHeap::new(), seq: 0, last: vec![i64::MIN; n], line_free: vec![i64::MIN; n], widened: vec![0; n], sinks, range }
    }
}

/// Puts the capture's events (up to the end of `g`'s range) through `g` to its sinks, in time order; returns the last
/// moment drawn (a line's last stop bit, or the last event).
fn feed(cap: &Capture, of: &HashMap<(usize, Key), usize>, g: &mut Gen) -> Result<i64> {
    let mut mark_level = 0u8;
    let mut t_end = 0;
    for (t, i, ev) in cap.events()? {
        if t > g.range.1 {
            break;
        }
        g.flush(t)?;
        let c = &cap.chips[i];
        match &ev {
            Ev::Out { pin, level } | Ev::In { pin, level } | Ev::Start { pin, level } => {
                let s = of[&(i, Key::Pin(*pin))];
                let mut tt = t;
                if tt <= g.last[s] {
                    tt = g.last[s] + c.pulse_ns; // a pulse with no width (a simulated chip's step): widened
                    g.widened[s] += 1;
                }
                g.last[s] = tt;
                g.push(tt, s, Val::Bit(*level));
            }
            Ev::Line { from_chip, bytes } => {
                let s = of[&(i, Key::Line(*from_chip))];
                let sb = of[&(i, Key::LineByte(*from_chip))];
                let bit = (1e9 / c.baud as f64).round() as i64;
                for &b in bytes {
                    let start = t.max(g.line_free[s]);
                    g.push(start, sb, Val::Bits(u64::from(b)));
                    g.push(start, s, Val::Bit(0));
                    for k in 0..8 {
                        g.push(start + bit * (k + 1), s, Val::Bit(b >> k & 1));
                    }
                    g.push(start + bit * 9, s, Val::Bit(1));
                    g.line_free[s] = start + bit * 10;
                    t_end = t_end.max(start + bit * 10);
                }
            }
            Ev::Tmc { driver, bytes, .. } => {
                if let Some(&r) = bytes.get(2) {
                    g.push(t, of[&(i, Key::TmcReg(*driver))], Val::Bits(u64::from(r)));
                }
                if bytes.len() >= 7 {
                    let v = u32::from_be_bytes([bytes[3], bytes[4], bytes[5], bytes[6]]);
                    g.push(t, of[&(i, Key::TmcData(*driver))], Val::Bits(u64::from(v)));
                }
            }
            Ev::Adc { channel, value } => g.push(t, of[&(i, Key::Adc(*channel))], Val::Real(*value as f64)),
            Ev::Mark(_) => {
                mark_level ^= 1;
                g.push(t, of[&(0, Key::Mark)], Val::Bit(mark_level));
            }
        }
        t_end = t_end.max(t);
    }
    g.flush(i64::MAX)?;
    Ok(t_end)
}

/// Exports a capture (its folder): messages.txt and the dictionaries always, the VCD and the .sr as asked, README.txt.
pub fn export(dir: &Path, o: &Opts) -> Result<Value> {
    let mut cap = Capture::open(dir)?;
    if cap.chips.is_empty() {
        anyhow::bail!("{}: the capture has no chip's events", dir.display());
    }
    let range = (o.from_ns.unwrap_or(0).max(0), o.to_ns.unwrap_or(i64::MAX));
    let msgs = messages(&mut cap, range)?;
    // the signals there are, and the capture's end
    let mut present = BTreeMap::new();
    let mut t_last = 0;
    for (t, i, ev) in cap.events()? {
        for k in key_of(&ev) {
            present.insert((if k == Key::Mark { 0 } else { i }, k), ());
        }
        t_last = t_last.max(t);
    }
    let t_stop = cap.chips.iter().map(|c| c.t_end - cap.t0).max().unwrap_or(0).max(t_last);
    let (mut sigs, of) = signals(&cap, &present);
    // as fast as the fastest line needs (its bits are drawn at its baud; the pins have no rate of their own)
    let fastest = present.keys().filter(|(_, k)| matches!(k, Key::Line(_))).map(|&(i, _)| cap.chips[i].baud).max().unwrap_or(0);
    let rate = o.rate.unwrap_or_else(|| rate_for(fastest));
    // the channels that never change are left out of the .sr: they say no more than their level (README.txt lists it),
    // and each is a trace PulseView draws again for every movement of the pointer (on a Wayland desktop, 28 traces on a
    // large scaled screen put it seconds behind the mouse)
    let mut left_out = Vec::new();
    if o.sr && !o.all_channels {
        let mut probe = Probe { level: vec![None; sigs.len()], changed: vec![false; sigs.len()] };
        let mut g = Gen::new(vec![&mut probe], sigs.len(), range);
        feed(&cap, &of, &mut g)?;
        drop(g);
        if (0..sigs.len()).any(|k| sigs[k].sr && probe.changed[k]) {
            for (k, s) in sigs.iter_mut().enumerate().filter(|(k, s)| s.sr && !probe.changed[*k]) {
                s.sr = false;
                let level = match probe.level[k] {
                    Some(1) => "high",
                    Some(_) => "low",
                    None => "not seen in this part",
                };
                left_out.push(json!({"channel": s.sr_name, "level": level}));
            }
        }
    }
    let stem = match &o.out {
        Some(p) if p.is_dir() => p.join("capture"),
        Some(p) => p.with_extension(""),
        None => dir.join("capture"),
    };
    let about = format!("printer {} - {}", cap.info["printer"].as_str().unwrap_or(""), cap.info["started_utc"].as_str().unwrap_or(""));
    let mut vcd = if o.vcd { Some(Vcd::new(&stem.with_extension("vcd"), &sigs, &about)?) } else { None };
    let mut sr = if o.sr { Some(Sr::new(&stem.with_extension("sr"), &sigs, rate)?) } else { None };
    let mut sinks: Vec<&mut dyn Sink> = Vec::new();
    if let Some(v) = vcd.as_mut() {
        sinks.push(v);
    }
    if let Some(s) = sr.as_mut() {
        sinks.push(s);
    }
    let mut g = Gen::new(sinks, sigs.len(), range);
    let t_end = if o.vcd || o.sr { feed(&cap, &of, &mut g)? } else { 0 };
    let t_end = t_end.max(t_stop).min(range.1) - range.0;
    let widened_edges: Vec<Value> = sigs
        .iter()
        .zip(&g.widened)
        .filter(|(_, &w)| w > 0)
        .map(|(s, &w)| json!({"signal": format!("{}.{}", s.scope, s.vcd_name), "pulses": w}))
        .collect();
    drop(g);
    let vcd_out = match vcd.as_mut() {
        Some(v) => Some(v.finish(t_end)?),
        None => None,
    };
    let mut sr_out = match sr.as_mut() {
        Some(s) => Some(s.finish(t_end)?),
        None => None,
    };
    if let Some(s) = sr_out.as_mut() {
        s["left_out"] = json!(left_out);
        let samples = s["samples"].as_u64().unwrap_or(0);
        if samples > SR_SAMPLES_WARN {
            let name = dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            s["note"] = json!(format!(
                "{} million samples: each time a decoder is added or changed, PulseView decodes the whole file again, which \
                 takes about {:.0} s on a fast desktop. For a shorter file, export a part: scribbler capture <printer> export \
                 {name} --from S --to S",
                samples / 1_000_000,
                samples as f64 * 0.08e-6
            ));
        }
    }
    let readme = readme(&cap, &sigs, &msgs, &widened_edges, sr_out.as_ref(), range, t_end)?;
    std::fs::write(cap.dir.join("README.txt"), &readme)?;
    Ok(json!({
        "dir": cap.dir, "vcd": vcd_out, "sr": sr_out, "messages": msgs,
        "signals": sigs.len(), "duration_s": secs(t_end), "widened": widened_edges,
        "chips": cap.chips.iter().map(|c| json!({"name": c.name, "simulated": c.simulated, "events": c.events,
            "dictionary": c.dict_from, "baud": c.baud, "baud_nominal": c.baud_nominal, "waited_s": secs(c.waited_ns)})).collect::<Vec<_>>(),
    }))
}

fn readme(
    cap: &Capture,
    sigs: &[Sig],
    msgs: &Value,
    widened: &[Value],
    sr: Option<&Value>,
    range: (i64, i64),
    t_end: i64,
) -> Result<String> {
    let i = &cap.info;
    let mut r = String::new();
    r += "scribbler logic analyzer capture\n================================\n\n";
    r += &format!("Printer: {} ({})\n", i["printer"].as_str().unwrap_or("?"), i["model"].as_str().unwrap_or("?"));
    r += &format!("Started: {}\n", i["started_utc"].as_str().unwrap_or("?"));
    r += &format!("Mode: {}\n", i["mode"].as_str().unwrap_or("stream"));
    if let Some(trig) = i["saved_by"].as_str() {
        r += &format!("Saved by: {trig}\n");
    }
    r += &format!("Length: {:.6} s", secs(t_end));
    if range.0 > 0 || range.1 < i64::MAX {
        r += &format!(
            " (exported from {:.6} s{})",
            secs(range.0),
            if range.1 < i64::MAX { format!(" to {:.6} s", secs(range.1)) } else { String::new() }
        );
    }
    r += "\n\n";
    r += "Time\n----\nAll times are on the printer's clock, shared by all of its emulators (the host's clock, slowed down when the\n";
    r += "printer's lag control slows it), in ns since the start of the capture. An emulated chip's events are timestamped at\n";
    r += "the instruction that caused them (8 ns per instruction); a simulated chip's at the time Klipper's clock gives for them.\n\n";
    r += "Chips\n-----\n";
    for c in &cap.chips {
        r += &format!(
            "{}: {} ({}), {} events; dictionary {}; line {}{}\n",
            c.name,
            if c.simulated { "simulated" } else { "emulated" },
            c.family,
            c.events,
            c.dict_from,
            if c.baud_nominal {
                format!("without a baud rate (USB or CAN), drawn at {NOMINAL_BAUD} baud")
            } else {
                format!("{} baud", c.baud)
            },
            if c.waited_ns > 0 {
                format!("; the chip waited {:.3} s for the disk (the printer's clock ran slower meanwhile)", secs(c.waited_ns))
            } else {
                String::new()
            },
        );
        if c.simulated {
            r += &format!("  step pulses with no width widened to {} ns: {}\n", c.pulse_ns, c.pulse_from);
        }
    }
    r += "\nHow each signal was captured\n----------------------------\n";
    r += "edge: the pin level as the chip drove it (or as the printer drove the chip's input).\n";
    r += "byte: the exact bytes, at the time the chip received or sent them; the bits are drawn from that time at the line's\n";
    r += "  baud rate, one byte after another.\n";
    r += "transaction: the bytes and time of a bus transfer; the individual bits are not seen.\n";
    r += "value: a number (an ADC reading, at the moment the firmware took it).\n";
    r += "reconstructed: derived, not seen on any wire (a widened pulse).\n\n";
    for s in sigs {
        r += &format!("{}.{} [{}]: {}\n", s.scope, s.vcd_name, s.how, s.about);
    }
    if !widened.is_empty() {
        r += "\nWidened pulses (reconstructed): pulses with no width, where a pin changed twice at the same time\n";
        for w in widened {
            r += &format!("  {}: {}\n", w["signal"].as_str().unwrap_or(""), w["pulses"]);
        }
    }
    if let Some(sr) = sr {
        r += &format!(
            "\nThe .sr file: {} at {} samples per second; undriven pins are drawn high. ADC readings and driver datagrams\nare only in the VCD. Pulses shorter than one sample are widened to one sample (reconstructed):\n",
            sr["path"].as_str().unwrap_or(""),
            sr["rate"]
        );
        for w in sr["widened"].as_array().into_iter().flatten() {
            r += &format!("  {}: {}\n", w["channel"].as_str().unwrap_or(""), w["pulses"]);
        }
        let left = sr["left_out"].as_array().cloned().unwrap_or_default();
        if !left.is_empty() {
            r += "Left out of the .sr because they never change (they are in the VCD; export with --all-channels to keep them):\n";
            for c in left {
                r += &format!("  {}: {}\n", c["channel"].as_str().unwrap_or(""), c["level"].as_str().unwrap_or(""));
            }
        }
        if let Some(n) = sr["note"].as_str() {
            r += &format!("{n}\n");
        }
    }
    let marks = msgs["marks"].as_array().cloned().unwrap_or_default();
    if !marks.is_empty() {
        r += "\nMarks\n-----\n";
        for m in marks {
            r += &format!("{:>12.6} s  {}\n", m["t"].as_f64().unwrap_or(0.0), m["text"].as_str().unwrap_or(""));
        }
    }
    r += &format!(
        "\nKlipper's messages: {} in {} blocks (messages.txt); {} bytes outside a block.\n",
        msgs["messages"], msgs["blocks"], msgs["skipped_bytes"]
    );
    r += "\nOpen capture.sr in PulseView: install the Klipper decoder with `scribbler capture decoder --install`, add the UART\n";
    r += "decoder (it takes the first chip's line to the chip as RX and the line from it as TX; pick another chip's there), set\n";
    r += "its baud rate and stack \"Klipper\" on it (if it can't learn the dictionary from the capture, set its dictionary\n";
    r += "option to the chip's .dict.json). capture.vcd opens in GTKWave.\n";
    r += "On a Linux Wayland desktop, PulseView draws every channel again for each movement of the pointer and can fall\n";
    r += "behind on a large, scaled screen; if it lags, start it with QT_QPA_PLATFORM=xcb.\n";
    Ok(r)
}
