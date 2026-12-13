//! The hardware as a netlist of components, phase 1 (~/scribbler-work/src/hw-netlist-design.md,
//! accepted 2026-12-04): a printer's `hardware.json` of **format 3** says what is in the machine
//! and what is connected to what - boards (library definitions, by id), the parts plugged into
//! their connectors or raw pins, and the mechanics they move. The firmware's printer.cfg is not
//! read to build the machine and never written.
//!
//! - `jsonc`: the file as written by hand (`//` comments), with the line of every value.
//! - this file: the library definitions a machine uses (`Defs`, pinned in `hardware.lock.json`),
//!   the reader and validator (`read`: every message with its line and path), and what a
//!   printer's start does with the file (`at_start`).
//! - `bridge`: the compiler from a machine to **today's printer.json** (cfg.rs's order and
//!   arithmetic, so that the simulator's fixed tables are fed exactly as before), with a plain
//!   report of what today's runtime does not carry and a refusal where it cannot run the machine.
//! - `adopt`: gives an existing printer its hardware file (at its start, or `scribbler hw ID adopt`): its model's
//!   template where the bridge then makes byte for byte the printer.json its printer.cfg gave, else a draft
//!   from its own printer.cfg, what differs listed.
//!
//! Every printer runs from its format 3 hardware.json. One made by an earlier version (it followed its
//! printer.cfg through cfg.rs, or had a format 1 file) is given one at its next start (`adopt::at_start`).
//!
//! - `run`: each controller chip's run mode ("run": emulated | simulated), which the file owns
//!   (phase 2): read at a start, changed in place by `hw ID run`, `set ID chips=` and the
//!   Hardware dial, with nothing of it kept in machine.json.
//!
//! - `lint`: the config check (phase 3) - what printer.cfg expects on each pin against what the
//!   machine has there; reported, acknowledged in the file (`"ack"`), never blocking a start
//!   unless asked (`--strict`).
//!
//! - `edit`: the file changed by command, in place (phase 4) - a value set, a part plugged
//!   elsewhere, added, removed, renamed - and the save history: `history`, `undo`, `revert`.
//!   A board or a chip can be disabled like a part (`read`), with everything on it.
//!
//! Not here yet (later phases of the design): templates for other models, kits, swapping a
//! board, the export of configuration lines from a format 3 machine.

pub mod adopt;
pub mod boxes;
pub mod bridge;
pub mod draft;
pub mod draft_boards;
#[cfg(test)]
mod draft_tests;
pub mod edit;
pub mod export;
pub mod holders;
pub mod identity;
pub mod jsonc;
pub mod kit;
pub mod lint;
pub mod net;
pub mod own;
pub mod review;
pub mod run;
pub mod schema;
pub mod unknown;
pub mod update;
pub mod view;

use super::library;
use indexmap::IndexMap;
use serde_json::{json, Map, Value};
use std::path::Path;

/// The machine file's format this module reads.
pub const FORMAT: u64 = 3;

/// The lock file beside it: every library definition the machine uses, as it was when the
/// machine took it. Written by tools only.
pub const LOCK: &str = "hardware.lock.json";

/// The format 1 file a printer had before it was adopted, kept beside the new one.
pub const BEFORE: &str = "hardware.format1.json";

/// A format 3 file and its lock, kept when an earlier version took a printer back to its printer.cfg (its
/// `hw ID unadopt`, removed since): the next start or `adopt` takes the file up again if it still gives the printer.
pub const KEPT: &str = "hardware.format3.json";
pub const KEPT_LOCK: &str = "hardware.format3.lock.json";

/// Earlier saves of the file, the newest 20 (`run::save`).
pub const HISTORY: &str = "hw-history";

/// The printer's moves between following its printer.cfg (Legacy) and a hardware file of its own: when,
/// how (by itself at a start, by hand, with differences accepted), from which template, and back
/// (`adopt::moves`; the newest 20).
pub const MOVES: &str = "hardware.moves.json";

/// The printer.json a printer had, following its printer.cfg, when it moved to its own hardware file (kept for
/// the record: what the new file was compared with).
pub const LEGACY_JSON: &str = "printer.legacy.json";

/// Does this printer run from a format 3 hardware file? (Also true for one whose file cannot be
/// read any more but whose lock file is there: its start must say what is wrong with the file,
/// not fall back to printer.cfg behind the user's back.)
pub fn adopted(dir: &Path) -> bool {
    let Ok(text) = std::fs::read_to_string(dir.join(super::FILE)) else { return false };
    match jsonc::parse(&text) {
        Ok(doc) => doc.value["format"] == json!(FORMAT),
        Err(_) => dir.join(LOCK).is_file(),
    }
}

/// The bed as a hardware file has it, for the views (status "bed"): its size, x and y
/// (mechanics.bodies.bed.size), and how far Z travels (the top of mechanics.joints.z.range), mm. None
/// without a bed size; the height None without a Z range.
pub fn bed_of(file: &Value) -> Option<(f64, f64, Option<f64>)> {
    let mech = &file["mechanics"];
    let size = &mech["bodies"]["bed"]["size"];
    let (x, y) = (size[0].as_f64().filter(|v| *v > 0.0)?, size[1].as_f64().filter(|v| *v > 0.0)?);
    Some((x, y, mech["joints"]["z"]["range"][1].as_f64().filter(|v| *v > 0.0)))
}

/// The same out of the printer's own hardware file in `dir` (None: it has none, or it cannot be read).
pub fn bed(dir: &Path) -> Option<(f64, f64, Option<f64>)> {
    let text = std::fs::read_to_string(dir.join(super::FILE)).ok()?;
    let doc = jsonc::parse(&text).ok()?;
    if doc.value["format"] != json!(FORMAT) {
        return None;
    }
    bed_of(&doc.value)
}

#[derive(Debug, Clone, Copy, PartialEq, PartialOrd)]
pub enum Level {
    /// for information: a consequence
    Info,
    /// it runs, but differs from what was written
    Warning,
    /// it cannot run
    Error,
}

/// One thing to say about a machine file.
#[derive(Debug, Clone, PartialEq)]
pub struct Issue {
    pub level: Level,
    pub line: Option<usize>,
    /// where in the file ("parts.stepper_x.on"); empty: the machine as a whole
    pub path: String,
    pub what: String,
    /// one of the strict check's findings (a key that is not known, a pin used twice across parts, nets and
    /// on-board parts, a relation that does not hold): an error - except in a file from before that check
    /// (`Defs::lenient`), where it is a warning that still says so
    pub strict: bool,
}

impl Issue {
    /// "hardware.json:14  parts.stepper_x.on: board "main" has no connector X_MOTR (did you mean X_MOTOR?)"
    pub fn say(&self) -> String {
        let at = match self.line {
            Some(l) => format!("{}:{l}", super::FILE),
            None => super::FILE.to_string(),
        };
        if self.path.is_empty() {
            format!("{at}  {}", self.what)
        } else {
            format!("{at}  {}: {}", self.path, self.what)
        }
    }
}

/// The library definitions a machine is read with: those of its lock file, and the library's
/// own for whatever the lock does not have.
#[derive(Debug, Clone, Default)]
pub struct Defs {
    /// "boards/creality/ke-mainboard" -> the definition
    pub locked: IndexMap<String, Value>,
    /// the printer's file is from before the strict check and never passed it (its lock does not say "strict"):
    /// that check's findings are warnings, and the machine is read as it was before
    pub lenient: bool,
}

impl Defs {
    /// The library as compiled into this program.
    pub fn library() -> Defs {
        Defs::default()
    }

    pub fn from_lock(lock: &Value) -> Defs {
        let locked = lock["definitions"].as_object().into_iter().flatten().map(|(k, v)| (k.clone(), v["definition"].clone())).collect();
        Defs { locked, lenient: lock["strict"] != true }
    }

    pub fn get(&self, kind: &str, id: &str) -> Option<&Value> {
        self.locked.get(&format!("{kind}/{id}")).or_else(|| library::get(kind, id))
    }

    /// The id a board's entry of the file is read with: its "is", or "is@N" where the entry names a revision
    /// ("rev": N) other than the one the lock first took - a board correction taken since (`update`) is kept
    /// beside the first ("boards/ID@N"), so that `hw ID undo` (the entry without its "rev") goes back to it.
    pub fn board_id(&self, entry: &Value) -> Option<String> {
        let is = entry["is"].as_str()?;
        let Some(rev) = entry["rev"].as_u64() else { return Some(is.to_string()) };
        let first = self.get("boards", is).and_then(|d| d["rev"].as_u64()).unwrap_or(0);
        Some(if first == rev { is.to_string() } else { format!("{is}@{rev}") })
    }

    /// A board's entry of the file: its definition (`board_id`).
    pub fn board(&self, entry: &Value) -> Option<&Value> {
        self.get("boards", &self.board_id(entry)?)
    }

    /// The lock file's contents for these definitions (kind/id): each with its revision and its
    /// whole text, so that a later change of the library does not change this printer unasked.
    pub fn lock(&self, used: &[String]) -> Value {
        let mut defs = Map::new();
        for key in used {
            let Some((kind, id)) = key.split_once('/') else { continue };
            if let Some(d) = self.get(kind, id) {
                defs.insert(key.clone(), json!({"rev": d["rev"].as_u64().unwrap_or(0), "hash": hash(d), "definition": d}));
            }
        }
        let mut lock = json!({
            "format": 1,
            "about": "Written by scribbler, not by hand: the library definitions this printer's hardware.json uses, as they were when it took them. The printer runs from these.",
        });
        // (the file passed the strict check, or was made after it: held to it from now on)
        if !self.lenient {
            lock["strict"] = json!(true);
        }
        lock["definitions"] = Value::Object(defs);
        lock
    }

    /// Definitions of the lock the library now has a newer revision of: (kind/id, the lock's, the library's). A
    /// board's corrections taken since ("boards/ID@N") count as the lock's.
    pub fn newer_in_library(&self) -> Vec<(String, u64, u64)> {
        self.locked
            .iter()
            .filter(|(k, _)| !k.contains('@'))
            .filter_map(|(k, d)| {
                let (kind, id) = k.split_once('/')?;
                let later = self
                    .locked
                    .iter()
                    .filter(|(l, _)| l.split_once('@').is_some_and(|(base, _)| base == k))
                    .filter_map(|(_, d)| d["rev"].as_u64());
                let mine = later.chain(d["rev"].as_u64()).max().unwrap_or(0);
                let lib = library::get(kind, id)?["rev"].as_u64().unwrap_or(0);
                (lib > mine).then(|| (k.clone(), mine, lib))
            })
            .collect()
    }
}

/// A definition's fingerprint, kept in the lock beside it ("hash"): where the definition no longer gives it, the
/// lock was edited by hand, and a correction from the library does not overwrite it (`update`).
pub fn hash(def: &Value) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(serde_json::to_string(def).unwrap_or_default().as_bytes()).iter().take(12).map(|b| format!("{b:02x}")).collect()
}

impl Defs {
    /// The lock's entry of a definition was edited by hand since scribbler wrote it (its "hash" no longer fits; a
    /// lock written before the hash was kept cannot tell, and is taken as written).
    pub fn edited_by_hand(lock: &Value, key: &str) -> bool {
        let e = &lock["definitions"][key];
        e["hash"].as_str().is_some_and(|h| h != hash(&e["definition"]))
    }
}

/// A chip's pin: the chip by its place among the machine's chips (the simulator numbers them so).
#[derive(Debug, Clone, PartialEq)]
pub struct Pin {
    pub chip: usize,
    pub pin: String,
}

impl Pin {
    /// As printer.json writes it: "0:PC2".
    pub fn text(&self) -> String {
        format!("{}:{}", self.chip, self.pin)
    }
}

/// A controller chip of the machine, in the machine's order (boards as written, a board's chips
/// as its definition lists them).
#[derive(Debug, Clone)]
pub struct Chip {
    pub board: String,
    /// its name in the machine: the board definition's, or the board's own word for it where one board is used several
    /// times ("chips": {"head": {"name": "e1"}} - the Snapmaker U1's four tool heads); the configuration's name for it
    pub id: String,
    /// its name in the board's definition (what the definition's connectors and the file's "chips" key write)
    pub def: String,
    /// the SoC's own core (the T113's RISC-V core: the SPARKX i8's own board): on the host board, run by an emulator of
    /// its own and described apart ("core"); what is on its pins is not simulated yet. Such chips come last.
    pub core: bool,
    pub family: String,
    /// how its firmware files begin in the printer's fw/ folder ("mcu0_"), where the board says
    pub firmware: Option<String>,
    /// or the one file its firmware is, by name ("eBoard.hex": a chip whose builds do not name themselves)
    pub firmware_file: Option<String>,
    /// the wiring of the board around it that the chip's emulator knows by name (the description's "board": "creator5")
    pub wiring: Option<String>,
    /// the crystal on its board, Hz (the board's "crystal_hz": an emulated STM32F4's HSE)
    pub crystal_hz: Option<u64>,
    /// the boot loader in front of its program, by the ID it gives (the board's "loader": Creality's "mcu0_120_G32")
    pub loader: Option<String>,
    /// the chip of the machine whose firmware runs in this one where the package has none of its own (the board's
    /// "stand_in": {"of": "nozzle", "cfg_name": "bed_mcu"} - the Hi's chip under the bed), and what the
    /// configuration calls this chip
    pub stand_in: Option<(String, String)>,
    /// the host's device its line ends on ("/dev/ttyS1"), from the nets
    pub serial: Option<String>,
    /// how it runs: "emulated" (its firmware in an emulated processor; also when the file says
    /// nothing) or "simulated" (our model of it)
    pub run: String,
    /// the file says "unproven": true beside it: simulated although not seen through a print on this model
    pub unproven: bool,
    /// simulated with the dictionary of a file chosen for it (`simdict`): its copy in the printer's folder,
    /// "chip-dict/mcu/FILE" ("dict" beside "run")
    pub dict: Option<String>,
    /// its serial number, where the file says it: what Klipper's USB device name ends in (`identity`)
    pub uid: Option<String>,
    /// its name on a CAN bus, where it is on one (`identity`)
    pub canbus_uuid: Option<String>,
    /// its line to the host is a CAN bus (a net with "can")
    pub can: Option<identity::Can>,
}

impl Chip {
    /// where the file has it: "boards.main.chips.mcu"
    pub fn path(&self) -> String {
        format!("boards.{}.chips.{}", self.board, self.def)
    }
}

/// A stepper driver soldered onto a board, as a motor plugged into its socket sees it.
#[derive(Debug, Clone)]
pub struct Driver {
    /// its name on the board ("drv_x")
    pub id: String,
    pub is: String,
    /// "uart", "none", or "in-chip" (the chip's own H-bridges: no driver chip at all)
    pub interface: String,
    pub params: Map<String, Value>,
    /// the names of its parameters that the firmware sets at run time -> the Klipper key, and whether the key is
    /// in the driver's own section (`cfg`) instead of the motor's
    pub by_firmware: Vec<(String, String, bool)>,
    /// the section of the firmware's configuration that is about this driver, where the board says ("mclib stepper_y")
    pub cfg: Option<String>,
}

/// A part of the machine, resolved: its type's rule, the chip pins of its signals, its values.
#[derive(Debug, Clone)]
pub struct Part {
    pub id: String,
    pub is: String,
    /// which of the bridge's rules lowers it ("motor", "hotend", "fan" ...)
    pub rule: String,
    /// its signals by name ("gate", "signal", "step", "dir", "uart" ...)
    pub signals: IndexMap<String, Pin>,
    /// what its connector says of the line ("active": "low", "pull": "up" ...)
    pub connector: Value,
    /// its type's parameters with the instance's values over the defaults
    pub params: Map<String, Value>,
    pub driver: Option<Driver>,
    /// the part as written
    pub raw: Value,
    /// Klipper's section for it ("cfg", else its id)
    pub cfg: String,
    /// plugged into a port of another part rather than a board ("on": "cfs_cable.RS485"): (that part, its port)
    pub on_part: Option<(String, String)>,
}

/// A machine read and resolved against its definitions.
#[derive(Debug, Clone, Default)]
pub struct Machine {
    pub title: String,
    pub chips: Vec<Chip>,
    pub parts: Vec<Part>,
    pub mechanics: Value,
    pub notes: Vec<String>,
    /// the definitions it uses (kind/id), for the lock file
    pub uses: Vec<String>,
    /// the parts the file keeps but says are not fitted (`"enabled": false`), as written: id -> part.
    /// They are not built into the machine; what refers to one by name still finds its name.
    pub disabled: IndexMap<String, Value>,
    /// the boards and chips the file keeps but says are not fitted, each with what went with it
    pub off: Vec<Off>,
    /// plain lines between two chips (a net that joins two "line" connectors), each with its two ends as written
    pub wires: Vec<Wire>,
    /// the figures a calibration finds, read from the printer's configuration at each start (`"calibration"`)
    pub calibration: Vec<Calibrated>,
    /// what the machine shares with filament boxes when some are fitted (`"boxes"`; `boxes`)
    pub boxes: Option<boxes::Boxes>,
    /// the emulated computer its host board is (boards.json's board and variant: the board file's "host")
    pub host: Option<(String, Option<String>)>,
}

/// A calibration figure: a number of the file that is not hardware but what a calibration of the
/// firmware measured on this one printer and wrote into its configuration (a tool holder's place, a
/// nozzle's offset, where the probe and the cup are). The bridge reads it from the configuration at
/// each start, as it reads the values the firmware imposes on hardware; the number written in the
/// file is used only where the configuration has none. `"calibration": {"mechanics.changer.docks[0].at[0]":
/// {"section": "creator5_toolchanger", "key": "t0_dock_x"}}`; with `"minus": KEY` the figure is the
/// difference of two keys of the section (rounded to a thousandth), with `"or": N` the first key is N
/// where the section does not have it.
#[derive(Debug, Clone, PartialEq)]
pub struct Calibrated {
    /// the number it gives: its path in the file ("mechanics.tools[1].nozzle[0]", "parts.probe.mount.at[0]")
    pub sets: String,
    pub section: String,
    pub key: String,
    pub minus: Option<String>,
    pub or: Option<f64>,
}

/// A line between two chips' pins: a net of the file that joins two connectors of type "line".
#[derive(Debug, Clone, PartialEq)]
pub struct Wire {
    pub a: Pin,
    pub b: Pin,
    /// its ends as the file writes them ("main.PROBE_SYNC", "bed.PROBE_SYNC")
    pub ends: [String; 2],
}

/// A board or a chip with `"enabled": false`: it stays in the file with everything plugged into
/// it, and neither it nor those parts are built into the machine.
#[derive(Debug, Clone, PartialEq)]
pub struct Off {
    pub board: String,
    /// the one chip of the board that is disabled (None: the whole board)
    pub chip: Option<String>,
    /// where the file says so ("boards.main.enabled")
    pub path: String,
    /// the chips that are not built
    pub chips: Vec<String>,
    /// the parts on them, which go with them
    pub parts: Vec<String>,
}

impl Off {
    /// "board main" / "chip mcu of board main"
    pub fn name(&self) -> String {
        match &self.chip {
            Some(c) => format!("chip {c} of board {}", self.board),
            None => format!("board {}", self.board),
        }
    }
}

impl Machine {
    pub fn part(&self, id: &str) -> Option<&Part> {
        self.parts.iter().find(|p| p.id == id)
    }
}

/// A part's plain name, for a report or a window: the file's own `"label"` where it gives one, else made from what
/// the part is and does ("X motor", "Hot end heater", "Bed thermistor", "X end switch"), else its id in words.
pub fn plain_name(id: &str, rule: &str, raw: &Value) -> String {
    if let Some(label) = raw["label"].as_str().filter(|l| !l.trim().is_empty()) {
        return label.to_string();
    }
    let words = |s: &str| {
        let s = s.replace('_', " ");
        let mut c = s.chars();
        c.next().map(|f| f.to_uppercase().collect::<String>() + c.as_str()).unwrap_or_default()
    };
    let of = |what: &str| match what {
        "hotend" => "Hot end".to_string(),
        "bed_heater" | "heater_bed" | "bed" => "Bed".to_string(),
        other => words(other),
    };
    match rule {
        "motor" => match raw["drives"].as_str() {
            Some("e") => "Extruder motor".to_string(),
            Some(j) => format!("{} motor", j.to_uppercase()),
            None => words(id),
        },
        "endstop" => raw["at"]["joint"].as_str().map(|j| format!("{} end switch", j.to_uppercase())).unwrap_or_else(|| words(id)),
        "hotend" => "Hot end heater".to_string(),
        "bed" => "Bed heater".to_string(),
        "thermistor" => match (raw["senses"].as_str(), raw["mount"]["body"].as_str()) {
            (Some(h), _) => format!("{} thermistor", of(h)),
            (None, Some("chamber")) => "Chamber thermistor".to_string(),
            _ => words(id),
        },
        _ => words(id),
    }
}

pub(crate) fn is_id(s: &str) -> bool {
    !s.is_empty() && s.chars().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '_')
}

/// The nearest of `among` to a name written wrongly, if one is near.
fn nearest<'a>(name: &str, among: impl Iterator<Item = &'a String>) -> Option<&'a String> {
    fn distance(a: &str, b: &str) -> usize {
        let (a, b): (Vec<char>, Vec<char>) = (a.to_lowercase().chars().collect(), b.to_lowercase().chars().collect());
        let mut row: Vec<usize> = (0..=b.len()).collect();
        for i in 1..=a.len() {
            let mut last = row[0];
            row[0] = i;
            for j in 1..=b.len() {
                let old = row[j];
                row[j] = (row[j] + 1).min(row[j - 1] + 1).min(last + usize::from(a[i - 1] != b[j - 1]));
                last = old;
            }
        }
        row[b.len()]
    }
    among.map(|c| (distance(name, c), c)).filter(|(d, c)| *d <= 2.max(c.len() / 3)).min_by_key(|(d, _)| *d).map(|(_, c)| c)
}

pub(crate) fn meant<'a>(name: &str, among: impl Iterator<Item = &'a String>) -> String {
    nearest(name, among).map(|n| format!(" (did you mean {n}?)")).unwrap_or_default()
}

/// A chip family's analogue inputs, for a message: "PA0-PA7, PB0-PB1, PC0-PC5".
fn analogue_inputs(chip: &Value) -> String {
    let pins: Vec<&String> = chip["adc"].as_object().map(|a| a.keys().collect()).unwrap_or_default();
    let mut runs: Vec<(String, u32, u32)> = Vec::new();
    for p in pins {
        let (port, n) = (p[..2].to_string(), p[2..].parse::<u32>().unwrap_or(0));
        match runs.last_mut() {
            Some((last, _, hi)) if *last == port && *hi + 1 == n => *hi = n,
            _ => runs.push((port, n, n)),
        }
    }
    runs.iter()
        .map(|(port, lo, hi)| if lo == hi { format!("{port}{lo}") } else { format!("{port}{lo}-{port}{hi}") })
        .collect::<Vec<_>>()
        .join(", ")
}

struct Reading<'a> {
    doc: &'a jsonc::Doc,
    issues: Vec<Issue>,
    /// board id in the machine -> (its definition's id, the definition)
    boards: IndexMap<String, (String, &'a Value)>,
    chips: Vec<Chip>,
    uses: Vec<String>,
    wires: Vec<Wire>,
    lenient: bool,
}

impl<'a> Reading<'a> {
    fn say(&mut self, level: Level, path: &str, what: String) {
        self.issues.push(Issue { level, line: self.doc.line(path), path: path.to_string(), what, strict: false });
    }

    fn error(&mut self, path: &str, what: String) {
        self.say(Level::Error, path, what);
    }

    /// A finding of the strict check: an error; in a file from before that check a warning, and the machine is
    /// built as it was before.
    fn strict(&mut self, path: &str, what: String) {
        let level = if self.lenient { Level::Warning } else { Level::Error };
        self.issues.push(Issue { level, line: self.doc.line(path), path: path.to_string(), what, strict: true });
    }

    fn used(&mut self, kind: &str, id: &str) {
        let key = format!("{kind}/{id}");
        if !self.uses.contains(&key) {
            self.uses.push(key);
        }
    }

    fn chip_index(&self, board: &str, chip: &str) -> Option<usize> {
        self.chips.iter().position(|c| c.board == board && (c.id == chip || c.def == chip))
    }

    /// "mcu.PC2" inside a board's definition -> the pin
    fn board_pin(&self, board: &str, text: &str) -> Option<Pin> {
        let (chip, pin) = text.split_once('.')?;
        Some(Pin { chip: self.chip_index(board, chip)?, pin: pin.to_string() })
    }

    /// A raw pin of the machine, "main.mcu.PA8", checked against the chip's family.
    fn raw_pin(&mut self, path: &str, text: &str) -> Option<Pin> {
        let words: Vec<&str> = text.split('.').collect();
        let [board, chip, pin] = words[..] else { return None };
        let i = self.chip_index(board, chip)?;
        let family = self.chips[i].family.clone();
        if !library::chip_has_pin(&family, pin) {
            self.error(path, format!("{text}: a {family} has no pin {pin}"));
            return None;
        }
        Some(Pin { chip: i, pin: pin.to_string() })
    }
}

/// Reads a machine file against its definitions: the machine (None where an error stops it) and
/// everything there is to say, each with its line.
///
/// A board or a chip with `"enabled": false` is read with the rest (what is plugged into it must
/// still be right) and then taken out of the machine with every part that has a line on it - as
/// if the board were unplugged. The host board is the printer's own computer and cannot be.
pub fn read(doc: &jsonc::Doc, defs: &Defs) -> (Option<Machine>, Vec<Issue>) {
    let mut off: Vec<Off> = Vec::new();
    let mut said: Vec<Issue> = Vec::new();
    let mut whole = doc.clone();
    for (id, b) in doc.value["boards"].as_object().into_iter().flatten() {
        let mut flags = vec![(format!("boards.{id}.enabled"), None)];
        flags
            .extend(b["chips"].as_object().into_iter().flatten().map(|(c, _)| (format!("boards.{id}.chips.{c}.enabled"), Some(c.clone()))));
        for (path, chip) in flags {
            let parent = path.rsplit_once('.').map(|(p, _)| p.to_string()).unwrap_or_default();
            match jsonc::at(&doc.value, &path) {
                Value::Null | Value::Bool(true) => {}
                Value::Bool(false) => {
                    let is = b["is"].as_str().unwrap_or("");
                    if chip.is_none() && defs.board(b).is_some_and(|d| !d["host"].is_null()) {
                        said.push(Issue {
                            level: Level::Error,
                            line: doc.line(&path),
                            path,
                            what: format!("board \"{id}\" ({is}) is the printer's own computer: it cannot be disabled (nothing would run)"),
                            strict: false,
                        });
                    } else {
                        off.push(Off { board: id.clone(), chip, path, chips: Vec::new(), parts: Vec::new() });
                    }
                }
                other => said.push(Issue {
                    level: Level::Error,
                    line: doc.line(&path),
                    path,
                    what: format!(
                        "true (fitted; also when not given) or false (kept in the file, not built into the machine), not {}",
                        jsonc::compact(other)
                    ),
                    strict: false,
                }),
            }
            // (read as if fitted: the flag is this function's to act on)
            if let Some(o) = jsonc::at(&doc.value, &parent).as_object() {
                let mut o = o.clone();
                o.shift_remove("enabled");
                let mut v = &mut whole.value;
                for word in parent.split('.') {
                    v = &mut v[word];
                }
                *v = Value::Object(o);
            }
        }
    }
    if off.is_empty() && said.is_empty() {
        return read_whole(doc, defs);
    }
    let (machine, mut issues) = read_whole(&whole, defs);
    issues.extend(said.iter().cloned());
    let Some(mut m) = machine.filter(|_| said.is_empty()) else { return (None, issues) };
    // the chips that are not built, and the parts with a line on one of them
    let gone: Vec<usize> = m
        .chips
        .iter()
        .enumerate()
        .filter(|(_, c)| off.iter().any(|o| o.board == c.board && o.chip.as_ref().is_none_or(|x| *x == c.def)))
        .map(|(i, _)| i)
        .collect();
    for o in &mut off {
        o.chips =
            m.chips.iter().filter(|c| o.board == c.board && o.chip.as_ref().is_none_or(|x| *x == c.def)).map(|c| c.id.clone()).collect();
        let mine: Vec<usize> =
            m.chips.iter().enumerate().filter(|(_, c)| o.board == c.board && o.chips.contains(&c.id)).map(|(i, _)| i).collect();
        o.parts = m.parts.iter().filter(|p| p.signals.values().any(|pin| mine.contains(&pin.chip))).map(|p| p.id.clone()).collect();
    }
    let (kept, dropped): (Vec<Part>, Vec<Part>) = m.parts.drain(..).partition(|p| !p.signals.values().any(|pin| gone.contains(&pin.chip)));
    for p in dropped {
        m.disabled.insert(p.id.clone(), p.raw.clone());
    }
    m.parts = kept;
    for p in &mut m.parts {
        for pin in p.signals.values_mut() {
            pin.chip -= gone.iter().filter(|g| **g < pin.chip).count();
        }
    }
    boxes::without_chips(&mut m.boxes, &gone);
    // (a line to a chip that is not built ends nowhere: it goes with the chip)
    m.wires.retain(|w| !gone.contains(&w.a.chip) && !gone.contains(&w.b.chip));
    for w in &mut m.wires {
        for pin in [&mut w.a, &mut w.b] {
            pin.chip -= gone.iter().filter(|g| **g < pin.chip).count();
        }
    }
    let mut i = 0;
    m.chips.retain(|_| {
        i += 1;
        !gone.contains(&(i - 1))
    });
    m.off = off;
    (Some(m), issues)
}

/// `read` for a file in which every board and chip is fitted.
fn read_whole(doc: &jsonc::Doc, defs: &Defs) -> (Option<Machine>, Vec<Issue>) {
    let v = &doc.value;
    let mut r = Reading {
        doc,
        issues: Vec::new(),
        boards: IndexMap::new(),
        chips: Vec::new(),
        uses: Vec::new(),
        wires: Vec::new(),
        lenient: defs.lenient || lenient_asked(),
    };
    if !v.is_object() {
        r.error("", "the file is not an object ({ ... })".into());
        return (None, r.issues);
    }
    if v["format"] != json!(FORMAT) {
        r.error("format", format!("this reader takes \"format\": {FORMAT}; the file says {}", v["format"]));
        return (None, r.issues);
    }
    if let Some(from) = v["from"].as_str() {
        r.used("printers", from);
    }
    // the config check's findings that are known and meant (`lint`): a list of their keys
    if !v["ack"].is_null() && !v["ack"].as_array().is_some_and(|a| a.iter().all(Value::is_string)) {
        r.say(
            Level::Warning,
            "ack",
            "\"ack\" is a list of the config check's keys (texts), as `scribbler hw ID ack KEY` writes them: ignored in this form".into(),
        );
    }

    // ---- the boards and their chips, in the file's order
    for (id, b) in v["boards"].as_object().into_iter().flatten() {
        let path = format!("boards.{id}");
        if !is_id(id) {
            r.error(&path, format!("a board's name is lower-case letters, digits and _: not \"{id}\""));
            continue;
        }
        let Some(is) = b["is"].as_str() else {
            r.error(&path, "no \"is\" (the board's definition in the library, such as \"creality/ke-mainboard\")".into());
            continue;
        };
        if !b["rev"].is_null() && b["rev"].as_u64().is_none() {
            r.error(
                &format!("{path}.rev"),
                format!(
                    "a board's revision is a whole number (the board correction taken: `hw ID` says it), not {}",
                    jsonc::compact(&b["rev"])
                ),
            );
            continue;
        }
        let key = defs.board_id(b).unwrap_or_else(|| is.to_string());
        let Some(def) = defs.get("boards", &key) else {
            if key != is {
                r.error(
                    &format!("{path}.rev"),
                    format!("this printer's lock has no revision {} of the board \"{is}\" (it keeps the revisions it took)", b["rev"]),
                );
                continue;
            }
            let all: Vec<String> = library::list("boards").into_iter().map(|(id, _)| id).collect();
            r.error(&format!("{path}.is"), format!("no board \"{is}\" in the library{}", meant(is, all.iter())));
            continue;
        };
        r.used("boards", &key);
        for c in def["chips"].as_array().into_iter().flatten() {
            let (Some(cid), Some(family)) = (c["id"].as_str(), c["family"].as_str()) else { continue };
            if defs.get("chips", family).is_none() {
                r.error(&format!("{path}.is"), format!("board \"{is}\": its chip {cid} is a {family}, which the library does not have"));
                continue;
            }
            r.used("chips", family);
            r.chips.push(Chip {
                board: id.clone(),
                id: cid.to_string(),
                def: cid.to_string(),
                core: c["core"] == true,
                family: family.to_string(),
                firmware: c["firmware"]["stock"].as_str().map(str::to_string),
                firmware_file: c["firmware"]["file"].as_str().map(str::to_string),
                wiring: c["wiring"].as_str().map(str::to_string),
                crystal_hz: c["crystal_hz"].as_u64(),
                loader: c["loader"].as_str().map(str::to_string),
                stand_in: c["stand_in"]["of"]
                    .as_str()
                    .map(|of| (of.to_string(), c["stand_in"]["cfg_name"].as_str().unwrap_or(cid).to_string())),
                serial: None,
                run: crate::simchips::EMULATED.to_string(),
                unproven: false,
                dict: None,
                uid: None,
                canbus_uuid: None,
                can: None,
            });
        }
        for (cid, c) in b["chips"].as_object().into_iter().flatten() {
            let cpath = format!("{path}.chips.{cid}");
            if r.chip_index(id, cid).is_none() {
                let names: Vec<String> =
                    def["chips"].as_array().into_iter().flatten().filter_map(|c| c["id"].as_str().map(str::to_string)).collect();
                r.error(&cpath, format!("board \"{id}\" ({is}) has no chip {cid}{}", meant(cid, names.iter())));
            }
            // its name in this machine, where the board is used more than once (the configuration's name for it)
            match &c["name"] {
                Value::Null => {}
                Value::String(name) if unknown::is_chip_name(name) => {
                    if r.chips.iter().any(|x| x.id == *name && !(x.board == *id && x.def == *cid)) {
                        r.error(&format!("{cpath}.name"), format!("another chip of the machine is called \"{name}\" already"));
                    } else if let Some(i) = r.chip_index(id, cid) {
                        r.chips[i].id = name.clone();
                    }
                }
                other => r.error(
                    &format!("{cpath}.name"),
                    format!(
                        "a chip's name is letters, digits and _ (as the configuration names it: \"e1\"), not {}",
                        jsonc::compact(other)
                    ),
                ),
            }
            // how it runs: the file's to say (absent: emulated, as every printer was)
            match &c["run"] {
                Value::Null => {}
                Value::String(s) if s == crate::simchips::EMULATED || s == crate::simchips::SIMULATED => {
                    if let Some(i) = r.chip_index(id, cid) {
                        r.chips[i].run = s.clone();
                    }
                }
                other => {
                    let hint = other
                        .as_str()
                        .map(|o| meant(o, [crate::simchips::EMULATED.to_string(), crate::simchips::SIMULATED.to_string()].iter()))
                        .unwrap_or_default();
                    r.error(&format!("{cpath}.run"), format!("a controller chip runs \"emulated\" (the device's actual firmware in an emulated processor: the most accurate) or \"simulated\" (our own translation of the firmware into scribbler's engine: fast, only as accurate as our translation), not {other}{hint}"));
                }
            }
            match &c["unproven"] {
                Value::Null => {}
                Value::Bool(b) => {
                    if let Some(i) = r.chip_index(id, cid) {
                        r.chips[i].unproven = *b;
                    }
                }
                other => r.error(&format!("{cpath}.unproven"), format!("\"unproven\" is true or false, not {other}")),
            }
            match &c["dict"] {
                Value::Null => {}
                Value::String(d) if crate::simdict::file_of(Path::new("."), d).is_some() => {
                    if let Some(i) = r.chip_index(id, cid) {
                        r.chips[i].dict = Some(d.clone());
                    }
                }
                other => r.error(&format!("{cpath}.dict"), format!("\"dict\" is the chosen dictionary's copy in the printer's folder (\"{}/{cid}/FILE\", as `hw ID run {cid} simulated dict=FILE` writes it), not {}",
                                                                   crate::simdict::DIR, jsonc::compact(other))),
            }
            // how Klipper tells it from another chip on USB or CAN (`identity`)
            let i = r.chip_index(id, cid);
            identity::chip_keys(&mut r, &cpath, c, i);
            if c["firmware"].as_str().is_some_and(|f| f != "stock") {
                r.error(
                    &format!("{cpath}.firmware"),
                    format!("only \"stock\" firmware (the printer's own fw/ folder) in this version, not {}", c["firmware"]),
                );
            }
        }
        r.boards.insert(id.clone(), (is.to_string(), def));
    }
    if r.boards.is_empty() {
        r.error("boards", "the machine has no boards".into());
    }
    // (the SoC's own cores last: the chips the simulator numbers are the others, in the file's order)
    r.chips.sort_by_key(|c| c.core);
    // one name a chip (a board used twice gives its chips names of their own: "chips": {"head": {"name": "e1"}})
    let mut named: Vec<String> = Vec::new();
    for c in r.chips.clone() {
        if named.contains(&c.id) {
            r.error(&format!("boards.{}", c.board), format!("another chip of the machine is called \"{}\" already: give this one a name of its own (\"chips\": {{\"{}\": {{\"name\": ...}}}}, as the configuration names it)", c.id, c.def));
        }
        named.push(c.id.clone());
    }

    // ---- the nets: a line from a host board's connector to a chip board's
    // the chip pins the nets stand for: (pin, who has it, whether it says "shared", where the file says so)
    let mut net_pins: Vec<((usize, String), String, bool, String)> = Vec::new();
    for (n, net) in v["nets"].as_array().into_iter().flatten().enumerate() {
        let path = format!("nets[{n}]");
        let ends: Vec<&str> = net["join"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
        // (a line to the host whose socket is not known, the device said by the net: `unknown`)
        if identity::can_line(&mut r, &path, net, &ends) || unknown::host_line(&mut r, &path, net, &ends) {
            continue;
        }
        if ends.len() != 2 {
            r.error(&path, "a net joins two connectors in this version: \"join\": [\"host.UART1\", \"main.HOST\"]".into());
            continue;
        }
        let mut found: Vec<(String, &Value)> = Vec::new();
        for (i, end) in ends.iter().enumerate() {
            let epath = format!("{path}.join[{i}]");
            let Some((board, name)) = end.split_once('.') else {
                r.error(&epath, format!("\"{end}\": a connector is written board.CONNECTOR"));
                continue;
            };
            let Some((is, def)) = r.boards.get(board).map(|(is, def)| (is.clone(), *def)) else {
                let names: Vec<String> = r.boards.keys().cloned().collect();
                r.error(&epath, format!("the machine has no board \"{board}\"{}", meant(board, names.iter())));
                continue;
            };
            let Some(c) = def["connectors"].get(name) else {
                let names: Vec<String> = def["connectors"].as_object().map(|c| c.keys().cloned().collect()).unwrap_or_default();
                r.error(&epath, format!("board \"{board}\" ({is}) has no connector {name}{}", meant(name, names.iter())));
                continue;
            };
            found.push((board.to_string(), c));
        }
        if let [(ba, a), (bb, b)] = &found[..] {
            let who = format!("the net {} - {}", ends[0], ends[1]);
            for (board, c) in [(ba, a), (bb, b)] {
                for text in c["signals"].as_object().into_iter().flatten().filter_map(|(_, t)| t.as_str()) {
                    if let Some(pin) = r.board_pin(board, text) {
                        net_pins.push(((pin.chip, pin.pin), who.clone(), net["shared"] == true, path.clone()));
                    }
                }
            }
            if a["type"] == "line" && b["type"] == "line" {
                // a plain line between two chips (the trace Creality's prtouch tests): its two pins
                let pins: Vec<Option<Pin>> = [(ba, a), (bb, b)]
                    .iter()
                    .map(|(board, c)| c["signals"]["signal"].as_str().and_then(|t| r.board_pin(board, t)))
                    .collect();
                match (&pins[0], &pins[1]) {
                    (Some(pa), Some(pb)) => r.wires.push(Wire { a: pa.clone(), b: pb.clone(), ends: [ends[0].to_string(), ends[1].to_string()] }),
                    _ => r.error(&path, "a board's definition gives one of these \"line\" connectors no pin of a chip of its own (\"signals\": {\"signal\": \"mcu.PC10\"})".into()),
                }
                continue;
            }
            if a["type"] != b["type"] {
                r.error(
                    &path,
                    format!(
                        "{} is a {} connector and {} a {}: they cannot be joined",
                        ends[0],
                        a["type"].as_str().unwrap_or("?"),
                        ends[1],
                        b["type"].as_str().unwrap_or("?")
                    ),
                );
                continue;
            }
            // the controller's end names the device; the other end's board is the chips' whose line it is
            let (host, far) = if a["role"] == "controller" { (a, bb) } else { (b, ba) };
            if host["role"] != "controller" || a["role"] == b["role"] {
                r.error(
                    &path,
                    "a line needs one end that is the host's (role \"controller\") and one that is a chip's (role \"device\")".into(),
                );
                continue;
            }
            let device = host["device"].as_str().map(str::to_string);
            for c in r.chips.iter_mut().filter(|c| &c.board == far) {
                c.serial = device.clone();
            }
        }
    }
    identity::check(&mut r);
    for c in r.chips.clone() {
        if c.serial.is_none() && c.can.is_none() {
            r.error(
                &format!("boards.{}", c.board),
                format!(
                    "chip {} of board \"{}\" has no line to a host board: add a net such as {{\"join\": [\"host.UART1\", \"{}.HOST\"]}}",
                    c.id, c.board, c.board
                ),
            );
        }
    }

    // ---- the parts
    let mut parts: Vec<Part> = Vec::new();
    // the serial lines of drivers that have an address: (chip, pin) -> (address, the motor part) of each driver on it
    let mut driver_lines: std::collections::HashMap<(usize, String), Vec<(i64, String)>> = std::collections::HashMap::new();
    // the motor parts on such a line that say "shared", each with its board's driver ("drv_e")
    let mut soldered: std::collections::HashMap<String, String> = std::collections::HashMap::new();
    // what is on a pin already: (chip, pin) -> (who, whether it says "shared", whether it is a part, where the file says so)
    let mut taken: IndexMap<(usize, String), (String, bool, bool, String)> = IndexMap::new();
    for (key, who, shared, path) in net_pins {
        match taken.get(&key) {
            Some((other, other_shared, _, _)) if *other != who && !(shared && *other_shared) => {
                let c = &r.chips[key.0];
                let what =
                    format!("{}.{}.{} is already used by {other} (add \"shared\": true to both if that is meant)", c.board, c.id, key.1);
                r.strict(&path, what);
            }
            Some(_) => {}
            None => {
                taken.insert(key, (who, shared, false, path));
            }
        }
    }
    let mut disabled: IndexMap<String, Value> = IndexMap::new();
    // sockets without chip pins and the part in each
    let mut sockets: IndexMap<String, String> = IndexMap::new();
    for (id, p) in v["parts"].as_object().into_iter().flatten() {
        let path = format!("parts.{id}");
        if !is_id(id) {
            r.error(&path, format!("a part's name is lower-case letters, digits and _: not \"{id}\""));
            continue;
        }
        // a part that stays in the file but is not fitted: nothing of it is built, its pins are free
        match &p["enabled"] {
            Value::Null | Value::Bool(true) => {}
            Value::Bool(false) => {
                disabled.insert(id.clone(), p.clone());
                continue;
            }
            other => {
                r.error(
                    &format!("{path}.enabled"),
                    format!(
                        "true (the part is fitted; also when not given) or false (kept in the file, not built into the machine), not {}",
                        jsonc::compact(other)
                    ),
                );
                continue;
            }
        }
        let Some(is) = p["is"].as_str() else {
            r.error(&path, "no \"is\" (the part's type in the library, such as \"motor/stepper\")".into());
            continue;
        };
        let Some(ty) = defs.get("devices", is) else {
            let all: Vec<String> = library::list("devices").into_iter().map(|(id, _)| id).collect();
            r.error(&format!("{path}.is"), format!("no part type \"{is}\" in the library{}", meant(is, all.iter())));
            continue;
        };
        let nl = &ty["netlist"];
        let Some(rule) = nl["rule"].as_str() else {
            let what = format!("the library's \"{is}\" has no netlist description yet (its ports and parameters): it cannot be a part of a format {FORMAT} machine in this version");
            r.error(&format!("{path}.is"), what);
            continue;
        };
        r.used("devices", is);

        // its parameters: the type's defaults, the instance's "set" over them
        let mut params = Map::new();
        for (name, decl) in nl["params"].as_object().into_iter().flatten() {
            params.insert(name.clone(), decl["default"].clone());
        }
        for (name, value) in p["set"].as_object().into_iter().flatten() {
            let spath = format!("{path}.set.{name}");
            let decl = &nl["params"][name];
            // (an accelerometer's resonance profile: taken also where the definition locked with the printer is older than
            // the parameter - checked where it is lowered, `bridge`)
            if name == "resonance" && rule == "accel" {
                params.insert(name.clone(), value.clone());
                continue;
            }
            if decl.is_null() {
                let names: Vec<String> = nl["params"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
                r.strict(&spath, format!("a {is} has no parameter \"{name}\"{}", meant(name, names.iter())));
                continue;
            }
            if let Some(allowed) = decl["values"].as_array() {
                if !allowed.contains(value) {
                    r.error(
                        &spath,
                        format!("{value} is not one of {}", allowed.iter().map(Value::to_string).collect::<Vec<_>>().join(", ")),
                    );
                    continue;
                }
            } else if decl["default"].is_number() {
                let Some(n) = value.as_f64() else {
                    r.error(&spath, format!("{value} is not a number"));
                    continue;
                };
                if let (Some(lo), Some(hi)) = (decl["range"][0].as_f64(), decl["range"][1].as_f64()) {
                    if n < lo || n > hi {
                        r.error(&spath, format!("{n} {} is outside {lo}-{hi}", decl["unit"].as_str().unwrap_or("")));
                        continue;
                    }
                }
            }
            params.insert(name.clone(), value.clone());
        }

        // where it is plugged
        let on_path = format!("{path}.on");
        let wants: Vec<String> = nl["signals"].as_array().into_iter().flatten().filter_map(|s| s.as_str().map(str::to_string)).collect();
        let mut signals: IndexMap<String, Pin> = IndexMap::new();
        let mut connector = Value::Null;
        let mut driver = None;
        let mut on_part = None;
        let mut ok = true;
        // a part with no signal and nothing it plugs into (a lever on the head, a region of the frame): mounted only
        let mounted_only = wants.is_empty() && nl["plugs"].is_null();
        if mounted_only && !p["on"].is_null() {
            r.error(
                &on_path,
                format!(
                    "a {is} is not plugged into anything (it has no signal): leave \"on\" out, and say where it is fixed with \"mount\""
                ),
            );
            continue;
        }
        // its run mode, where its type has one (a filament box: "model" or "emulated")
        if !p["run"].is_null() {
            let allowed = nl["run"]["values"].as_array().cloned().unwrap_or_default();
            if !allowed.contains(&p["run"]) {
                r.error(
                    &format!("{path}.run"),
                    if allowed.is_empty() {
                        format!("a {is} has no run mode (\"run\" is for parts that run a program of their own)")
                    } else {
                        format!("{} is not one of {}", p["run"], allowed.iter().map(Value::to_string).collect::<Vec<_>>().join(", "))
                    },
                );
                continue;
            }
        }
        let port_of = |text: &str| -> Option<(String, String, Value)> {
            let (owner, port) = text.split_once('.')?;
            let other = v["parts"].get(owner)?;
            let decl = defs.get("devices", other["is"].as_str()?)?["netlist"]["ports"].get(port)?.clone();
            Some((owner.to_string(), port.to_string(), decl))
        };
        match &p["on"] {
            // (a motor on raw pins, with the driver chip that runs it: `unknown`)
            Value::Object(_) if nl["plugs"] == "coils" => match unknown::raw_motor(&mut r, defs, id, p) {
                Some((lines, d)) => {
                    signals = lines;
                    driver = Some(d);
                }
                None => continue,
            },
            Value::Null if mounted_only => {}
            Value::String(text) if !r.boards.contains_key(text.split('.').next().unwrap_or("")) && port_of(text).is_some() => {
                // a port of another part (a filament box on the adapter cable's RS-485 line)
                let (owner, port, decl) = port_of(text).unwrap_or_default();
                if owner == *id {
                    r.error(&on_path, format!("a part cannot be plugged into itself ({text})"));
                    continue;
                }
                if nl["plugs"].as_str() != decl["type"].as_str() {
                    r.error(
                        &on_path,
                        format!(
                            "{text} is a port of type \"{}\"; a {is} plugs into {}",
                            decl["type"].as_str().unwrap_or("?"),
                            nl["plugs"].as_str().map(|t| format!("one of type \"{t}\"")).unwrap_or_else(|| "nothing".to_string())
                        ),
                    );
                    continue;
                }
                on_part = Some((owner, port));
            }
            Value::String(text) => {
                let words: Vec<&str> = text.split('.').collect();
                let Some((bis, bdef)) = words.first().and_then(|b| r.boards.get(*b)).map(|(is, def)| (is.clone(), *def)) else {
                    let names: Vec<String> = r.boards.keys().cloned().collect();
                    let b = words.first().copied().unwrap_or("");
                    r.error(&on_path, format!("the machine has no board \"{b}\"{}", meant(b, names.iter())));
                    continue;
                };
                let board = words[0];
                let is_chip = words.get(1).is_some_and(|w| r.chip_index(board, w).is_some());
                if is_chip {
                    // a raw pin: for a part with one signal
                    if wants.len() != 1 {
                        r.error(
                            &on_path,
                            format!(
                                "a {is} has {} signals ({}): on raw pins write \"on\": {{{}}}",
                                wants.len(),
                                wants.join(", "),
                                wants.iter().map(|w| format!("\"{w}\": \"{board}.{}.P..\"", words[1])).collect::<Vec<_>>().join(", ")
                            ),
                        );
                        continue;
                    }
                    match r.raw_pin(&on_path, text) {
                        Some(pin) => {
                            signals.insert(wants[0].clone(), pin);
                        }
                        None => {
                            if r.issues.last().is_none_or(|i| i.path != on_path) {
                                r.error(
                                    &on_path,
                                    format!("\"{text}\": a raw pin is written board.chip.PIN, such as {board}.{}.PA8", words[1]),
                                );
                            }
                            continue;
                        }
                    }
                } else {
                    let name = words.get(1).copied().unwrap_or("");
                    let Some(c) = bdef["connectors"].get(name) else {
                        let names: Vec<String> = bdef["connectors"].as_object().map(|c| c.keys().cloned().collect()).unwrap_or_default();
                        r.error(&on_path, format!("board \"{board}\" has no connector {name}{}", meant(name, names.iter())));
                        continue;
                    };
                    let ctype = c["type"].as_str().unwrap_or("?");
                    if let Some(one) = words.get(2) {
                        // one signal of a connector: "main.TH0.signal"
                        let Some(pin) = c["signals"][*one].as_str().and_then(|t| r.board_pin(board, t)) else {
                            let names: Vec<String> = c["signals"].as_object().map(|c| c.keys().cloned().collect()).unwrap_or_default();
                            r.error(
                                &on_path,
                                format!("connector {name} of board \"{board}\" has no signal {one}{}", meant(one, names.iter())),
                            );
                            continue;
                        };
                        if wants.len() != 1 {
                            r.error(
                                &on_path,
                                format!(
                                    "a {is} has {} signals ({}): one signal of a connector is not enough",
                                    wants.len(),
                                    wants.join(", ")
                                ),
                            );
                            continue;
                        }
                        signals.insert(wants[0].clone(), pin);
                        connector = c.clone();
                    } else {
                        if nl["plugs"].as_str() != Some(ctype) {
                            r.error(
                                &on_path,
                                format!(
                                    "{board}.{name} is a connector of type \"{ctype}\"; a {is} plugs into {}",
                                    match nl["plugs"].as_str() {
                                        Some(t) => format!("one of type \"{t}\""),
                                        None => "no connector (it is soldered onto a board)".to_string(),
                                    }
                                ),
                            );
                            continue;
                        }
                        connector = c.clone();
                        if let Some(from) = c["from"].as_str() {
                            // a motor socket: the output of a driver soldered onto the board
                            let did = from.split('.').next().unwrap_or("");
                            let d = &bdef["onboard"][did];
                            let Some(dis) = d["is"].as_str() else {
                                r.error(&on_path, format!("board definition {bis}: connector {name} comes from \"{from}\", which is not one of its on-board parts"));
                                continue;
                            };
                            let Some(dty) = defs.get("devices", dis) else {
                                r.error(&on_path, format!("board definition {bis}: its {did} is a {dis}, which the library does not have"));
                                continue;
                            };
                            r.used("devices", dis);
                            for (signal, text) in d["pins"].as_object().into_iter().flatten() {
                                match text.as_str().and_then(|t| r.board_pin(board, t)) {
                                    Some(pin) => {
                                        signals.insert(signal.clone(), pin);
                                    }
                                    None => {
                                        r.error(
                                            &on_path,
                                            format!("board definition {bis}: {did}'s {signal} pin {text} is not a pin of one of its chips"),
                                        );
                                        ok = false;
                                    }
                                }
                            }
                            let mut dparams = Map::new();
                            let mut by_firmware = Vec::new();
                            for (pname, decl) in dty["netlist"]["params"].as_object().into_iter().flatten() {
                                dparams.insert(pname.clone(), d["set"].get(pname).unwrap_or(&decl["default"]).clone());
                                if decl["set_by"] == "firmware" {
                                    by_firmware.push((
                                        pname.clone(),
                                        decl["klipper"]["key"].as_str().unwrap_or(pname).to_string(),
                                        decl["klipper"]["section"] == "driver",
                                    ));
                                }
                            }
                            // (a figure of the old part description that the simulator reads: the driver's IOIN version)
                            if let Some(version) = dty["params"]["version"].as_i64() {
                                dparams.insert("version".into(), json!(version));
                            }
                            driver = Some(Driver {
                                id: did.to_string(),
                                is: dis.to_string(),
                                interface: dty["netlist"]["interface"].as_str().unwrap_or("none").to_string(),
                                params: dparams,
                                by_firmware,
                                cfg: d["cfg"].as_str().map(str::to_string),
                            });
                            // The part's own word on a line of its on-board driver ("driver": {"diag": "main.mcu.PB12",
                            // "uart_tx": null}): where THIS printer's firmware is configured to use the driver's lines
                            // otherwise than the board file has them - a raw pin of any chip of the machine (board.chip.PIN),
                            // or null for a line it does not use. The board file stays the board; the difference is the
                            // printer's (its firmware's configuration), written where it can be seen and changed.
                            let lines: Vec<String> = dty["netlist"]["signals"]
                                .as_array()
                                .into_iter()
                                .flatten()
                                .filter_map(|s| s.as_str().map(str::to_string))
                                .chain(d["pins"].as_object().into_iter().flatten().map(|(k, _)| k.clone()))
                                .chain(["diag".to_string(), "uart_tx".to_string()])
                                .collect();
                            for (signal, target) in p["driver"].as_object().into_iter().flatten() {
                                let spath = format!("parts.{id}.driver.{signal}");
                                if signal == "set" {
                                    // (the driver's own parameters for this printer: its address on a shared line)
                                    if let Some(dr) = driver.as_mut() {
                                        ok &= unknown::driver_set(&mut r, &spath, dis, dty, target, &mut dr.params);
                                    }
                                    continue;
                                }
                                if !lines.contains(signal) {
                                    r.error(&spath, format!("{did} (a {dis}) has no line \"{signal}\""));
                                    ok = false;
                                    continue;
                                }
                                match target {
                                    Value::Null => {
                                        signals.shift_remove(signal);
                                    }
                                    Value::String(text) => match r.raw_pin(&spath, text) {
                                        Some(pin) => {
                                            signals.insert(signal.clone(), pin);
                                        }
                                        None => {
                                            if r.issues.last().is_none_or(|i| i.path != spath) {
                                                r.error(&spath, format!("\"{text}\": a raw pin is written board.chip.PIN"));
                                            }
                                            ok = false;
                                        }
                                    },
                                    _ => {
                                        r.error(&spath, "a raw pin (board.chip.PIN) or null".to_string());
                                        ok = false;
                                    }
                                }
                            }
                        } else if nl["plugs"] == "coils" {
                            // a socket for a driver module of the user's choice (a board with step-stick sockets): its
                            // lines are the socket's, and the part names the driver - "driver": "driver/tmc2209", or
                            // {"is": "driver/tmc2209", "diag": "main.mcu.PG6", "uart": null} where this printer has a
                            // line of it elsewhere, or not at all
                            let mut on = Map::new();
                            for (signal, text) in c["signals"].as_object().into_iter().flatten() {
                                if let Some(t) = text.as_str() {
                                    on.insert(signal.clone(), json!(format!("{board}.{t}")));
                                }
                            }
                            let mut dis = p["driver"].clone();
                            if let Some(map) = p["driver"].as_object() {
                                dis = map.get("is").cloned().unwrap_or(Value::Null);
                                for (line, target) in map.iter().filter(|(k, _)| *k != "is" && *k != "set") {
                                    if target.is_null() {
                                        on.remove(line);
                                    } else {
                                        on.insert(line.clone(), target.clone());
                                    }
                                }
                                // (the module's own parameters: `raw_motor` reads them with its type)
                                if let Some(set) = map.get("set") {
                                    dis = json!({"is": dis, "set": set});
                                }
                            }
                            match unknown::raw_motor(&mut r, defs, id, &json!({"on": on, "driver": dis})) {
                                Some((s, d)) => {
                                    signals = s;
                                    driver = Some(d);
                                }
                                None => ok = false,
                            }
                        } else {
                            for (signal, text) in c["signals"].as_object().into_iter().flatten() {
                                match text.as_str().and_then(|t| r.board_pin(board, t)) {
                                    Some(pin) => {
                                        signals.insert(signal.clone(), pin);
                                    }
                                    None => {
                                        r.error(&on_path, format!("board definition {bis}: connector {name}'s {signal} pin {text} is not a pin of one of its chips"));
                                        ok = false;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            Value::Object(map) => {
                // signal by signal, on raw pins or single signals of connectors
                for (signal, target) in map {
                    let spath = format!("{on_path}.{signal}");
                    if !wants.contains(signal) {
                        r.error(
                            &spath,
                            format!("a {is} has no signal \"{signal}\"{} (it has: {})", meant(signal, wants.iter()), wants.join(", ")),
                        );
                        ok = false;
                        continue;
                    }
                    let Some(text) = target.as_str() else {
                        r.error(&spath, "a pin is written as a text: \"main.mcu.PA8\"".into());
                        ok = false;
                        continue;
                    };
                    let words: Vec<&str> = text.split('.').collect();
                    let board = words.first().copied().unwrap_or("");
                    let Some((_, bdef)) = r.boards.get(board).map(|(is, def)| (is.clone(), *def)) else {
                        let names: Vec<String> = r.boards.keys().cloned().collect();
                        r.error(&spath, format!("the machine has no board \"{board}\"{}", meant(board, names.iter())));
                        ok = false;
                        continue;
                    };
                    let before = r.issues.len();
                    let pin = if words.get(1).is_some_and(|w| r.chip_index(board, w).is_some()) {
                        r.raw_pin(&spath, text)
                    } else {
                        words
                            .get(2)
                            .and_then(|one| bdef["connectors"][words[1]]["signals"][*one].as_str())
                            .and_then(|t| r.board_pin(board, t))
                    };
                    match pin {
                        Some(pin) => {
                            signals.insert(signal.clone(), pin);
                        }
                        None => {
                            if r.issues.len() == before {
                                r.error(&spath, format!("\"{text}\" is neither a raw pin (board.chip.PIN) nor a signal of a connector (board.CONNECTOR.signal)"));
                            }
                            ok = false;
                        }
                    }
                }
                for w in &wants {
                    if ok && !signals.contains_key(w) {
                        r.error(&on_path, format!("a {is} needs its signal \"{w}\" connected"));
                        ok = false;
                    }
                }
            }
            Value::Null => {
                r.error(&path, format!("no \"on\": where the {is} is plugged in (a connector such as \"main.X_MOTOR\", or a raw pin such as \"main.mcu.PA8\")"));
                continue;
            }
            other => {
                r.error(&on_path, format!("{other} is not a connector or a pin"));
                continue;
            }
        }
        if !ok {
            continue;
        }
        // what the pins can do, and whether they are free
        let shared = p["shared"] == true;
        // a driver strapped to an address shares its serial line with the other drivers on it (a TMC2209's
        // "address"): the line is one user's, and two drivers there must not have the same address
        let address = driver.as_ref().and_then(|d| d.params.get("address")).and_then(Value::as_i64);
        for (signal, pin) in &signals {
            if signal == "en" {
                // (the drivers' enable line: one for all of them on these boards, and no part's own)
                continue;
            }
            if let (Some(address), "uart" | "uart_tx") = (address, signal.as_str()) {
                let key = (pin.chip, pin.pin.clone());
                // (several motors on ONE soldered driver - a Creator 5's four extruders, each part "shared": the pins' own rule)
                let own = driver.as_ref().map(|d| d.id.clone()).filter(|d| shared && !d.is_empty());
                let same_driver = |other: &str| own.is_some() && soldered.get(other) == own.as_ref();
                if driver_lines.get(&key).is_some_and(|others| others.iter().any(|(_, other)| same_driver(other))) {
                    soldered.insert(id.clone(), own.clone().unwrap_or_default());
                } else if let Some(others) = driver_lines.get_mut(&key) {
                    if let (Some((_, other)), true) = (others.iter().find(|(a, _)| *a == address), signal == "uart") {
                        let c = &r.chips[pin.chip];
                        let what = format!(
                            "the driver of part \"{other}\" already has address {address} on {}.{}.{}: each driver on one serial line needs an address of its own (0-3)",
                            c.board, c.id, pin.pin
                        );
                        r.error(&on_path, what);
                        ok = false;
                    }
                    others.push((address, id.clone()));
                    continue;
                }
                if !taken.contains_key(&key) {
                    driver_lines.insert(key, vec![(address, id.clone())]);
                    soldered.insert(id.clone(), own.unwrap_or_default());
                }
            }
            let family = r.chips[pin.chip].family.clone();
            let analogue = nl["plugs"] == "analog";
            if analogue && !r.chips[pin.chip].core && defs.get("chips", &family).is_some_and(|c| c["adc"].get(&pin.pin).is_none()) {
                let c = &r.chips[pin.chip];
                let inputs = defs.get("chips", &family).map(analogue_inputs).unwrap_or_default();
                let what = format!("{}.{}.{} has no analogue input (a {family}'s are {inputs})", c.board, c.id, pin.pin);
                r.error(&on_path, what);
                ok = false;
                continue;
            }
            let key = (pin.chip, pin.pin.clone());
            // (a line the board itself shares between its soldered parts - a software SPI bus of its drivers, the
            // Plus 4's: the board's "shared" says so, and a part on it shares it as the board does)
            let chip = &r.chips[pin.chip];
            if r.boards.get(&chip.board).is_some_and(|(_, b)| b["shared"].get(format!("{}.{}", chip.def, pin.pin)).is_some()) {
                continue;
            }
            match taken.get(&key) {
                Some((other, other_shared, is_part, _)) if !(shared && *other_shared) => {
                    let c = &r.chips[pin.chip];
                    let what = format!(
                        "{}.{}.{} is already used by {other} (add \"shared\": true to both if that is meant)",
                        c.board, c.id, pin.pin
                    );
                    if *is_part {
                        r.error(&on_path, what);
                        ok = false;
                    } else {
                        // (a net's pin: found by the strict check; the part is built as it was before that check)
                        r.strict(&on_path, what);
                    }
                }
                Some(_) => {}
                None => {
                    taken.insert(key, (format!("part \"{id}\""), shared, true, on_path.clone()));
                }
            }
        }
        if !ok {
            continue;
        }
        // a socket with no pins of a chip (a USB socket, a Wi-Fi slot): one part in it
        if signals.is_empty() && connector.is_object() && on_part.is_none() {
            let at = p["on"].as_str().unwrap_or("").to_string();
            if let Some(other) = sockets.get(&at) {
                r.error(&on_path, format!("{at} has part \"{other}\" in it already"));
                continue;
            }
            sockets.insert(at, id.clone());
        }
        // a part on a raw pin says of its line what a board's connector would say of it ("line": {"active": "low"})
        if let Some(line) = p.get("line") {
            let fine = line.as_object().is_some_and(|l| {
                !l.is_empty()
                    && l.iter().all(|(k, v)| match k.as_str() {
                        "active" => v == "low" || v == "high",
                        "pullup_ohm" => v.as_f64().is_some_and(|o| o > 0.0),
                        _ => false,
                    })
            });
            if connector.is_object() || signals.len() != 1 {
                r.error(
                    &format!("{path}.line"),
                    "\"line\" is for a part on one raw pin; on a connector, the board's definition says what the line is like".to_string(),
                );
                continue;
            } else if !fine {
                r.error(
                    &format!("{path}.line"),
                    "\"line\" takes \"active\": \"low\" or \"high\", and \"pullup_ohm\": a resistance above 0".to_string(),
                );
                continue;
            }
            connector = line.clone();
        }
        parts.push(Part {
            id: id.clone(),
            is: is.to_string(),
            rule: rule.to_string(),
            signals,
            connector,
            params,
            driver,
            raw: p.clone(),
            cfg: p["cfg"].as_str().unwrap_or(id).to_string(),
            on_part,
        });
    }

    // a part soldered onto a board that no part of the file reaches through its socket (a driver with no motor
    // plugged in) still has its pins: a part on one of them shares it only by saying so
    for (bid, (_, bdef)) in r.boards.clone() {
        for (did, d) in bdef["onboard"].as_object().into_iter().flatten() {
            let reached = parts.iter().any(|p| {
                p.driver.as_ref().is_some_and(|x| x.id == *did) && p.raw["on"].as_str().and_then(|on| on.split('.').next()) == Some(&bid)
            });
            if reached {
                continue;
            }
            for (signal, text) in d["pins"].as_object().into_iter().flatten() {
                let Some(text) = text.as_str() else { continue };
                if signal == "en" || bdef["shared"].get(text).is_some() {
                    continue;
                }
                let Some(pin) = r.board_pin(&bid, text) else { continue };
                if let Some((_, false, _, path)) = taken.get(&(pin.chip, pin.pin.clone())).cloned() {
                    let c = &r.chips[pin.chip];
                    let what = format!(
                        "{}.{}.{} is the {signal} line of {did}, a {} soldered onto board \"{bid}\" (add \"shared\": true if that is meant)",
                        c.board,
                        c.id,
                        pin.pin,
                        d["is"].as_str().unwrap_or("part")
                    );
                    r.strict(&path, what);
                }
            }
        }
    }

    // ---- what refers to parts and joints
    let mech = &v["mechanics"];
    let joints: Vec<String> = mech["joints"].as_object().map(|j| j.keys().cloned().collect()).unwrap_or_default();
    let ids: Vec<String> = v["parts"].as_object().map(|p| p.keys().cloned().collect()).unwrap_or_default();
    for p in &parts {
        let path = format!("parts.{}", p.id);
        for (key, what) in [("drives", "joint"), ("senses", "part")] {
            let Some(name) = p.raw[key].as_str() else { continue };
            let among = if what == "joint" { &joints } else { &ids };
            if !among.contains(&name.to_string()) {
                r.error(&format!("{path}.{key}"), format!("the machine has no {what} \"{name}\"{}", meant(name, among.iter())));
            }
        }
        if let Some(j) = p.raw["at"]["joint"].as_str() {
            if !joints.contains(&j.to_string()) {
                r.error(&format!("{path}.at.joint"), format!("the machine has no joint \"{j}\"{}", meant(j, joints.iter())));
            }
            if p.raw["at"]["pos"].as_f64().is_none() {
                r.error(&format!("{path}.at"), "no \"pos\": where along the joint the switch is, in mm".into());
            }
        }
        if let Some(name) = p.raw["feeds_from"].as_str() {
            if !ids.contains(&name.to_string()) {
                r.error(&format!("{path}.feeds_from"), format!("the machine has no part \"{name}\"{}", meant(name, ids.iter())));
            }
        }
        if p.rule == "motor" && p.raw["drives"].is_null() {
            r.strict(&path, "a motor that drives no joint: say which with \"drives\" (a joint of mechanics.joints)".into());
        }
        if p.rule == "endstop" && p.raw["at"].is_null() {
            r.error(&path, "an end switch needs \"at\": {\"joint\": ..., \"pos\": ...}".into());
        }
    }
    if !mech.is_object() {
        r.error("mechanics", "no \"mechanics\": the kinematics, the bodies and the joints the motors move".into());
    } else {
        for (axis, motor) in mech["kinematics"]["motors"].as_object().into_iter().flatten() {
            let path = format!("mechanics.kinematics.motors.{axis}");
            let name = motor.as_str().unwrap_or("");
            match parts.iter().find(|p| p.id == name) {
                Some(p) if p.rule != "motor" => r.error(&path, format!("\"{name}\" is a {}, not a motor", p.is)),
                Some(p) if joints.contains(axis) && p.raw["drives"].as_str() != Some(axis) => r.strict(
                    &path,
                    match p.raw["drives"].as_str() {
                        Some(other) => {
                            format!("\"{name}\" drives the joint \"{other}\" (its \"drives\"), not \"{axis}\": the two must agree")
                        }
                        None => format!("\"{name}\" does not say that it drives \"{axis}\" (its \"drives\"): the two must agree"),
                    },
                ),
                Some(_) => {}
                None if ids.contains(&name.to_string()) => {}
                None => r.error(&path, format!("the machine has no part \"{name}\"{}", meant(name, ids.iter()))),
            }
            if !joints.contains(axis) {
                r.strict(&path, format!("the machine has no joint \"{axis}\"{}", meant(axis, joints.iter())));
            }
        }
        // further motors of Z, each lifting a corner of a gantry: [{"motor": part, "at": [x, y]}] (the SV08's four)
        for (n, z) in mech["kinematics"]["z_motors"].as_array().into_iter().flatten().enumerate() {
            let path = format!("mechanics.kinematics.z_motors[{n}]");
            let name = z["motor"].as_str().unwrap_or("");
            match parts.iter().find(|p| p.id == name) {
                Some(p) if p.rule != "motor" => r.error(&format!("{path}.motor"), format!("\"{name}\" is a {}, not a motor", p.is)),
                Some(_) => {}
                None if ids.contains(&name.to_string()) => {}
                None => r.error(&format!("{path}.motor"), format!("the machine has no part \"{name}\"{}", meant(name, ids.iter()))),
            }
            if !(z["at"][0].is_number() && z["at"][1].is_number()) {
                r.error(&format!("{path}.at"), "where the motor lifts the gantry: [x, y] in mm".into());
            }
        }
        // what a tool changer names: its lock's motor and switch, each holder's two switches, each holder's tool
        let changer = &mech["changer"];
        let mut names: Vec<(String, &Value)> = vec![
            ("mechanics.changer.lock.motor".to_string(), &changer["lock"]["motor"]),
            ("mechanics.changer.lock.stop".to_string(), &changer["lock"]["stop"]),
        ];
        // (the K3's nozzle changer: the head's switch, the clamp's switch and motor, the calibration buttons)
        names.push(("mechanics.changer.head".to_string(), &changer["head"]));
        names.push(("mechanics.changer.clamp.stop".to_string(), &changer["clamp"]["stop"]));
        names.push(("mechanics.changer.clamp.motor".to_string(), &changer["clamp"]["motor"]));
        for (n, b) in changer["buttons"].as_array().into_iter().flatten().enumerate() {
            names.push((format!("mechanics.changer.buttons[{n}].part"), &b["part"]));
        }
        for (n, k) in changer["docks"].as_array().into_iter().flatten().enumerate() {
            names.push((format!("mechanics.changer.docks[{n}].docked"), &k["docked"]));
            names.push((format!("mechanics.changer.docks[{n}].grabbed"), &k["grabbed"]));
            if !mech["tools"].as_array().is_some_and(|tools| tools.iter().any(|t| t["id"] == k["tool"])) {
                r.error(
                    &format!("mechanics.changer.docks[{n}].tool"),
                    format!("the machine has no tool {} (\"tools\": [{{\"id\": ...}}])", k["tool"]),
                );
            }
        }
        for (path, name) in names {
            if let Some(name) = name.as_str().filter(|n| !ids.contains(&n.to_string())) {
                r.error(&path, format!("the machine has no part \"{name}\"{}", meant(name, ids.iter())));
            }
        }
        for (name, j) in mech["joints"].as_object().into_iter().flatten() {
            let path = format!("mechanics.joints.{name}");
            if !j["mm_per_rev"].as_f64().is_some_and(|m| m > 0.0) {
                r.error(&path, "no \"mm_per_rev\": how far the joint moves for one turn of its motor".into());
            }
            if let Some(range) = j.get("range") {
                let (lo, hi) = (range[0].as_f64(), range[1].as_f64());
                if lo.is_none() || hi.is_none() || lo >= hi {
                    r.error(&format!("{path}.range"), "a range is [from, to] in mm, from below to".into());
                }
            }
        }
    }

    // ---- the figures a calibration finds: each names a number that is in the file
    let mut calibration = Vec::new();
    match &v["calibration"] {
        Value::Null => {}
        Value::Object(figures) => {
            for (sets, c) in figures {
                let (section, key) = (c["section"].as_str(), c["key"].as_str());
                if !(sets.starts_with("mechanics.") || sets.starts_with("parts.")) || !jsonc::at(v, sets).is_number() {
                    r.error("calibration", format!("\"{sets}\" is not a number of this file's \"mechanics\" or \"parts\" (a path such as \"mechanics.changer.docks[0].at[0]\" or \"parts.probe.mount.at[1]\"; the number written there is used where the configuration has none)"));
                } else if section.is_none() || key.is_none() || c.get("minus").is_some_and(|m| !m.is_string()) || c.get("or").is_some_and(|o| !o.is_number()) {
                    r.error("calibration", format!("\"{sets}\": a calibration figure says where the configuration has it - {{\"section\": \"...\", \"key\": \"...\"}}, and \"minus\": another key of that section, \"or\": the first key's value where the section lacks it"));
                } else {
                    calibration.push(Calibrated { sets: sets.clone(), section: section.unwrap_or("").to_string(), key: key.unwrap_or("").to_string(),
                                                  minus: c["minus"].as_str().map(str::to_string), or: c["or"].as_f64() });
                }
            }
        }
        _ => r.error("calibration", "\"calibration\" is an object: each figure's path in this file -> {\"section\": ..., \"key\": ...}, where the printer's configuration has it".into()),
    }

    // ---- what the machine shares with filament boxes: the switch they feed, the cutter's switch
    let boxes = {
        let pins: std::collections::HashMap<String, Pin> =
            parts.iter().filter_map(|p| Some((p.id.clone(), p.signals.get("signal")?.clone()))).collect();
        boxes::read(&mut r, v, defs, &|id| pins.get(id).cloned(), &taken)
    };

    // a part in a port of a part that is not fitted (boxes on a cable taken out) goes with it
    loop {
        let gone: Vec<usize> =
            (0..parts.len()).filter(|i| parts[*i].on_part.as_ref().is_some_and(|(o, _)| disabled.contains_key(o))).collect();
        if gone.is_empty() {
            break;
        }
        for i in gone.into_iter().rev() {
            let p = parts.remove(i);
            disabled.insert(p.id.clone(), p.raw.clone());
        }
    }
    relations(&mut r, v, defs);
    // every key of the file is one the format has (`schema`); what a check above has said of a place already is not said twice
    let mut found = Vec::new();
    schema::check(hardware_schema(), v, "", &mut found);
    for f in found {
        if !r.issues.iter().any(|i| i.path == f.path) {
            r.strict(&f.path, f.what);
        }
    }
    let failed = r.issues.iter().any(|i| i.level == Level::Error);
    let host = r
        .boards
        .values()
        .find_map(|(_, d)| Some((d["host"]["board"].as_str()?.to_string(), d["host"]["variant"].as_str().map(str::to_string))));
    let machine = Machine {
        title: v["title"].as_str().unwrap_or("").to_string(),
        chips: r.chips,
        disabled,
        parts,
        mechanics: mech.clone(),
        notes: v["notes"].as_array().into_iter().flatten().filter_map(|n| n.as_str().map(str::to_string)).collect(),
        uses: r.uses,
        off: Vec::new(),
        wires: r.wires,
        calibration,
        boxes,
        host,
    };
    ((!failed).then_some(machine), r.issues)
}

/// SCRIBBLER_HW_CHECK=lenient: the strict check's findings are warnings for this run, whatever the lock says (the
/// way to start a printer once while its file has such a finding).
fn lenient_asked() -> bool {
    std::env::var("SCRIBBLER_HW_CHECK").is_ok_and(|v| v == "lenient")
}

fn hardware_schema() -> &'static Value {
    static SCHEMA: std::sync::OnceLock<Value> = std::sync::OnceLock::new();
    SCHEMA.get_or_init(|| schema::hardware(true))
}

/// What must hold between parts, and between parts and the mechanics (the strict check): a heater has one
/// thermistor that senses it, "senses" names a heater, every joint has a motor. Parts that are not fitted
/// (`"enabled": false`) count: they are still the machine's wiring.
fn relations(r: &mut Reading<'_>, v: &Value, defs: &Defs) {
    let rule_of = |p: &Value| {
        p["is"].as_str().and_then(|is| defs.get("devices", is)).and_then(|t| t["netlist"]["rule"].as_str()).unwrap_or("").to_string()
    };
    let all: Vec<(&String, &Value, String)> = v["parts"].as_object().into_iter().flatten().map(|(id, p)| (id, p, rule_of(p))).collect();
    let heats = |rule: &str| matches!(rule, "hotend" | "bed" | "heater");
    for (id, p, rule) in &all {
        if heats(rule) {
            let by: Vec<&str> = all
                .iter()
                .filter(|(_, q, qr)| qr == "thermistor" && q["senses"].as_str() == Some(id.as_str()))
                .map(|(i, _, _)| i.as_str())
                .collect();
            match by.len() {
                1 => {}
                0 => r.strict(
                    &format!("parts.{id}"),
                    format!("no thermistor senses this heater: one thermistor part needs \"senses\": \"{id}\""),
                ),
                n => r.strict(&format!("parts.{id}"), format!("{n} thermistors sense this heater ({}): a heater has one", by.join(", "))),
            }
        }
        if let Some(name) = p["senses"].as_str() {
            if let Some((_, q, qr)) = all.iter().find(|(i, _, _)| i.as_str() == name) {
                if !qr.is_empty() && !heats(qr) {
                    let heaters: Vec<String> = all.iter().filter(|(_, _, r)| heats(r)).map(|(i, _, _)| i.to_string()).collect();
                    r.strict(
                        &format!("parts.{id}.senses"),
                        format!(
                            "\"{name}\" is a {}, not a heater (the heaters: {})",
                            q["is"].as_str().unwrap_or("part"),
                            if heaters.is_empty() { "none".to_string() } else { heaters.join(", ") }
                        ),
                    );
                }
            }
        }
    }
    for (name, _) in v["mechanics"]["joints"].as_object().into_iter().flatten() {
        if !all.iter().any(|(_, p, rule)| rule == "motor" && p["drives"].as_str() == Some(name.as_str())) {
            r.strict(&format!("mechanics.joints.{name}"), format!("no motor drives this joint: a motor part needs \"drives\": \"{name}\""));
        }
    }
}

/// The strict check's findings in a printer's file (none also where the file does not read at all).
pub fn strict_findings(dir: &Path) -> Vec<Issue> {
    let Some(doc) = std::fs::read_to_string(dir.join(super::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()) else { return Vec::new() };
    read(&doc, &defs_of(dir)).1.into_iter().filter(|i| i.strict).collect()
}

/// The file passed the strict check: its lock says so, and from now on a finding of that check is an error at a
/// start too.
pub(crate) fn hold_strict(dir: &Path) {
    let Some(lock) = std::fs::read_to_string(dir.join(LOCK)).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()) else { return };
    if lock["strict"] == true || !lock.is_object() {
        return;
    }
    let mut out = Map::new();
    for (k, x) in lock.as_object().into_iter().flatten() {
        if k == "definitions" {
            out.insert("strict".into(), json!(true));
        }
        out.insert(k.clone(), x.clone());
    }
    out.insert("strict".into(), json!(true));
    let tmp = dir.join(format!("{LOCK}.new"));
    if std::fs::write(&tmp, crate::jsonfmt::to_string(&Value::Object(out))).is_ok() {
        let _ = std::fs::rename(&tmp, dir.join(LOCK));
    }
}

/// A printer's machine file as text -> the machine, or everything that is wrong with it, each
/// with its line (the first line of the error says how many).
pub fn read_text(text: &str, defs: &Defs) -> anyhow::Result<(Machine, Vec<Issue>)> {
    let doc = jsonc::parse(text).map_err(|e| anyhow::anyhow!("{}:{}  {}", super::FILE, e.line, e.what))?;
    let (machine, issues) = read(&doc, defs);
    match machine {
        Some(m) => Ok((m, issues)),
        None => {
            let errors: Vec<String> = issues.iter().filter(|i| i.level == Level::Error).map(Issue::say).collect();
            // (the way out, where the strict check is what refuses)
            let out = if issues.iter().any(|i| i.level == Level::Error && i.strict) {
                "\nCorrect the lines above, or take the last change back with `scribbler hw ID undo`. To start once all the same, set SCRIBBLER_HW_CHECK=lenient."
            } else {
                ""
            };
            anyhow::bail!("the hardware file has {} error(s); nothing was changed:\n{}{out}", errors.len(), errors.join("\n"))
        }
    }
}

/// The definitions a printer's machine is read with: its lock file's, or the library's.
pub fn defs_of(dir: &Path) -> Defs {
    std::fs::read_to_string(dir.join(LOCK))
        .ok()
        .and_then(|t| serde_json::from_str::<Value>(&t).ok())
        .map(|l| Defs::from_lock(&l))
        .unwrap_or_default()
}

/// Writes the lock file where it is missing or lacks a definition the machine uses now (a part
/// added by hand since): what is missing is taken from the library as it is today.
fn keep_lock(dir: &Path, defs: &Defs, machine: &Machine) -> anyhow::Result<bool> {
    if machine.uses.iter().all(|u| defs.locked.contains_key(u)) && dir.join(LOCK).is_file() {
        return Ok(false);
    }
    let mut used: Vec<String> = defs.locked.keys().cloned().collect();
    used.extend(machine.uses.iter().filter(|u| !defs.locked.contains_key(*u)).cloned());
    let tmp = dir.join(format!("{LOCK}.new"));
    std::fs::write(&tmp, crate::jsonfmt::to_string(&defs.lock(&used)))?;
    std::fs::rename(&tmp, dir.join(LOCK))?;
    Ok(true)
}

/// Everything a start, `hw ID` and `adopt` want of a printer's hardware file at once.
#[derive(Debug)]
pub struct Compiled {
    pub machine: Machine,
    pub issues: Vec<Issue>,
    pub out: bridge::Output,
}

/// A printer's hardware file read, checked and lowered - before the question whether its chips
/// can run as the file says (`compile` asks it; `run::set` must be able to mend a file that fails it).
pub(crate) fn lowered(dir: &Path, config: &Path) -> anyhow::Result<Compiled> {
    let text = std::fs::read_to_string(dir.join(super::FILE)).map_err(|e| anyhow::anyhow!("{}: {e}", dir.join(super::FILE).display()))?;
    lowered_text(dir, config, &text)
}

/// The same for a text the file does not have yet (what a command is about to write).
pub(crate) fn lowered_text(dir: &Path, config: &Path, text: &str) -> anyhow::Result<Compiled> {
    lowered_text_with(dir, config, text, defs_of(dir))
}

/// `lowered_text` with these definitions (a lock not written yet).
pub(crate) fn lowered_text_with(dir: &Path, config: &Path, text: &str, defs: Defs) -> anyhow::Result<Compiled> {
    let (machine, issues) = read_text(text, &defs)?;
    let file = config.join("printer.cfg");
    let cfg = file.is_file().then(|| crate::cfg::read(&file)).filter(|c| !c.is_empty());
    let out = bridge::lower(&machine, &defs, Some(&dir.join("fw")), cfg.as_ref()).map_err(|refused| {
        anyhow::anyhow!(
            "today's runtime cannot run this machine; nothing was changed:\n{}",
            refused.iter().map(|r| format!("{}  {r}", super::FILE)).collect::<Vec<_>>().join("\n")
        )
    })?;
    Ok(Compiled { machine, issues, out })
}

/// A printer's hardware file compiled as a start would: read, checked, lowered to the
/// description cfg.rs would have made (the "config" stage of printer.json). `config`: the
/// folder with the printer's configuration as it is now (cfg-now), for the few values the
/// firmware imposes on hardware; it may lack a printer.cfg.
pub fn compile(dir: &Path, config: &Path) -> anyhow::Result<Compiled> {
    let Compiled { machine, issues, out } = lowered(dir, config)?;
    let text = std::fs::read_to_string(dir.join(super::FILE))?;
    // a chip set to simulated that cannot be: said with its line, and the machine does not start so
    let doc = jsonc::parse(&text).unwrap_or_default();
    let mut cannot = Vec::new();
    for c in machine.chips.iter().filter(|c| c.run == crate::simchips::SIMULATED) {
        let entry =
            out.description["mcus"].as_array().into_iter().flatten().find(|e| e["name"] == c.id.as_str()).cloned().unwrap_or(Value::Null);
        if let Err(why) = crate::simchips::can_simulate(&entry) {
            let path = format!("{}.run", c.path());
            cannot.push(
                Issue { level: Level::Error, line: doc.line(&path), path, what: format!("{why}; use \"emulated\""), strict: false }.say(),
            );
        }
    }
    if !cannot.is_empty() {
        anyhow::bail!("the hardware file has {} error(s); nothing was changed:\n{}", cannot.len(), cannot.join("\n"));
    }
    Ok(Compiled { machine, issues, out })
}

/// `compile` for a printer, with what only the printer's model can say: a chip set to simulated
/// on a model where simulated chips have not been seen through a print needs "unproven": true
/// beside it (the owner's rule: never unproven without being asked for). Not on a model taken off the list
/// (`simchips::taken_off`): its printers made before say "simulated" without the mark, and go on as they are.
pub fn checked(m: &crate::machine::Machine, config: &Path) -> anyhow::Result<Compiled> {
    let c = compile(&m.dir, config)?;
    let model = m.model();
    if !crate::simchips::by_hand(&model) {
        let doc = std::fs::read_to_string(m.dir.join(super::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()).unwrap_or_default();
        // (a chip that can only be simulated - a generic board's, one with no program of its own - has no other way to
        // run: nothing to ask for)
        let mut desc = c.out.description.clone();
        crate::simchips::mark_simulated_only(&mut desc, &model, &m.dir);
        let only =
            |id: &str| desc["mcus"].as_array().into_iter().flatten().any(|e| e["name"] == id && crate::simchips::chip_simulated_only(e));
        let unasked: Vec<String> = c.machine.chips.iter().filter(|c| c.run == crate::simchips::SIMULATED && !c.unproven && !only(&c.id)).map(|c| {
            let path = format!("{}.run", c.path());
            Issue { level: Level::Error, line: doc.line(&path), path, what: format!("simulated chips have not been seen through a print on the {} yet: write \"unproven\": true beside it to try one anyway (`scribbler hw {} run {} simulated --unproven`), or use \"emulated\"",
                                                                                   model["name"].as_str().unwrap_or("this model"), m.id, c.id), strict: false }.say()
        }).collect();
        if !unasked.is_empty() {
            anyhow::bail!("the hardware file has {} error(s); nothing was changed:\n{}", unasked.len(), unasked.join("\n"));
        }
    }
    Ok(c)
}

/// Whether a part left out is one its shipped template leaves out on purpose: a printer that runs its template
/// unchanged, and a fan the firmware drives without checking its speed (the template's fans for the part, the
/// nozzle, the board - nothing the firmware sees changes without them). Anything of a printer brought up from a
/// printer.cfg, a generic one, or a changed hardware file is not.
fn accepted(why: &str, file: &Value, defs: &Defs) -> bool {
    why == bridge::NO_TACH && changes_from_template(file, defs).is_some_and(|ch| ch.is_empty())
}

/// What a start says of the parts the simulated machine leaves out (None: nothing to say), e.g. "not simulated:
/// model_fan, nozzle_fan (fans without a speed signal). The firmware still drives their pins. `scribbler hw k1` has
/// details." - the shipped template's own accepted omissions not said.
pub fn left_out_line(left_out: &[(String, &'static str)], file: &Value, defs: &Defs, id: &str) -> Option<String> {
    let said: Vec<&(String, &str)> = left_out.iter().filter(|(_, why)| !accepted(why, file, defs)).collect();
    if said.is_empty() {
        return None;
    }
    // grouped by why, in the order first met
    let mut groups: Vec<(&str, Vec<&str>)> = Vec::new();
    for (what, why) in &said {
        match groups.iter_mut().find(|g| g.0 == *why) {
            Some(g) => g.1.push(what),
            None => groups.push((why, vec![what])),
        }
    }
    let list = groups.iter().map(|(why, whats)| format!("{} ({why})", whats.join(", "))).collect::<Vec<_>>().join("; ");
    let fans_only = groups.iter().all(|g| g.0 == bridge::NO_TACH);
    Some(format!(
        "not simulated: {list}.{} `scribbler hw {id}` has details.",
        if fans_only {
            if said.len() == 1 {
                " The firmware still drives its pin."
            } else {
                " The firmware still drives their pins."
            }
        } else {
            ""
        }
    ))
}

/// At a start, what the strict check found in the file (`issues`, as the start read it). A file held to that
/// check never comes here with a finding: its start was refused with the lines. A file from before the check
/// starts as it did, with one line that says so (Some) - unless the printer is set to lint=strict, which refuses.
/// A file from before the check that has no finding is held to it from now on: its lock says so.
pub(crate) fn held(m: &crate::machine::Machine, issues: &[Issue]) -> anyhow::Result<Option<String>> {
    let found = issues.iter().filter(|i| i.strict).count();
    if found == 0 {
        if defs_of(&m.dir).lenient {
            hold_strict(&m.dir);
        }
        return Ok(None);
    }
    if lint::strict(m) {
        anyhow::bail!(
            "not started (lint=strict): {} has {found} problem(s) that `scribbler hw {} check` reports as errors",
            super::FILE,
            m.id
        );
    }
    Ok(Some(format!(
        "{found} of these warnings are errors for `scribbler hw {} check`. The printer starts all the same, because {}.",
        m.id,
        why_accepted()
    )))
}

/// Why a start accepts the strict check's findings in this file.
fn why_accepted() -> String {
    if lenient_asked() {
        "SCRIBBLER_HW_CHECK=lenient is set".to_string()
    } else {
        format!("its {} is from before that check became strict; once they are corrected, a start holds the file to it", super::FILE)
    }
}

/// An error of the reader, with the printer's name in the commands it suggests.
fn for_printer(e: anyhow::Error, id: &str) -> anyhow::Error {
    anyhow::anyhow!(format!("{e:#}").replace("hw ID ", &format!("hw {id} ")))
}

/// At a start of a printer that runs from its hardware file: the description and the notes that
/// `prepare` goes on with, made from the file alone. A file that does not validate, or a machine
/// beyond today's runtime, stops the start with the file, the line and the reason.
pub fn at_start(m: &crate::machine::Machine, config: &Path) -> anyhow::Result<(Value, Vec<String>)> {
    // what the library has improved since the printer took it: offered, never taken by a start (the owner's decision
    // of 2026-12-11: `scribbler hw ID update`, the launcher's Update button)
    if let Some(l) = update::notice(&m.dir, &m.id) {
        eprintln!("note: {l}");
    }
    // a file from a printer.cfg, made before the file had the filament boxes' coupling: taken from printer.cfg, once
    if let Some(l) = boxes::at_start(&m.dir, config) {
        eprintln!("note: {}", l.replace("hw ID ", &format!("hw {} ", m.id)));
    }
    // a file titled by its printer.cfg's path by an earlier version: the model's name instead, once
    if let Some(l) = adopt::retitle_at_start(&m.dir, &m.model()) {
        eprintln!("note: {l}");
    }
    let c = checked(m, config).map_err(|e| for_printer(e, &m.id))?;
    run::notice_hand_edit(&m.dir);
    for i in c.issues.iter().filter(|i| i.level == Level::Warning) {
        eprintln!("warning: {}", i.say());
    }
    if let Some(note) = held(m, &c.issues)? {
        eprintln!("note: {note}");
    }
    if keep_lock(&m.dir, &defs_of(&m.dir), &c.machine)? {
        eprintln!(
            "note: {LOCK} was rewritten from the library as it is now (it was missing, or the machine uses a definition it did not have)"
        );
    }
    // (hardware=stock and machine.json's "mods": going one release after this notice)
    if let Some(n) = crate::mods::going(&m.meta, &m.id) {
        eprintln!("note: {n}");
    }
    let file =
        std::fs::read_to_string(m.dir.join(super::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()).map(|d| d.value).unwrap_or_default();
    if let Some(l) = left_out_line(&c.out.left_out, &file, &defs_of(&m.dir), &m.id) {
        eprintln!("note: {l}");
    }
    // the config check: one line where printer.cfg and the machine disagree; it stops the start only when asked (strict)
    lint::at_start(m)?;
    if c.machine.chips.is_empty() && !c.machine.off.is_empty() {
        // every controller chip is disabled: the printer's own computer runs alone, its serial lines silent - as a
        // model whose controllers are not emulated does (`Machine::prepare`, "controllers": "absent")
        eprintln!("note: no controller chip is fitted ({} disabled): the printer's own computer runs alone, and Klipper will find no chip on its serial lines",
                  c.machine.off.iter().map(Off::name).collect::<Vec<_>>().join(", "));
        return Ok((json!({"mcus": [], "controllers": "absent"}), c.out.guesses));
    }
    Ok((c.out.description, c.out.guesses))
}

/// "rev 2" of a definition this printer uses (its lock's, else the library's).
fn rev_of(defs: &Defs, kind: &str, id: &str) -> String {
    defs.get(kind, id).and_then(|d| d["rev"].as_u64()).map(|r| format!("rev {r}")).unwrap_or_else(|| "no rev".into())
}

/// What the printer's own file has that its template's machine has not, by name ("parts.x_stop",
/// "boards.main", "mechanics"); the title and the chips' run mode are the printer's own and not counted.
pub fn changes_from_template(file: &Value, defs: &Defs) -> Option<Vec<String>> {
    let t = &defs.get("printers", file["from"].as_str()?)?["machine"];
    let plain = |v: &Value| {
        let mut v = v.clone();
        // (a board's revision taken by a correction is not a change from the template)
        if let Some(o) = v.as_object_mut() {
            o.remove("rev");
        }
        for c in v["chips"].as_object_mut().into_iter().flatten() {
            if let Some(o) = c.1.as_object_mut() {
                o.remove("run");
                o.remove("unproven");
            }
        }
        v
    };
    let mut out = Vec::new();
    for group in ["boards", "parts"] {
        let (mine, theirs) = (file[group].as_object().cloned().unwrap_or_default(), t[group].as_object().cloned().unwrap_or_default());
        for (k, v) in &mine {
            if theirs.get(k).map(&plain) != Some(plain(v)) {
                out.push(format!("{group}.{k}"));
            }
        }
        out.extend(theirs.keys().filter(|k| !mine.contains_key(*k)).map(|k| format!("{group}.{k} (removed)")));
    }
    for key in ["nets", "mechanics", "calibration", "boxes", "notes"] {
        if file[key] != t[key] {
            out.push(key.to_string());
        }
    }
    Some(out)
}

/// What `scribbler hw ID` says of a printer that runs from its hardware file: a first line with
/// the template and what was changed from it, then the machine in the one-line form - the boards
/// with their definitions' revisions, each chip with how it runs, each part with its connector or
/// pin - then the file's warnings, what the firmware's configuration set, and the bridge's report.
pub fn show(m: &crate::machine::Machine) -> anyhow::Result<Vec<String>> {
    let c = checked(m, &m.dir.join("cfg-now")).map_err(|e| for_printer(e, &m.id))?;
    let text = std::fs::read_to_string(m.dir.join(super::FILE))?;
    let v = jsonc::parse(&text).map(|d| d.value).unwrap_or_default();
    let defs = defs_of(&m.dir);
    let from = match v["from"].as_str() {
        Some(f) => format!(
            "template {f} ({}), {}",
            rev_of(&defs, "printers", f),
            match changes_from_template(&v, &defs) {
                Some(ch) if ch.is_empty() => "unchanged".to_string(),
                Some(ch) => format!("{} change(s): {}", ch.len(), ch.join(", ")),
                None => "the template is not in the lock or the library any more".to_string(),
            }
        ),
        None => "no template".to_string(),
    };
    let mut out = vec![format!("{} - runs from its {} (format {FORMAT}); {from}", c.machine.title, super::FILE)];
    // (a file made by `hw import` and not accepted yet: "Draft: from printer.cfg, not reviewed (N items)")
    out.extend(review::status_line(&v));
    out.extend(crate::mods::going(&m.meta, &m.id).map(|n| format!("note: {n}")));
    if let Ok(report) = lint::of_printer(m, false) {
        out.push(format!("{}{}", report.line(&m.id), if lint::strict(m) { "   (lint=strict: a start refuses on problems)" } else { "" }));
    }
    for (id, b) in v["boards"].as_object().into_iter().flatten() {
        let is = b["is"].as_str().unwrap_or("?");
        let chips: Vec<&Chip> = c.machine.chips.iter().filter(|c| &c.board == id).collect();
        let off: Vec<&Off> = c.machine.off.iter().filter(|o| &o.board == id).collect();
        let rev = defs.board(b).and_then(|d| d["rev"].as_u64()).map(|r| format!("rev {r}")).unwrap_or_else(|| "no rev".into());
        out.push(format!(
            "  board {id} = {is} ({rev}){}",
            if off.iter().any(|o| o.chip.is_none()) {
                "   DISABLED (kept in the file, not built into the machine, with its chips and every part on it: \"enabled\": false)"
            } else if chips.is_empty() && off.is_empty() {
                "   the printer's own computer: always emulated"
            } else {
                ""
            }
        ));
        for o in off.iter().filter(|o| o.chip.is_some()) {
            out.push(format!(
                "    chip {} DISABLED (kept in the file, not built into the machine, with every part on it: \"enabled\": false)",
                o.chip.as_deref().unwrap_or("")
            ));
        }
        for chip in chips {
            let firmware = c.out.description["mcus"]
                .as_array()
                .into_iter()
                .flatten()
                .find(|e| e["name"] == chip.id.as_str())
                .and_then(|e| e["firmware"].as_str())
                .map(|f| format!(" firmware={f}"))
                .unwrap_or_default();
            out.push(format!(
                "    chip {} = {} on {} run={}{}{}{firmware}",
                chip.id,
                chip.family,
                match (&chip.serial, &chip.can) {
                    (Some(s), _) => s.clone(),
                    (None, Some(_)) => format!("CAN (canbus_uuid {})", chip.canbus_uuid.as_deref().unwrap_or("?")),
                    (None, None) => "?".to_string(),
                },
                chip.run,
                if chip.unproven && chip.run == crate::simchips::SIMULATED && !crate::simchips::by_hand(&m.model()) {
                    " (unproven on this model, asked for)"
                } else {
                    ""
                },
                chip.dict
                    .as_deref()
                    .filter(|_| chip.run == crate::simchips::SIMULATED)
                    .map(|d| format!(" ({})", crate::simdict::said(d).trim_start_matches("simulated ")))
                    .unwrap_or_default()
            ));
        }
    }
    for (id, p) in &c.machine.disabled {
        let with = c.machine.off.iter().find(|o| o.parts.contains(id) && p["enabled"] != false);
        out.push(format!(
            "  {id} = {} DISABLED ({})",
            p["is"].as_str().unwrap_or("?"),
            match with {
                Some(o) => format!("it is on {}, which is disabled", o.name()),
                None => "kept in the file, not built into the machine: \"enabled\": false".to_string(),
            }
        ));
    }
    for p in &c.machine.parts {
        // (a part mounted on something, plugged into nothing - the cutter lever: no "on")
        let on = match &p.raw["on"] {
            Value::Null => String::new(),
            Value::String(s) => format!(" on {s}"),
            other => format!(" on {}", jsonc::compact(other)),
        };
        let mut line = format!("  {} = {}{on}", p.id, p.is);
        if let Some(d) = &p.driver {
            line += &format!(" ({} {})", d.is, d.id);
        }
        for key in ["drives", "senses"] {
            if let Some(x) = p.raw[key].as_str() {
                line += &format!(" {key}={x}");
            }
        }
        let mark = |k: &str| p.raw["marks"][k].as_str().map(|m| format!(" ({m})")).unwrap_or_default();
        for (k, x) in p.raw["set"].as_object().into_iter().flatten() {
            line += &format!(" {k}={x}{}", mark(k));
        }
        // (where a figure that is not a parameter comes from: its place on a joint, its mount)
        for (k, m) in p.raw["marks"].as_object().into_iter().flatten().filter(|(k, _)| p.raw["set"].get(k.as_str()).is_none()) {
            line += &format!(" {k}: {}", m.as_str().unwrap_or("?"));
        }
        let pins: Vec<String> = p.signals.iter().filter(|(s, _)| *s != "en").map(|(s, pin)| format!("{s} {}", pin.pin)).collect();
        out.push(format!("{line:78} [{}]", pins.join(", ")));
    }
    for w in &c.machine.wires {
        out.push(format!(
            "  line {} - {}{:>pad$}[{} {}, {} {}]",
            w.ends[0],
            w.ends[1],
            "",
            c.machine.chips[w.a.chip].id,
            w.a.pin,
            c.machine.chips[w.b.chip].id,
            w.b.pin,
            pad = 78usize.saturating_sub(10 + w.ends[0].len() + w.ends[1].len()).max(1)
        ));
    }
    // what the machine shares with filament boxes ("boxes")
    if let Some(b) = &c.machine.boxes {
        let cut = b.cutter_switch.as_ref().map(|p| {
            let chip = &c.machine.chips[p.chip];
            format!("the cutter's switch is on {}.{}.{}", chip.board, chip.def, p.pin)
        });
        let said: Vec<String> = b.feeds.as_ref().map(|f| format!("they feed {f}")).into_iter().chain(cut).collect();
        if !said.is_empty() {
            out.push(format!("  filament boxes, when fitted: {}", said.join("; ")));
        }
    }
    // the joints' figures that say where they come from ("marks": the firmware's tuning, a guess)
    for (name, j) in c.machine.mechanics["joints"].as_object().into_iter().flatten() {
        let marked: Vec<String> = j["marks"]
            .as_object()
            .into_iter()
            .flatten()
            .map(|(k, m)| format!("{k}={} ({})", jsonc::compact(&j[k.as_str()]), m.as_str().unwrap_or("?")))
            .collect();
        if !marked.is_empty() {
            out.push(format!("  joint {name}: {}", marked.join(", ")));
        }
    }
    let locked: Vec<String> = defs.locked.iter().map(|(k, d)| format!("{k} rev {}", d["rev"].as_u64().unwrap_or(0))).collect();
    out.push(if locked.is_empty() {
        format!("lock: no {LOCK} (the next start writes it from the library as it is then)")
    } else {
        format!("lock ({LOCK}): {}", locked.join(", "))
    });
    for i in &c.issues {
        out.push(format!(
            "{}: {}",
            if i.strict {
                "error"
            } else if i.level == Level::Warning {
                "warning"
            } else {
                "note"
            },
            i.say()
        ));
    }
    if c.issues.iter().any(|i| i.strict) {
        out.push(format!("note: a start still accepts these errors, because {}", why_accepted()));
    }
    for f in &c.out.from_firmware {
        out.push(format!("from the firmware: {f}"));
    }
    for f in &c.out.calibration {
        out.push(format!("calibration: {f}"));
    }
    out.extend(holders::lines(m));
    out.extend(update::lines(&m.dir).iter().map(|l| l.replace("hw ID ", &format!("hw {} ", m.id))));
    for (r, (_, why)) in c.out.report.iter().zip(&c.out.left_out) {
        // (a shipped template's own: not said at a start)
        out.push(format!("not simulated{}: {r}", if accepted(why, &v, &defs) { " (as in its template, not said at a start)" } else { "" }));
    }
    for (key, mine, lib) in defs.newer_in_library() {
        out.push(format!("note: the library has a newer {key} (rev {lib}, this printer uses rev {mine}); the printer keeps its own until it is taken (a later version's `hw ID library`)"));
    }
    Ok(out)
}

/// For `status` and the window, of a printer that runs from its hardware file (None: it does
/// not): the format, the template with its revision and what was changed from it, the boards,
/// each chip with how the file says it runs, the parts with where they are plugged, the lock's
/// revisions, and `hw ID`'s lines. A file that does not read: "error".
pub fn status(m: &crate::machine::Machine) -> Option<Value> {
    if !adopted(&m.dir) {
        return None;
    }
    let mut s = json!({"format": FORMAT, "file": m.dir.join(super::FILE).display().to_string()});
    let defs = defs_of(&m.dir);
    s["lock"] = Value::Object(defs.locked.iter().map(|(k, d)| (k.clone(), json!(d["rev"].as_u64().unwrap_or(0)))).collect());
    // (the Creator 5's tool holders: where each is, where its firmware believes it is - the Hardware page's table)
    if let Some(h) = holders::table(m) {
        s["holders"] = h;
    }
    let v = std::fs::read_to_string(m.dir.join(super::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()).map(|d| d.value).unwrap_or_default();
    // (made by `hw import` and not accepted: the Hardware page's Draft banner)
    if let Some(line) = review::status_line(&v) {
        s["draft"] = json!({"line": line, "items": review::open_items(&v), "from": v["draft"]["from"]});
    }
    if let Some(f) = v["from"].as_str() {
        s["template"] = json!(f);
        s["template_rev"] = json!(defs.get("printers", f).and_then(|d| d["rev"].as_u64()));
        s["changes"] = json!(changes_from_template(&v, &defs));
        // (the template's own parts: the page tells a part added from one changed)
        if let Some(t) = defs.get("printers", f) {
            s["template_parts"] =
                json!(t["machine"]["parts"].as_object().map(|o| o.keys().cloned().collect::<Vec<_>>()).unwrap_or_default());
        }
    }
    // the hardware update offered (what each change brings, in words), the user's values an update left (`hw ID update
    // PATH` takes the template's), and the last update while it can be undone
    s["update"] = update::available(&m.dir);
    s["corrections"] = json!(update::offered(&m.dir));
    s["last_update"] = update::last_update(&m.dir).unwrap_or(Value::Null);
    // the joins between boards, and the mechanics (the page's Buses and Mechanics)
    s["nets"] = v["nets"].clone();
    s["mechanics"] = v["mechanics"].clone();
    // the file changed outside scribbler since its last save (not yet in its history): what changed, as a diff
    if let (Some(last), Ok(now)) = (run::history_files(&m.dir).last(), std::fs::read_to_string(m.dir.join(super::FILE))) {
        if let Ok(before) = std::fs::read_to_string(last) {
            if before != now {
                s["edited_by_hand"] = json!(super::config_now::unified(super::FILE, &before, &now));
            }
        }
    }
    match checked(m, &m.dir.join("cfg-now")) {
        Ok(c) => {
            s["boards"] = Value::Object(
                v["boards"]
                    .as_object()
                    .into_iter()
                    .flatten()
                    .map(|(id, b)| {
                        let def = defs.board(b);
                        let mut e = json!({"is": b["is"], "rev": def.and_then(|d| d["rev"].as_u64())});
                        // (said only where it is so: a printer's status stays what it was otherwise)
                        if b["enabled"] == false {
                            e["enabled"] = json!(false);
                        }
                        if let Some(name) = def.and_then(|d| d["name"].as_str()) {
                            e["name"] = json!(name);
                        }
                        if def.is_some_and(|d| !d["host"].is_null()) {
                            e["host"] = json!(true);
                        }
                        (id.clone(), e)
                    })
                    .collect(),
            );
            s["chips"] = c
                .machine
                .chips
                .iter()
                .map(|c| {
                    let mut e = json!({"name": c.id, "board": c.board, "family": c.family, "serial": c.serial, "run": c.run});
                    // (how Klipper tells it on USB or CAN, where the file says: `identity`)
                    if let Some(uid) = &c.uid {
                        e["uid"] = json!(uid);
                    }
                    if c.can.is_some() {
                        e["canbus_uuid"] = json!(c.canbus_uuid);
                    }
                    e
                })
                .collect();
            let doc = std::fs::read_to_string(m.dir.join(super::FILE)).ok().and_then(|t| jsonc::parse(&t).ok()).unwrap_or_default();
            // (what the window's Hardware page shows of a part: its plain name and kind, Klipper's name, its values with what they may be)
            let about = |id: &str, is: &str, raw: &Value| {
                let ty = defs.get("devices", is).cloned().unwrap_or(Value::Null);
                let mut e = json!({"name": ty["name"], "kind": ty["kind"], "label": plain_name(id, ty["netlist"]["rule"].as_str().unwrap_or(""), raw), "cfg": raw["cfg"].as_str().unwrap_or(id), "line": doc.line(&format!("parts.{id}")),
                       "drives": raw["drives"], "senses": raw["senses"], "set": raw["set"], "note": raw["note"], "params": ty["netlist"]["params"]});
                // (the Hardware page's tags and marks, said only where the file has them: the kit a part came with, its
                // values only assumed for this model, how a unit runs, the body it is mounted on, the part it is fed from)
                for (key, v) in [
                    ("kit", &raw["kit"]),
                    ("marks", &raw["marks"]),
                    ("run", &raw["run"]),
                    ("mount", &raw["mount"]["body"]),
                    ("feeds_from", &raw["feeds_from"]),
                ] {
                    if !v.is_null() {
                        e[key] = v.clone();
                    }
                }
                e
            };
            let with = |mut entry: Value, more: Value| {
                for (k, x) in more.as_object().into_iter().flatten() {
                    entry[k] = x.clone();
                }
                entry
            };
            s["parts"] = c
                .machine
                .parts
                .iter()
                .map(|p| {
                    let mut e = with(
                        json!({"id": p.id, "is": p.is, "on": p.raw["on"], "enabled": true,
                    "pins": p.signals.iter().filter(|(s, _)| *s != "en").map(|(s, pin)| format!("{s} {}", pin.pin)).collect::<Vec<_>>(),
                    "driver": p.driver.as_ref().map(|d| json!({"id": d.id, "is": d.is, "interface": d.interface}))}),
                        about(&p.id, &p.is, &p.raw),
                    );
                    // (said only where there is one: the parameters today's simulated machine does not use, each with why)
                    let unused = bridge::not_used(&c.machine, p);
                    if !unused.is_empty() {
                        e["not_used"] = Value::Object(unused.into_iter().map(|(k, why)| (k, json!(why))).collect());
                    }
                    e
                })
                .collect();
            let ghosts = lint::ghosts(&doc, &defs);
            s["disabled"] = c.machine.disabled.iter().map(|(id, p)| with(json!({"id": id, "is": p["is"], "on": p["on"], "enabled": false,
                "pins": ghosts.iter().find(|g| &g.id == id).map(|g| g.signals.iter().filter(|(s, _)| *s != "en").map(|(s, pin)| format!("{s} {}", pin.pin)).collect::<Vec<_>>())}),
                about(id, p["is"].as_str().unwrap_or(""), p))).collect();
            s["acknowledged"] = doc.value["ack"].clone();
            // boards and chips kept in the file and not built, each with what went with it
            s["off"] = c
                .machine
                .off
                .iter()
                .map(|o| json!({"name": o.name(), "board": o.board, "chip": o.chip, "chips": o.chips, "parts": o.parts}))
                .collect();
            s["not_carried"] = json!(c.out.report);
            // (said only where there is one: the strict check's findings in a file from before that check - errors for
            // `hw ID check`, accepted at a start)
            if c.issues.iter().any(|i| i.strict) {
                s["strict_findings"] =
                    c.issues.iter().filter(|i| i.strict).map(|i| json!({"line": i.line, "path": i.path, "what": i.what})).collect();
            }
        }
        Err(e) => s["error"] = json!(format!("{:#}", for_printer(e, &m.id))),
    }
    // the config check, against printer.cfg as the last start read it
    match lint::of_printer(m, false) {
        Ok(report) => {
            s["config_check"] = report.json(&m.id);
            s["config_check"]["strict"] = json!(lint::strict(m));
        }
        Err(e) => s["config_check"] = json!({"error": format!("{e:#}")}),
    }
    if let Ok(lines) = show(m) {
        s["lines"] = json!(lines);
    }
    Some(s)
}

#[cfg(test)]
mod boxes_tests;
#[cfg(test)]
mod identity_tests;
#[cfg(test)]
mod plus4_tests;
#[cfg(test)]
mod reference_tests;
#[cfg(test)]
mod strict_tests;
#[cfg(test)]
mod tests;
#[cfg(test)]
mod update_tests;
