//! `scribbler hw import printer.cfg`: a **draft** format 3 machine from a printer's configuration
//! (hw-netlist-design.md, section 6). A bring-up step, done once: the draft is then the printer's
//! hardware file, reviewed (`review`) and edited like any other; printer.cfg is only read.
//!
//! Three steps:
//! 1. cfg.rs reads the configuration (`cfg::describe_with`: today's description), with the model's hints
//!    where a model is named and a chip family for every chip that can be told one (`families`).
//! 2. The description is *raised* to parts (`raise`): motors with their drivers' lines, end switches,
//!    heaters and their thermistors, gauges, fans, switches, accelerometers, lights - each a part of a
//!    library type, with the section of printer.cfg it came from.
//! 3. Each chip gets the library board whose connectors fit its parts best (`draft_boards`), and the
//!    parts go onto those connectors; a chip no board fits sits on a board that is only a chip
//!    (`unknown`), its parts on raw pins.
//!
//! What the draft says about itself, in its `"draft"` block: what it was made from, each chip's family
//! and board with how they were found, what is **undecided**, the sections with pins that became no
//! part (**unread**), what cfg.rs reads and the parts do not carry yet (**not_carried**, found by
//! lowering the draft with the bridge and comparing with cfg.rs's description), and for each item the
//! line of printer.cfg it came from. Uncertain values carry a mark beside them (`"marks"`): "guessed"
//! (a default; nothing says), "inferred" (from a rule or a name), "from-config" (firmware tuning taken
//! as hardware: mm a turn, travel, where an end switch is).

use super::draft_boards::{self as boards, Proto};
use super::{bridge, unknown, Defs};
use crate::cfg::{self, Config, Hints};
use crate::hw::library;
use anyhow::{bail, Result};
use indexmap::IndexMap;
use serde_json::{json, Map, Value};
use std::io::Write;
use std::path::{Path, PathBuf};

pub const GUESSED: &str = "guessed";
pub const INFERRED: &str = "inferred";
/// Firmware tuning taken as hardware (the audit's finding 6).
pub const FROM_CONFIG: &str = "from-config";
/// The marks, least certain first (the order of a review).
pub const MARKS: &[&str] = &[GUESSED, INFERRED, FROM_CONFIG];

/// What an import is told besides the configuration.
#[derive(Debug, Clone, Default)]
pub struct Options {
    /// the printer's model (models.json), where it is one: its hints for cfg.rs, and its boards preferred among equals
    pub model: Option<Value>,
    /// the folder with the printer's firmware files (the model's own package): cfg.rs then tells the chips' families
    pub fw: Option<PathBuf>,
    /// chip.NAME=FAMILY
    pub chip: IndexMap<String, String>,
    /// board.NAME=PART (also board.host=PART)
    pub board: IndexMap<String, String>,
    /// fw.NAME=klipper.bin: a chip's firmware, read for its dictionary only
    pub firmware: IndexMap<String, PathBuf>,
    /// the machine's title (else made from the file's name)
    pub title: Option<String>,
}

impl Options {
    /// From the command's words: model=ID, fw=DIR, fw.NAME=FILE, chip.NAME=FAMILY, board.NAME=PART, title=TEXT.
    pub fn from_pairs(pairs: &[(String, String)]) -> Result<Options> {
        let mut o = Options::default();
        for (k, v) in pairs {
            match (k.as_str(), k.split_once('.')) {
                ("model", _) => {
                    let Some(model) = crate::machine::model(v) else { bail!("model={v}: no such model (`scribbler models` lists them)") };
                    o.model = Some(model);
                }
                ("fw", _) => o.fw = Some(PathBuf::from(v)),
                ("title", _) => o.title = Some(v.clone()),
                (_, Some(("fw", name))) => {
                    o.firmware.insert(name.to_string(), PathBuf::from(v));
                }
                (_, Some(("chip", name))) => {
                    o.chip.insert(name.to_string(), v.clone());
                }
                (_, Some(("board", name))) => {
                    o.board.insert(name.to_string(), v.clone());
                }
                _ => bail!("{k}={v}: not an option of the import (model=ID, fw=FOLDER, fw.CHIP=klipper.bin, chip.CHIP=FAMILY, board.CHIP=BOARD, title=TEXT)"),
            }
        }
        Ok(o)
    }
}

/// A draft, and what to say of it.
#[derive(Debug, Clone)]
pub struct Draft {
    /// the machine file
    pub file: Value,
    /// the same as text, in the library's form: what is written as hardware.json
    pub text: String,
    /// what the import has to say, in plain lines (each chip's family and board, then what is undecided)
    pub said: Vec<String>,
}

// ---------------------------------------------------------------------------------------------
// printer.cfg with its lines

/// Where each section and key of the configuration is written: file and line.
#[derive(Debug, Default)]
pub struct Lines {
    /// (section, key) -> (file, line, value); key "" is the section's own line
    at: IndexMap<(String, String), (String, usize)>,
    /// the main file's text, for the comments around a section
    main: Vec<String>,
}

impl Lines {
    pub fn read(path: &Path) -> Lines {
        let mut l = Lines::default();
        let mut seen = Vec::new();
        l.scan(path, &mut seen);
        l.main = std::fs::read_to_string(path).unwrap_or_default().lines().map(str::to_string).collect();
        l
    }

    fn scan(&mut self, path: &Path, seen: &mut Vec<PathBuf>) {
        if seen.contains(&path.to_path_buf()) || seen.len() > 64 {
            return;
        }
        seen.push(path.to_path_buf());
        let Ok(text) = std::fs::read_to_string(path) else { return };
        let name = path.file_name().unwrap_or_default().to_string_lossy().to_string();
        let dir = path.parent().unwrap_or(Path::new(".")).to_path_buf();
        let mut section = String::new();
        for (n, raw) in text.lines().enumerate() {
            let line = raw.split(['#', ';']).next().unwrap_or("").trim_end();
            if line.trim().is_empty() || raw.starts_with([' ', '\t']) {
                continue;
            }
            if let Some(s) = line.trim().strip_prefix('[').and_then(|s| s.strip_suffix(']')) {
                section = s.trim().to_string();
                if let Some(pattern) = section.strip_prefix("include ") {
                    for f in cfg::matching(&dir, pattern.trim()) {
                        self.scan(&f, seen);
                    }
                }
                self.at.entry((section.clone(), String::new())).or_insert((name.clone(), n + 1));
                continue;
            }
            if let Some((k, _)) = line.split_once([':', '=']) {
                self.at.insert((section.clone(), k.trim().to_string()), (name.clone(), n + 1));
            }
        }
    }

    /// "printer.cfg:45 [stepper_x] rotation_distance" (the key's line, else the section's; None: not in the files)
    pub fn of(&self, section: &str, key: &str) -> Option<String> {
        if let Some((file, line)) = self.at.get(&(section.to_string(), key.to_string())).filter(|_| !key.is_empty()) {
            return Some(format!("{file}:{line} [{section}] {key}"));
        }
        self.at.get(&(section.to_string(), String::new())).map(|(file, line)| format!("{file}:{line} [{section}]"))
    }

    /// The comments of the main file just above a section and inside it, with their lines.
    fn comments(&self, section: &str) -> Vec<(usize, String)> {
        let Some(start) =
            self.main.iter().position(|l| l.trim().strip_prefix('[').and_then(|s| s.split(']').next()).map(str::trim) == Some(section))
        else {
            return Vec::new();
        };
        let mut out = Vec::new();
        // (the file's opening comment says what board it is for: the main chip's)
        if section == "mcu" {
            for (n, l) in self.main.iter().enumerate().take_while(|(_, l)| !l.trim_start().starts_with('[')) {
                if let Some((_, c)) = l.split_once('#') {
                    out.push((n + 1, c.to_string()));
                }
            }
        }
        for n in start.saturating_sub(3)..self.main.len() {
            let l = &self.main[n];
            if n > start && l.trim_start().starts_with('[') {
                break;
            }
            if let Some((_, c)) = l.split_once('#') {
                out.push((n + 1, c.to_string()));
            }
        }
        out
    }
}

// ---------------------------------------------------------------------------------------------
// the chips' families

/// The library's chip family of an MCU as Klipper names it ("stm32g0b1xx", "gd32f303xe").
pub fn family_of_mcu(mcu: &str) -> Option<String> {
    let mcu = mcu.to_ascii_lowercase();
    library::list("chips").into_iter().find_map(|(id, c)| {
        let named = c["klipper_mcu"].as_array().into_iter().flatten().filter_map(Value::as_str).any(|p| cfg::wildcard(p, &mcu));
        (id != cfg::OWN_CORE_FAMILY && (named || mcu.starts_with(&id))).then_some(id)
    })
}

/// The families a chip can be said to be (`chip.NAME=`).
pub fn families() -> Vec<String> {
    library::list("chips").into_iter().map(|(id, _)| id).filter(|id| id != cfg::OWN_CORE_FAMILY).collect()
}

/// Words of a text that look like a microcontroller's name ("STM32F402", "gd32f303xe").
fn mcu_words(text: &str) -> Vec<String> {
    text.split(|c: char| !c.is_ascii_alphanumeric())
        .map(str::to_ascii_lowercase)
        .filter(|w| {
            w.len() >= 6 && ["stm32", "gd32", "at32", "n32g", "rp2040", "rp2350", "lpc17", "sam", "atmega"].iter().any(|p| w.starts_with(p))
        })
        .collect()
}

/// How a chip's family was found, or why not.
#[derive(Debug, Clone)]
struct Family {
    /// the chip as the configuration names it
    name: String,
    family: Option<String>,
    /// "said (chip.mcu=)", "its firmware's dictionary (stm32g0b1xx)", "its USB name", "a comment at printer.cfg:12"
    by: String,
    /// less than certain: the draft says so
    inferred: bool,
}

fn family_of(name: &str, cfg: &Config, lines: &Lines, o: &Options, file: &str) -> Result<Family> {
    let section = if name == "mcu" { "mcu".to_string() } else { format!("mcu {name}") };
    let known = |family: String, by: String, inferred: bool| Family { name: name.to_string(), family: Some(family), by, inferred };
    if let Some(f) = o.chip.get(name) {
        let f = f.to_ascii_lowercase();
        if library::chip(&f).is_none() || f == cfg::OWN_CORE_FAMILY {
            bail!("chip.{name}={f}: the library has no chip file for it (it has: {})", families().join(", "));
        }
        return Ok(known(f, format!("said (chip.{name}=)"), false));
    }
    if let Some(file) = o.firmware.get(name) {
        let Some(mcu) = crate::firmware::dictionary(file).and_then(|d| d["config"]["MCU"].as_str().map(str::to_string)) else {
            bail!("fw.{name}={}: not a Klipper firmware (no dictionary in it)", file.display());
        };
        return Ok(match family_of_mcu(&mcu) {
            Some(f) => known(f, format!("its firmware's dictionary ({mcu})"), false),
            None => Family {
                name: name.to_string(),
                family: None,
                by: format!("its firmware is for a \"{mcu}\", which the library has no chip file for"),
                inferred: false,
            },
        });
    }
    let serial = cfg.get(&section).and_then(|s| s.get("serial")).map(|s| s.trim().to_string()).unwrap_or_default();
    let mut unknown_word: Option<String> = None;
    if serial.contains("/by-id/") || serial.contains("/by-path/") {
        for w in mcu_words(&serial) {
            match family_of_mcu(&w) {
                Some(f) => return Ok(known(f, format!("its USB name ({w})"), true)),
                None => unknown_word = unknown_word.or(Some(format!("its USB name says \"{w}\", which the library has no chip file for"))),
            }
        }
    }
    for (line, text) in lines.comments(&section) {
        for w in mcu_words(&text) {
            match family_of_mcu(&w) {
                Some(f) => return Ok(known(f, format!("a comment at {file}:{line} (\"{w}\")"), true)),
                None => {
                    unknown_word =
                        unknown_word.or(Some(format!("a comment at {file}:{line} says \"{w}\", which the library has no chip file for")))
                }
            }
        }
    }
    Ok(Family {
        name: name.to_string(),
        family: None,
        by: unknown_word.unwrap_or_else(|| "nothing says what it is".to_string()),
        inferred: false,
    })
}

/// A stand-in for a chip's firmware where none was given: only a dictionary that names the chip (what
/// cfg.rs reads of a firmware file). It never runs.
fn stand_in(mcu: &str) -> Vec<u8> {
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    let _ = z.write_all(json!({"config": {"MCU": mcu}}).to_string().as_bytes());
    z.finish().unwrap_or_default()
}

// ---------------------------------------------------------------------------------------------
// pins

/// The configuration's pins, as cfg.rs numbers them: by the chips that are there.
struct Pins<'a> {
    cfg: &'a Config,
    /// the chips that are in the description, as the configuration names them, in its order
    present: Vec<String>,
}

impl Pins<'_> {
    /// "!nozzle_mcu: PB7" -> (1, "PB7", inverted)
    fn parse(&self, text: &str) -> Option<(usize, String, bool)> {
        let inverted = text.contains('!');
        let t = text.trim().trim_start_matches(['!', '^', '~']).trim();
        let (mcu, t) = match t.split_once(':') {
            Some((a, b)) => (a.trim(), b.trim().trim_start_matches(['!', '^', '~']).trim()),
            None => ("mcu", t),
        };
        let i = self.present.iter().position(|m| m == mcu)?;
        let alias = self
            .cfg
            .get(&format!("board_pins {mcu}"))
            .or_else(|| self.cfg.get("board_pins").filter(|_| mcu == "mcu"))
            .and_then(|s| s.get("aliases"))
            .and_then(|a| a.split(',').filter_map(|p| p.split_once('=')).find(|(k, _)| k.trim() == t).map(|(_, v)| v.trim().to_string()));
        let pin = alias.unwrap_or_else(|| t.to_string());
        let ok = pin.len() >= 3 && pin.starts_with('P') && pin[2..].chars().all(|c| c.is_ascii_digit()) || pin.starts_with("gpio");
        ok.then_some((i, pin, inverted))
    }

    /// A key of a section, as a pin.
    fn of(&self, section: &str, key: &str) -> Option<(usize, String, bool)> {
        self.parse(self.cfg.get(section)?.get(key)?)
    }

    /// The first section (and its key) that has this pin, among those a test takes.
    fn section_with(&self, pin: &(usize, String), take: impl Fn(&str) -> bool) -> Option<(String, String)> {
        for (section, keys) in self.cfg {
            if !take(section) {
                continue;
            }
            for (k, v) in keys {
                if !k.contains("pin") {
                    continue;
                }
                if v.split(',').filter_map(|one| self.parse(one)).any(|(c, p, _)| c == pin.0 && p == pin.1) {
                    return Some((section.clone(), k.clone()));
                }
            }
        }
        None
    }
}

/// "0:PC2" of the description -> (0, "PC2")
fn dpin(v: &Value) -> Option<(usize, String)> {
    let (c, p) = v.as_str()?.split_once(':')?;
    Some((c.parse().ok()?, p.to_string()))
}

/// A number as a person writes it: whole where it is whole.
fn num(v: f64) -> Value {
    if v.fract() == 0.0 && v.abs() < 1e15 {
        json!(v as i64)
    } else {
        json!(v)
    }
}

/// A configuration value as a number ("1.50", "14397 # raw", "2.0").
fn number(text: &str) -> Option<f64> {
    text.split(['#', ';']).next().unwrap_or("").trim().parse().ok()
}

fn id_of(text: &str) -> String {
    let mut id: String = text.to_ascii_lowercase().chars().map(|c| if c.is_ascii_alphanumeric() { c } else { '_' }).collect();
    while id.contains("__") {
        id = id.replace("__", "_");
    }
    let id = id.trim_matches('_').to_string();
    if id.is_empty() {
        "part".to_string()
    } else {
        id
    }
}

// ---------------------------------------------------------------------------------------------
// the raise: description -> parts on raw pins

struct Raise<'a> {
    d: &'a Value,
    cfg: &'a Config,
    pins: &'a Pins<'a>,
    lines: &'a Lines,
    families: Vec<String>,
    protos: Vec<Proto>,
    /// the description's keys that became parts
    raised: Vec<&'static str>,
    /// the description's keys of parts that were read from the configuration itself, where cfg.rs reads nothing:
    /// what the bridge then says under them is the draft's own, not something printer.cfg has and the parts lack
    direct: Vec<&'static str>,
    /// path -> the line of printer.cfg it came from
    from: Map<String, Value>,
    /// the motors of Z that lift a gantry's corners, as the mechanics list them
    z_motors: Vec<Value>,
    /// a printer of the user's own: no model was named
    own: bool,
    /// the model's boards that hang on a line behind one of its chips: (the chip's name, their description's file)
    behind: Vec<(String, String)>,
    /// thermistors printer.cfg names by a type the library lacks: (section, the type's name, the part, the type taken)
    lacked: Vec<(String, String, String, String)>,
}

/// Klipper's thermistor types that the library has a part type for, by Klipper's name.
const LIBRARY_THERMISTORS: &[(&str, &str)] = &[
    ("EPCOS 100K B57560G104F", "thermistor/ntc-100k"),
    ("Generic 3950", "thermistor/generic-3950"),
    ("NTC 100K MGB18-104F39050L32", "thermistor/ntc-100k-mgb18"),
    ("ATC Semitec 104GT-2", "thermistor/semitec-104gt2"),
    ("ATC Semitec 104NT-4-R025H42G", "thermistor/semitec-104nt4"),
];

impl Raise<'_> {
    fn take(&mut self, base: &str) -> String {
        let mut id = id_of(base);
        let mut n = 1;
        while self.protos.iter().any(|p| p.id == id) {
            n += 1;
            id = format!("{}_{n}", id_of(base));
        }
        id
    }

    /// Whether a chip is on the tool head: named so (nozzle_mcu, an EBB board), or the chip that steps the
    /// extruder while another steps X (QIDI's Plus 4: [mcu] is its tool head, the mainboard [mcu U_1]).
    fn head_chip(&self, c: usize) -> bool {
        let named = self
            .pins
            .present
            .get(c)
            .is_some_and(|n| n != "mcu" && (n.contains("nozzle") || n.contains("head") || n.contains("ebb") || n.contains("EBB")));
        let chip_of = |i: usize| dpin(&self.d["axes"][i]["step"]).map(|(c, _)| c);
        named || (chip_of(3) == Some(c) && chip_of(0).is_some_and(|x| x != c))
    }

    fn add(&mut self, mut p: Proto, section: &str, key: &str) {
        if !section.is_empty() {
            if p.id != section {
                p.fields.insert("cfg".into(), json!(section));
            }
            if let Some(at) = self.lines.of(section, key) {
                self.from.insert(format!("parts.{}", p.id), json!(at));
            }
        }
        self.protos.push(p);
    }

    /// The thermistor type of a section's sensor_type, and whether that is certain.
    fn thermistor(&self, section: &str) -> (&'static str, bool) {
        let ty = self.cfg.get(section).and_then(|s| s.get("sensor_type")).map(|s| s.trim().to_string()).unwrap_or_default();
        if let Some((_, is)) = LIBRARY_THERMISTORS.iter().find(|(name, _)| name.eq_ignore_ascii_case(&ty)) {
            return (is, true);
        }
        if self.lacked_thermistor(section).is_some() {
            // (a type of Klipper's, or a name nothing defines, that the library has no part for: its nearest by name, unsure)
            return (if ty.contains("3950") { "thermistor/generic-3950" } else { "thermistor/ntc-100k" }, false);
        }
        if ty.contains("MGB18") {
            ("thermistor/ntc-100k-mgb18", true)
        } else if ty.contains("3950") {
            ("thermistor/generic-3950", true)
        } else if ty.contains("100K") || ty.contains("104") || ty.contains("ATC Semitec") {
            ("thermistor/ntc-100k", true)
        } else {
            ("thermistor/ntc-100k", false)
        }
    }

    /// A section's sensor_type that names a sensor the library has no type for: one of Klipper's own
    /// ("Honeywell 100K 135-104LAG-J01", "PT1000") or a name no [thermistor NAME] of the configuration defines. None: no
    /// sensor_type, one of the library's, or the configuration's own table.
    fn lacked_thermistor(&self, section: &str) -> Option<String> {
        let ty = self.cfg.get(section)?.get("sensor_type")?.trim().to_string();
        let library = LIBRARY_THERMISTORS.iter().any(|(name, _)| name.eq_ignore_ascii_case(&ty));
        let own_table = self.cfg.keys().any(|s| s.strip_prefix("thermistor ").is_some_and(|n| n.trim() == ty));
        // (what is not read through an analogue input - a converter on a bus, the chip's own sensor - is not this question;
        // a PT1000 or an AD595 is: read there, it would be taken for a thermistor)
        let other = ["MAX", "BME", "DS18", "HTU", "SHT", "LM75", "AHT", "SI70", "temperature_", "motor_"]
            .iter()
            .any(|p| ty.to_ascii_uppercase().starts_with(&p.to_ascii_uppercase()));
        (!ty.is_empty() && !library && !own_table && !other).then_some(ty)
    }

    /// A thermistor part's type where printer.cfg names one the library lacks: its "is" marked guessed, and the
    /// draft's undecided list says so.
    fn flag_thermistor(&mut self, t: &mut Proto, section: &str) {
        if let Some(name) = self.lacked_thermistor(section) {
            t.marks.insert("is".into(), json!(GUESSED));
            self.lacked.push((section.to_string(), name, t.id.clone(), t.is.clone()));
        }
    }

    fn heater(&mut self, key: &'static str, id: &str, is: &str, section: &str, body: &str) {
        let h = &self.d[key];
        let Some(gate) = dpin(&h["pin"]) else { return };
        let mut p = Proto::new(id, is);
        p.lines.insert("gate".into(), gate);
        p.active_low = h["heat_low"] == true;
        p.fields.insert("mount".into(), json!({"body": body}));
        let watts = h["watts"].as_f64().unwrap_or(if key == "bed" { 300.0 } else { 60.0 });
        p.fields.insert("set".into(), json!({"watts": num(watts)}));
        // (cfg.rs's own figure unless the configuration is of a mains bed: nothing in a configuration says a heater's power)
        p.marks.insert("watts".into(), json!(GUESSED));
        self.add(p, section, "heater_pin");
        // a thermocouple converter in the thermistor's place (sensor_type: MAX6675, on three pins of a chip)
        let converter = self.cfg.get(section).and_then(|s| s.get("sensor_type")).is_some_and(|t| t.trim().eq_ignore_ascii_case("MAX6675"));
        let bus = |key: &str| self.pins.of(section, key).map(|(c, p, _)| (c, p));
        if let (true, Some(cs), Some(clk), Some(miso)) =
            (converter, bus("sensor_pin"), bus("spi_software_sclk_pin"), bus("spi_software_miso_pin"))
        {
            let mut t = Proto::new(&format!("{}_temp", id.trim_end_matches("_heater")), "thermocouple/max6675");
            t.lines.insert("cs".into(), cs);
            t.lines.insert("clk".into(), clk);
            t.lines.insert("miso".into(), miso);
            t.fields.insert("senses".into(), json!(id));
            self.add(t, section, "sensor_pin");
            self.raised.push(key);
            // (cfg.rs knows no converter: it takes sensor_pin for an analogue input)
            self.direct.extend(["thermocouple", "hotend"]);
            return;
        }
        let chip = h["adc_mcu"].as_u64().unwrap_or(0) as usize;
        let pin = self
            .pins
            .of(section, "sensor_pin")
            .map(|(c, p, _)| (c, p))
            .or_else(|| Some((chip, library::adc_pin(self.families.get(chip)?, h["adc_channel"].as_i64()?)?)));
        if let Some(pin) = pin {
            let (ty, sure) = self.thermistor(section);
            let table = &self.d["thermistor_tables"][key];
            let mut t =
                Proto::new(&format!("{}_temp", id.trim_end_matches("_heater")), if table.is_object() { "thermistor/table" } else { ty });
            t.lines.insert("signal".into(), pin);
            t.fields.insert("senses".into(), json!(id));
            if table.is_object() {
                t.fields.insert("set".into(), json!({"points": table["points"]}));
                t.pullup = table["pullup"].as_f64();
            } else if !sure {
                t.marks.insert("is".into(), json!(INFERRED));
                self.flag_thermistor(&mut t, section);
            }
            self.add(t, section, "sensor_pin");
        }
        self.raised.push(key);
    }

    fn run(&mut self) {
        let d = self.d;
        // ---- the motors of X, Y, Z and E, their drivers and end switches
        for (i, (axis, section)) in [("x", "stepper_x"), ("y", "stepper_y"), ("z", "stepper_z"), ("e", "extruder")].iter().enumerate() {
            let a = &d["axes"][i];
            let (Some(step), Some(dir)) = (dpin(&a["step"]), dpin(&a["dir"])) else { continue };
            let mut p = Proto::new(section, "motor/stepper");
            p.lines.insert("step".into(), step);
            p.lines.insert("dir".into(), dir);
            if let Some((c, pin, _)) = self.pins.of(section, "enable_pin") {
                p.lines.insert("en".into(), (c, pin));
            }
            let dr = a["driver"].as_i64().filter(|n| *n >= 0).map(|n| &d["drivers"][n as usize]);
            if let Some(dr) = dr {
                let is = match dr["version"].as_i64() {
                    Some(0x20) => "driver/tmc2208",
                    Some(0x40) => "driver/tmc2240",
                    _ => "driver/tmc2209",
                };
                p.driver = Some(is.to_string());
                p.address = dr["addr"].as_i64();
                if let Some(cs) = dpin(&dr["cs"]) {
                    p.lines.insert("cs".into(), cs);
                }
                if let Some(rx) = dpin(&dr["rx"]) {
                    p.lines.insert("uart".into(), rx.clone());
                    if let Some(tx) = dpin(&dr["tx"]).filter(|tx| *tx != rx) {
                        p.lines.insert("uart_tx".into(), tx);
                    }
                }
                if let Some(diag) = dpin(&dr["diag"]) {
                    p.lines.insert("diag".into(), diag);
                }
            }
            p.fields.insert("drives".into(), json!(axis));
            let mut set = Map::new();
            let full = self.cfg.get(*section).and_then(|s| s.get("full_steps_per_rotation")).and_then(|v| v.trim().parse::<f64>().ok());
            if let Some(full) = full.filter(|f| *f != 200.0) {
                set.insert("steps_per_rev".into(), num(full));
            }
            if a["dir_low_is_up"] == true {
                set.insert("sense".into(), json!(-1));
            }
            if !set.is_empty() {
                p.fields.insert("set".into(), Value::Object(set));
            }
            // the extruder of a model whose extruder drive is a board of its own on a line behind the chip that steps
            // it (the K2's): a motor with its own controller, and that board's description
            let chip = p.lines.get("step").and_then(|(c, _)| self.pins.present.get(*c)).map(String::as_str);
            if let (3, Some((_, file))) = (i, self.behind.iter().find(|(c, _)| Some(c.as_str()) == chip)) {
                p.is = "motor/closed-loop".to_string();
                p.driver = None;
                p.lines.retain(|k, _| matches!(k.as_str(), "step" | "dir" | "en"));
                let mut set = p.fields.get("set").and_then(Value::as_object).cloned().unwrap_or_default();
                set.insert("behind".into(), json!(file));
                p.fields.insert("set".into(), Value::Object(set));
                p.marks.insert("is".into(), json!(INFERRED));
            }
            p.id = section.to_string();
            self.add(p, section, "step_pin");
            if let (true, Some(stop)) = (i < 3, dpin(&a["stop"])) {
                // a switch at the high end of X or Y is pressed at and above its place; cfg.rs does not say that of a
                // motor's "stalled" line that the axis is homed by: so that is what such a line is
                let home = a["stop_at"].as_f64().unwrap_or(0.0);
                let get = |k: &str| {
                    self.cfg.get(*section).and_then(|s| s.get(k)).and_then(|v| v.split('#').next().unwrap_or("").trim().parse::<f64>().ok())
                };
                let high_end = match (get("position_min").or(Some(0.0)), get("position_max")) {
                    (Some(lo), Some(hi)) => i < 2 && (home - hi).abs() < (home - lo).abs(),
                    _ => false,
                };
                let stall = high_end && a["stop_above"] != true || d["cutter"]["stalled"] == a["stop"];
                let mut s = Proto::new(&format!("{axis}_stop"), if stall { "endstop/motor-stall" } else { "endstop/switch" });
                s.lines.insert("signal".into(), stop);
                s.fields.insert("at".into(), json!({"joint": axis, "pos": num(home)}));
                let pressed_high = a["stop_high"] == true;
                if pressed_high != stall {
                    s.fields.insert("set".into(), json!({"pressed": if pressed_high { "high" } else { "low" }}));
                }
                if stall {
                    s.marks.insert("is".into(), json!(INFERRED));
                }
                s.marks.insert("at".into(), json!(FROM_CONFIG));
                self.add(s, section, "endstop_pin");
            }
        }
        self.raised.extend(["axes", "drivers"]);
        // ---- further motors of Z, each lifting a corner of a gantry (the first of them is the Z axis's own)
        let mut z_motors = Vec::new();
        for z in d["z_motors"].as_array().into_iter().flatten() {
            let (Some(step), Some(dir)) = (dpin(&z["step"]), dpin(&z["dir"])) else { continue };
            let at = json!([num(z["x"].as_f64().unwrap_or(0.0)), num(z["y"].as_f64().unwrap_or(0.0))]);
            if let Some(known) = self.protos.iter().find(|p| p.lines.get("step") == Some(&step)) {
                z_motors.push(json!({"motor": known.id, "at": at}));
                continue;
            }
            let Some((section, _)) = self.pins.section_with(&step, |s| s.starts_with("stepper_z")) else { continue };
            let mut p = Proto::new(&section, "motor/stepper");
            p.lines.insert("step".into(), step);
            p.lines.insert("dir".into(), dir);
            if let Some((c, pin, _)) = self.pins.of(&section, "enable_pin") {
                p.lines.insert("en".into(), (c, pin));
            }
            if let Some(dr) = z["driver"].as_i64().filter(|n| *n >= 0).map(|n| &d["drivers"][n as usize]) {
                p.driver = Some(
                    match dr["version"].as_i64() {
                        Some(0x20) => "driver/tmc2208",
                        Some(0x40) => "driver/tmc2240",
                        _ => "driver/tmc2209",
                    }
                    .to_string(),
                );
                p.address = dr["addr"].as_i64();
                if let Some(rx) = dpin(&dr["rx"]) {
                    p.lines.insert("uart".into(), rx.clone());
                    if let Some(tx) = dpin(&dr["tx"]).filter(|tx| *tx != rx) {
                        p.lines.insert("uart_tx".into(), tx);
                    }
                }
                if let Some(diag) = dpin(&dr["diag"]) {
                    p.lines.insert("diag".into(), diag);
                }
            }
            p.fields.insert("drives".into(), json!("z"));
            if z["dir_low_is_up"] == true {
                p.fields.insert("set".into(), json!({"sense": -1}));
            }
            z_motors.push(json!({"motor": section, "at": at}));
            self.add(p, &section.clone(), "step_pin");
        }
        if !z_motors.is_empty() {
            self.z_motors = z_motors;
        }
        // ---- a driver no axis names: a further motor, whose driver chip is there and answers
        for dr in d["drivers"].as_array().into_iter().flatten() {
            let Some(rx) = dpin(&dr["rx"]) else { continue };
            // (on a line several drivers share, a driver is told from the others by its address)
            let addr = dr["addr"].as_i64();
            if self.protos.iter().any(|p| p.lines.get("uart") == Some(&rx) && p.address == addr) {
                continue;
            }
            let at_address = |s: &str| {
                let said = self
                    .cfg
                    .get(s)
                    .and_then(|k| k.get("uart_address"))
                    .and_then(|v| v.split('#').next().unwrap_or("").trim().parse::<i64>().ok());
                addr.is_none() || said.unwrap_or(0) == addr.unwrap_or(0)
            };
            let Some((driver_section, _)) = self.pins.section_with(&rx, |s| s.starts_with("tmc") && at_address(s)) else { continue };
            let Some(section) = driver_section.split_whitespace().nth(1).map(str::to_string) else { continue };
            let (Some((c1, step, _)), Some((c2, dir, _))) = (self.pins.of(&section, "step_pin"), self.pins.of(&section, "dir_pin")) else {
                continue;
            };
            let mut p = Proto::new(&section, "motor/stepper");
            p.lines.insert("step".into(), (c1, step));
            p.lines.insert("dir".into(), (c2, dir));
            if let Some((c, pin, _)) = self.pins.of(&section, "enable_pin") {
                p.lines.insert("en".into(), (c, pin));
            }
            p.driver = Some(
                match dr["version"].as_i64() {
                    Some(0x20) => "driver/tmc2208",
                    _ => "driver/tmc2209",
                }
                .to_string(),
            );
            p.address = addr;
            p.lines.insert("uart".into(), rx.clone());
            if let Some(tx) = dpin(&dr["tx"]).filter(|tx| *tx != rx) {
                p.lines.insert("uart_tx".into(), tx);
            }
            if let Some(diag) = dpin(&dr["diag"]) {
                p.lines.insert("diag".into(), diag);
            }
            let joint = if section.starts_with("stepper_z") {
                "z"
            } else if section.starts_with("stepper_y") {
                "y"
            } else if section.starts_with("stepper_x") {
                "x"
            } else {
                "e"
            };
            p.fields.insert("drives".into(), json!(joint));
            self.add(p, &section.clone(), "step_pin");
        }
        // ---- the filament cutter's lever, found by a motor's "stalled" line
        if let Some(pin) = dpin(&d["cutter"]["stalled"]) {
            let c = &d["cutter"];
            let (section, key) = self.pins.section_with(&pin, |s| s.starts_with("motor_control")).unwrap_or_default();
            let mut p = Proto::new("cutter", "filament/cutter-lever");
            p.lines.insert("stalled".into(), pin);
            let mut set = Map::new();
            set.insert("at".into(), num(c["at"].as_f64().unwrap_or(0.0)));
            for k in ["below", "end"] {
                if let Some(v) = c.get(k) {
                    set.insert(k.into(), v.as_f64().map(num).unwrap_or_else(|| v.clone()));
                }
            }
            p.fields.insert("set".into(), Value::Object(set));
            // (where the lever stands is cfg.rs's guess: the bridge says so too)
            p.marks.insert("at".into(), json!(GUESSED));
            self.add(p, &section, &key);
            self.raised.push("cutter");
        }
        // ---- the light barriers at the far end of Z
        let limits = &d["z_limits"];
        for (n, id) in [("0", "z_limit"), ("1", "z_limit1")] {
            let Some(pin) = dpin(&limits[n]) else { continue };
            let (section, key) = self.pins.section_with(&pin, |_| true).unwrap_or_default();
            let mut p = Proto::new(id, "sensor/z-limit");
            p.lines.insert("signal".into(), pin);
            p.fields.insert("at".into(), json!({"joint": "z", "pos": num(limits["at"].as_f64().unwrap_or(0.0))}));
            if limits["high"] == false {
                p.fields.insert("set".into(), json!({"blocked": "low"}));
            }
            p.marks.insert("at".into(), json!(GUESSED));
            self.add(p, &section, &key);
        }
        self.raised.push("z_limits");
        // ---- the heaters with their thermistors
        self.heater("hotend", "hotend", "heater/hotend", "extruder", "head");
        self.heater("bed", "bed_heater", "heater/bed", "heater_bed", "bed");
        self.raised.push("thermistor_tables");
        // ---- further heaters ([heater_generic NAME], a [heater_chamber] with a pin), each with its thermistor - where
        // the library has that thermistor's curve (a heater of another one stays in "not_carried")
        let mut all = true;
        for h in d["heaters"].as_array().into_iter().flatten() {
            let (Some(gate), Some(section)) = (dpin(&h["pin"]), h["section"].as_str()) else { continue };
            let (ty, sure) = self.thermistor(section);
            let chip = h["adc_mcu"].as_u64().unwrap_or(0) as usize;
            let pin = self.families.get(chip).and_then(|f| library::adc_pin(f, h["adc_channel"].as_i64()?)).map(|p| (chip, p));
            let (Some(pin), true) = (pin, sure && library::device(ty).is_some_and(|t| t["netlist"]["points"].is_array())) else {
                all = false;
                continue;
            };
            let chamber = h["role"] == "chamber";
            let id = self.take(h["name"].as_str().unwrap_or("heater"));
            let mut p = Proto::new(&id, "heater/generic");
            p.lines.insert("gate".into(), gate);
            p.active_low = h["heat_low"] == true;
            p.fields.insert("mount".into(), json!({"body": if chamber { "chamber" } else { "frame" }}));
            if chamber {
                p.fields.insert("set".into(), json!({"role": "chamber"}));
            } else {
                p.marks.insert("mount".into(), json!(INFERRED));
            }
            self.add(p, section, "heater_pin");
            let mut t = Proto::new(&self.take(&format!("{id}_temp")), ty);
            t.lines.insert("signal".into(), pin);
            t.fields.insert("senses".into(), json!(id));
            t.pullup = h["sensor"]["pullup"].as_f64().filter(|o| *o != 4700.0);
            self.add(t, section, "sensor_pin");
        }
        if all && d["heaters"].is_array() {
            self.raised.push("heaters");
        }
        // ---- thermistors on no heater
        if let (Some(chip), Some(channel)) = (d["chamber"]["mcu"].as_u64(), d["chamber"]["channel"].as_i64()) {
            if let Some(pin) = self.families.get(chip as usize).and_then(|f| library::adc_pin(f, channel)) {
                let pin = (chip as usize, pin);
                let found = self.pins.section_with(&pin, |s| s.starts_with("temperature_sensor ") || s.starts_with("temperature_fan "));
                let (section, key) = found.unwrap_or_default();
                let mut t = Proto::new("chamber_temp", self.thermistor(&section).0);
                t.lines.insert("signal".into(), pin);
                t.fields.insert("mount".into(), json!({"body": "chamber"}));
                self.flag_thermistor(&mut t, &section);
                self.add(t, &section, &key);
                self.raised.push("chamber");
            }
        }
        for t in d["thermistors"].as_array().into_iter().flatten() {
            let (Some(chip), Some(channel), Some(name)) = (t["mcu"].as_u64(), t["channel"].as_i64(), t["name"].as_str()) else { continue };
            let Some(pin) = self.families.get(chip as usize).and_then(|f| library::adc_pin(f, channel)) else { continue };
            let pin = (chip as usize, pin);
            let (section, key) = self.pins.section_with(&pin, |s| s.split_whitespace().last() == Some(name)).unwrap_or_default();
            let id = self.take(name);
            let mut p = Proto::new(&id, self.thermistor(&section).0);
            p.lines.insert("signal".into(), pin);
            self.flag_thermistor(&mut p, &section);
            self.add(p, &section, &key);
        }
        self.raised.push("thermistors");
        // ---- the touch probe a chip of the printer drives (a CR Touch on the mainboard)
        if let (Some(control), Some(signal)) = (dpin(&d["touch"]["control"]), dpin(&d["touch"]["signal"])) {
            // (a printer of a known model: the maker's CR Touch; any other: a BLTouch, which the section is named after)
            let mut p = Proto::new("bltouch", if self.own { "probe/bltouch" } else { "probe/crtouch-builtin" });
            if self.own {
                p.marks.insert("is".into(), json!(INFERRED));
            }
            p.lines.insert("control".into(), control);
            p.lines.insert("signal".into(), signal);
            p.fields.insert("mount".into(), json!({"body": "head"}));
            self.add(p, "bltouch", "sensor_pin");
            self.raised.push("touch");
        }
        // ---- a probe that is a switch ([probe] pin): nothing says of what make
        if let Some(pin) = dpin(&d["probe"]["pin"]).filter(|_| d["probe"].get("coil").is_none()) {
            let mut p = Proto::new("probe", "probe/switch");
            p.lines.insert("signal".into(), pin);
            p.marks.insert("is".into(), json!(GUESSED));
            if d["probe"]["invert"] == false {
                p.fields.insert("set".into(), json!({"triggered": "high"}));
            }
            // beside the nozzle, where cfg.rs carries that ([probe] x_offset, y_offset with a pressure switch: the SV08's)
            match d["probe_offset"].as_array() {
                Some(at) => {
                    p.fields.insert(
                        "mount".into(),
                        json!({"body": "head", "at": [num(at[0].as_f64().unwrap_or(0.0)), num(at[1].as_f64().unwrap_or(0.0))]}),
                    );
                    self.raised.push("probe_offset");
                }
                None => {
                    p.fields.insert("mount".into(), json!({"body": "head"}));
                }
            }
            self.add(p, "probe", "pin");
            self.raised.push("probe");
        }
        // ---- probes in sections cfg.rs does not read
        // [smart_effector] pin (Duet3D's effector; on a QIDI Plus 4 sensors under the bed): a line that is at its
        // level while the nozzle presses on the bed, wherever on the bed
        if let (Some((c, pin, inverted)), true) = (self.pins.of("smart_effector", "pin"), d["pad"].is_null()) {
            let mut p = Proto::new("smart_effector", "probe/bed-contact");
            p.lines.insert("signal".into(), (c, pin));
            if inverted {
                p.fields.insert("set".into(), json!({"pressed": "low"}));
            }
            let (x, y) = (d["bed_size"][0].as_f64().unwrap_or(0.0) / 2.0, d["bed_size"][1].as_f64().unwrap_or(0.0) / 2.0);
            p.fields.insert("mount".into(), json!({"body": "bed", "at": [num(x), num(y)]}));
            // (the section says a nozzle-contact probe; that it answers over the whole bed from its middle is the type's)
            p.marks.insert("is".into(), json!(INFERRED));
            p.marks.insert("mount".into(), json!(INFERRED));
            self.add(p, "smart_effector", "pin");
            self.direct.push("pad");
        }
        // [qdprobe] pin (QIDI's and Makerbase's module): a second input of the firmware's probe, which a command
        // switches to - on their printers an inductive probe beside the nozzle. It sits where the firmware's probe
        // section says the probe is (x_offset, y_offset: the same probe object measures through either input).
        if let (Some((c, pin, inverted)), true) = (self.pins.of("qdprobe", "pin"), d["probe"].is_null()) {
            let mut p = Proto::new("qdprobe", "probe/inductive");
            p.lines.insert("signal".into(), (c, pin));
            if !inverted {
                p.fields.insert("set".into(), json!({"triggered": "high"}));
            }
            p.marks.insert("is".into(), json!(INFERRED));
            let offsets = ["probe", "bltouch", "smart_effector"].iter().find_map(|s| {
                let s = self.cfg.get(*s)?;
                let get = |k: &str| s.get(k).and_then(|v| number(v)).unwrap_or(0.0);
                (s.contains_key("x_offset") || s.contains_key("y_offset")).then(|| (get("x_offset"), get("y_offset")))
            });
            match offsets.filter(|(x, y)| *x != 0.0 || *y != 0.0) {
                Some((x, y)) => {
                    p.fields.insert("mount".into(), json!({"body": "head", "at": [num(x), num(y)]}));
                    p.marks.insert("mount".into(), json!(FROM_CONFIG));
                }
                None => {
                    p.fields.insert("mount".into(), json!({"body": "head"}));
                }
            }
            self.add(p, "qdprobe", "pin");
            self.direct.extend(["probe", "probe_offset"]);
        }
        // ---- the gauges
        let gauges: Vec<&Value> = d["gauges"].as_array().into_iter().flatten().collect();
        let corners = ["gauge_front_left", "gauge_front_right", "gauge_back_left", "gauge_back_right"];
        for (n, g) in gauges.iter().enumerate() {
            let (x, y) = (g["x"].as_f64().unwrap_or(0.0), g["y"].as_f64().unwrap_or(0.0));
            let on_bed = x != 0.0 || y != 0.0;
            let name = match (on_bed, gauges.len()) {
                (false, 1) => "nozzle_gauge".to_string(),
                (true, 4) => corners[n].to_string(),
                _ => format!("gauge_{}", n + 1),
            };
            let id = self.take(&name);
            let mut p;
            let first;
            if let (Some(clock), Some(data)) = (dpin(&g["clock"]), dpin(&g["data"])) {
                p = Proto::new(&id, if g.get("cs1237").is_some() { "load-cell/cs1237" } else { "load-cell/hx711" });
                first = clock.clone();
                p.lines.insert("clock".into(), clock);
                p.lines.insert("data".into(), data);
            } else if let Some(pin) = g["adc_mcu"]
                .as_u64()
                .and_then(|c| Some((c as usize, library::adc_pin(self.families.get(c as usize)?, g["adc_channel"].as_i64()?)?)))
            {
                p = Proto::new(&id, "load-cell/analog");
                first = pin.clone();
                p.lines.insert("signal".into(), pin);
            } else {
                continue;
            }
            let mut set = Map::new();
            if g["cs1237"] == false {
                set.insert("read_as".into(), json!("hx711"));
            }
            if n == 0 {
                let default =
                    &library::device(&p.is).map(|t| t["netlist"]["params"]["counts_per_mm"]["default"].clone()).unwrap_or_default();
                if !d["gauge_per_mm"].is_null() && &d["gauge_per_mm"] != default {
                    set.insert("counts_per_mm".into(), d["gauge_per_mm"].clone());
                    p.marks.insert("counts_per_mm".into(), json!(GUESSED));
                }
            }
            if !set.is_empty() {
                p.fields.insert("set".into(), Value::Object(set));
            }
            if on_bed {
                p.fields.insert("mount".into(), json!({"body": "bed", "at": [num(x), num(y), 0]}));
                p.marks.insert("mount".into(), json!(GUESSED));
            } else {
                p.fields.insert("mount".into(), json!({"body": "head"}));
            }
            let (section, key) = self.pins.section_with(&first, |_| true).unwrap_or_default();
            self.add(p, &section, &key);
        }
        self.raised.extend(["gauges", "gauge_per_mm"]);
        // ---- filament switches
        for (key, present) in [("held_low", "low"), ("held_high", "high")] {
            for (_, pin) in d[key].as_object().into_iter().flatten() {
                let Some(pin) = dpin(pin) else { continue };
                let (section, k) = self
                    .pins
                    .section_with(&pin, |s| s.starts_with("filament_"))
                    .or_else(|| self.pins.section_with(&pin, |_| true))
                    .unwrap_or_default();
                let id = self.take(section.split_whitespace().last().unwrap_or("filament_sensor"));
                let mut p = Proto::new(&id, "filament/switch");
                if present == "high" {
                    p.fields.insert("set".into(), json!({"present": "high"}));
                }
                // (on the tool head's chip: on the head; on another chip of a printer that has one: on the frame)
                if self.cfg.get(&section).is_some() && (0..self.pins.present.len()).any(|c| self.head_chip(c)) {
                    let body = if self.head_chip(pin.0) { "head" } else { "frame" };
                    p.fields.insert("mount".into(), json!({ "body": body }));
                    p.marks.insert("mount".into(), json!(INFERRED));
                }
                p.lines.insert("signal".into(), pin);
                self.add(p, &section, &k);
            }
            self.raised.push(key);
        }
        // ---- a Hall filament width sensor ([hall_filament_width_sensor] adc1, adc2: two analogue inputs)
        const HALL: &str = "hall_filament_width_sensor";
        if let (Some((c1, adc1, _)), Some((c2, adc2, _))) = (self.pins.of(HALL, "adc1"), self.pins.of(HALL, "adc2")) {
            let mut p = Proto::new(HALL, "filament/hall-width");
            p.lines.insert("adc1".into(), (c1, adc1));
            p.lines.insert("adc2".into(), (c2, adc2));
            // the sensor's calibration points, where the configuration has other ones than Klipper's defaults
            let defaults = library::device("filament/hall-width").map(|t| t["netlist"]["params"].clone()).unwrap_or(Value::Null);
            let mut set = Map::new();
            for key in ["cal_dia1", "raw_dia1", "cal_dia2", "raw_dia2"] {
                // (Klipper reads the keys without regard to capitals: its own name for them is "Cal_dia1")
                let said =
                    self.cfg.get(HALL).and_then(|s| s.iter().find(|(k, _)| k.eq_ignore_ascii_case(key))).and_then(|(_, v)| number(v));
                if let Some(v) = said.filter(|v| Some(*v) != defaults[key]["default"].as_f64()) {
                    set.insert(key.into(), num(v));
                    p.marks.insert(key.into(), json!(FROM_CONFIG));
                    // (its own line of printer.cfg, as written there, for the review)
                    let written = self.cfg.get(HALL).and_then(|s| s.keys().find(|k| k.eq_ignore_ascii_case(key))).cloned();
                    if let Some(at) = written.and_then(|k| self.lines.of(HALL, &k)) {
                        self.from.insert(format!("parts.{HALL}.{key}"), json!(at));
                    }
                }
            }
            // (what an empty sensor reads: nothing says)
            set.insert("empty".into(), json!(0));
            p.marks.insert("empty".into(), json!(GUESSED));
            p.fields.insert("set".into(), Value::Object(set));
            // on another chip than the one that steps X: on the tool head, as far as a configuration tells
            if dpin(&d["axes"][0]["step"]).is_some_and(|(c, _)| c != c1) {
                p.fields.insert("mount".into(), json!({"body": "head"}));
                p.marks.insert("mount".into(), json!(INFERRED));
            }
            self.add(p, HALL, "adc1");
            self.direct.push("analog");
        }
        // ---- the switch at the filament cutter
        if let Some(pin) = dpin(&d["cut_switch"]) {
            let (section, k) = self.pins.section_with(&pin, |_| true).unwrap_or_default();
            let mut p = Proto::new("cut_switch", "filament/cutter-switch");
            p.lines.insert("signal".into(), pin);
            if d["cut_switch_high"] == true {
                p.fields.insert("set".into(), json!({"rest": "high"}));
            }
            self.add(p, &section, &k);
            self.raised.extend(["cut_switch", "cut_switch_high"]);
        }
        // ---- fans with a speed signal
        for f in d["fans"].as_array().into_iter().flatten() {
            let Some(tach) = dpin(&f["tach"]) else { continue };
            let gate = dpin(&f["drive0"]);
            let fan_section = |s: &str| {
                ["fan", "heater_fan", "fan_generic", "controller_fan", "temperature_fan", "output_pin"]
                    .contains(&s.split_whitespace().next().unwrap_or(""))
            };
            let (section, key) = gate.as_ref().and_then(|g| self.pins.section_with(g, fan_section)).unwrap_or_default();
            let name = if section.is_empty() { "fan".to_string() } else { section.split_whitespace().last().unwrap_or("fan").to_string() };
            let id = self.take(&name);
            let mut p = Proto::new(&id, if gate.is_some() { "fan/fan-tach" } else { "fan/tach-signal" });
            if let Some(gate) = gate {
                p.lines.insert("gate".into(), gate);
            }
            p.lines.insert("tach".into(), tach);
            p.active_low = f["drive_low"] == true;
            if let Some(ppr) = f["ppr"].as_f64() {
                p.fields.insert("set".into(), json!({"ppr": num(ppr)}));
            }
            // which fan a speed signal belongs to is cfg.rs's rule (or the model's hint), not the configuration's word
            p.marks.insert("on".into(), json!(INFERRED));
            self.add(p, &section, &key);
        }
        self.raised.push("fans");
        // ---- fans without one: the configuration's fan sections, and outputs that are fans by their names
        let taken: Vec<(usize, String)> = self.protos.iter().flat_map(|p| p.lines.values().cloned()).collect();
        for (section, keys) in self.cfg {
            let kind = section.split_whitespace().next().unwrap_or("");
            let name = section.split_whitespace().nth(1).unwrap_or(kind);
            let by_name =
                kind == "output_pin" && name.to_ascii_lowercase().contains("fan") && !name.to_ascii_lowercase().starts_with("en_");
            // ([chamber_fan NAME]: QIDI's module, the fan of a chamber heater - Klipper's fan with a heater's name)
            if !(["fan", "heater_fan", "fan_generic", "controller_fan", "temperature_fan", "chamber_fan"].contains(&kind) || by_name) {
                continue;
            }
            // ("multi_pin: NAME": each pin of [multi_pin NAME] is a fan)
            let several: Vec<String> = match keys.get("pin").and_then(|v| v.trim().strip_prefix("multi_pin:")) {
                Some(m) => self
                    .cfg
                    .get(&format!("multi_pin {}", m.trim()))
                    .and_then(|m| m.get("pins"))
                    .map(|l| l.split(',').map(|x| x.trim().to_string()).filter(|x| !x.is_empty()).collect())
                    .unwrap_or_default(),
                None => keys.get("pin").cloned().into_iter().collect(),
            };
            // a fan the firmware runs by the chamber's temperature moves the chamber's air: in the chamber
            let chamber_in = (d["chamber"]["mcu"].as_u64(), d["chamber"]["channel"].as_i64());
            let reads_chamber = keys.get("sensor_pin").and_then(|v| self.pins.parse(v)).is_some_and(|(c, pin, _)| {
                (Some(c as u64), self.families.get(c).and_then(|f| library::adc_channel(f, &pin))) == chamber_in
            });
            let in_chamber =
                kind == "temperature_fan" && (name.to_ascii_lowercase().contains("chamber") || reads_chamber) || kind == "chamber_fan";
            // the fan's own speed signal (tachometer_pin), where cfg.rs made no speed signal of it above
            let tach =
                keys.get("tachometer_pin").and_then(|v| self.pins.parse(v)).map(|(c, pin, _)| (c, pin)).filter(|t| !taken.contains(t));
            for one in &several {
                let Some((c, pin, inverted)) = self.pins.parse(one) else { continue };
                if taken.contains(&(c, pin.clone())) {
                    continue;
                }
                let id = self.take(if kind == "fan" { "part_fan" } else { name });
                let with_tach = tach.clone().filter(|_| several.len() == 1);
                let mut p = Proto::new(&id, if with_tach.is_some() { "fan/fan-tach" } else { "fan/fan" });
                p.lines.insert("gate".into(), (c, pin.clone()));
                if let Some(tach) = with_tach {
                    p.lines.insert("tach".into(), tach);
                    let ppr = keys.get("tachometer_ppr").and_then(|v| number(v)).unwrap_or(2.0);
                    // (the section names the fan and its signal together: nothing to pair by a rule)
                    p.fields.insert("set".into(), json!({"ppr": num(ppr), "paired": "configured"}));
                    if !self.direct.contains(&"fans") {
                        self.direct.push("fans");
                    }
                }
                // (the part's fan and the hot end's are on the head; so is what a tool head's own chip switches)
                let body = if ["fan", "heater_fan"].contains(&kind) || self.head_chip(c) { "head" } else { "frame" };
                p.active_low = inverted;
                p.fields.insert("mount".into(), json!({"body": body}));
                p.marks.insert("mount".into(), json!(INFERRED));
                if by_name {
                    p.marks.insert("is".into(), json!(INFERRED));
                }
                if in_chamber {
                    p.fields.insert("mount".into(), json!({"body": "chamber"}));
                }
                self.add(p, section, "pin");
            }
        }
        // ---- a filament selector on the tool head ([filament_selector_opt]): its motor's two lines, three light barriers
        if let Some(sel) = d["selector"].as_object() {
            let mut p = Proto::new("selector", "filament/i8-selector");
            for k in ["motor1", "motor2", "photo0", "photo1", "photo2"] {
                if let Some(pin) = dpin(&sel[k]) {
                    p.lines.insert(k.into(), pin);
                }
            }
            let t = self.cfg.get("filament_selector_opt");
            let codes: Vec<u64> = t
                .and_then(|t| t.get("position_encodings"))
                .map(|v| v.split(',').filter_map(|x| x.trim().parse().ok()).collect())
                .unwrap_or_default();
            let lit = t.and_then(|t| t.get("photo_active_state")).and_then(|v| v.trim().parse::<f64>().ok()).unwrap_or(0.0) != 0.0;
            p.fields.insert("set".into(), json!({"codes": codes, "lit": if lit { "high" } else { "low" }}));
            if p.lines.len() == 5 {
                self.add(p, "filament_selector_opt", "motor_pin1");
                self.raised.push("selector");
            }
        }
        // ---- a screen the chip draws itself, with its knob ([display] of a type the library has)
        if let Some(ty) = d["lcd"]["type"].as_str().filter(|t| library::device(&format!("display/{t}")).is_some()) {
            let mut p = Proto::new("lcd", &format!("display/{ty}"));
            for k in ["cs", "a0", "rst", "clk", "mosi", "encoder_a", "encoder_b", "click"] {
                if let Some(pin) = dpin(&d["lcd"][k]) {
                    p.lines.insert(k.into(), pin);
                }
            }
            if d["lcd"]["click_low"] == false {
                p.fields.insert("set".into(), json!({"click": "high"}));
            }
            self.add(p, "display", "cs_pin");
            self.raised.push("lcd");
        }
        // ---- the switch the nozzle presses to find its height ([probe_pressure]), where the bed's edge has one
        if let Some(pin) = dpin(&d["pad"]["pin"]) {
            let pad = &d["pad"];
            let mut p = Proto::new("pad", "probe/sv08-pad");
            p.lines.insert("signal".into(), pin);
            p.fields.insert(
                "mount".into(),
                json!({"body": "frame", "at": [num(pad["x"].as_f64().unwrap_or(0.0)), num(pad["y"].as_f64().unwrap_or(0.0))]}),
            );
            let defaults = &library::device("probe/sv08-pad").map(|t| t["netlist"]["params"].clone()).unwrap_or(Value::Null);
            let mut set = Map::new();
            if pad["low"] == false {
                set.insert("pressed".into(), json!("high"));
            }
            for (key, param) in [("z", "top"), ("reach", "reach")] {
                if let Some(v) = pad[key].as_f64().filter(|v| Some(*v) != defaults[param]["default"].as_f64()) {
                    set.insert(param.into(), num(v));
                }
            }
            if !set.is_empty() {
                p.fields.insert("set".into(), Value::Object(set));
            }
            p.marks.insert("mount".into(), json!(FROM_CONFIG));
            self.add(p, "probe_pressure", "pin");
            self.raised.push("pad");
        }
        // ---- accelerometers
        let axes_map = |map: &Value| -> Option<String> {
            let mut words = [String::new(), String::new(), String::new()];
            for (chip_axis, name) in ["x", "y", "z"].iter().enumerate() {
                let n = map[chip_axis].as_i64()?;
                let slot = words.get_mut((n.unsigned_abs() as usize).checked_sub(1)?)?;
                *slot = format!("{}{name}", if n < 0 { "-" } else { "" });
            }
            Some(words.join(","))
        };
        if let Some(cs) = dpin(&d["accel"]["cs"]) {
            let a = &d["accel"];
            let (section, key) = self.pins.section_with(&cs, |_| true).unwrap_or_default();
            let mut p = Proto::new("accel", "accel/adxl345");
            p.lines.insert("cs".into(), cs);
            for s in ["clk", "mosi", "miso"] {
                if let Some(pin) = dpin(&a[s]) {
                    p.lines.insert(s.into(), pin);
                }
            }
            p.fields.insert("mount".into(), json!({"body": "head"}));
            if let Some(map) = axes_map(&a["map"]).filter(|m| m != "x,y,z") {
                p.fields.insert("set".into(), json!({"axes_map": map}));
            }
            self.add(p, &section, &key);
            self.raised.push("accel");
        }
        let mut all = true;
        for a in d["accels"].as_array().into_iter().flatten() {
            // (one on the printer's own computer is the host board's: host_accels(), from the configuration)
            if a["cs"].as_str().is_some_and(|c| c.starts_with("host:")) {
                continue;
            }
            let (Some(cs), Some(kind)) = (dpin(&a["cs"]), a["type"].as_str()) else {
                all = false;
                continue;
            };
            let soft = !a["clk"].is_null();
            let is = match (kind, soft) {
                ("lis2dw", true) => "accel/lis2dw-soft",
                ("lis2dw", false) => "accel/lis2dw",
                ("lsm6dso", true) => "accel/lsm6dso",
                ("adxl345", false) => "accel/adxl345-spi",
                _ => {
                    all = false;
                    continue;
                }
            };
            let (section, key) = self.pins.section_with(&cs, |_| true).unwrap_or_default();
            let id = self.take(if section.is_empty() { "accel" } else { &section });
            let mut p = Proto::new(&id, is);
            p.lines.insert("cs".into(), cs);
            for s in ["clk", "mosi", "miso"] {
                if let Some(pin) = dpin(&a[s]) {
                    p.lines.insert(s.into(), pin);
                }
            }
            p.bus = a.get("bus").cloned();
            let feels = a["feels"].as_str().unwrap_or("xy");
            p.fields.insert("mount".into(), json!({"body": if feels == "y" { "bed" } else { "head" }}));
            let mut set = Map::new();
            if let Some(map) = axes_map(&a["map"]).filter(|m| m != "x,y,z") {
                set.insert("axes_map".into(), json!(map));
            }
            if feels != "xy" {
                set.insert("feels".into(), json!(feels));
                p.marks.insert("feels".into(), json!(INFERRED));
            }
            if a["hz"].is_array() {
                set.insert("resonance_hz".into(), a["hz"].clone());
                p.marks.insert("resonance_hz".into(), json!(GUESSED));
            }
            if !set.is_empty() {
                p.fields.insert("set".into(), Value::Object(set));
            }
            self.add(p, &section, &key);
        }
        if all {
            self.raised.push("accels");
        }
        if let Some(cs) = dpin(&d["accel_spi"]["cs"]) {
            let a = &d["accel_spi"];
            let (section, key) = self.pins.section_with(&cs, |_| true).unwrap_or_default();
            let id = self.take(if section.is_empty() { "accel" } else { &section });
            let mut p = Proto::new(&id, "accel/adxl345-spi");
            p.lines.insert("cs".into(), cs);
            p.fields.insert("mount".into(), json!({"body": "head"}));
            let mut set = Map::new();
            if let Some(bus) = a["bus"].as_str().filter(|b| !b.is_empty()) {
                set.insert("spi_bus".into(), json!(bus));
            }
            if let Some(map) = a["axes_map"].as_str().filter(|m| *m != "x,y,z") {
                set.insert("axes_map".into(), json!(map));
            }
            if !set.is_empty() {
                p.fields.insert("set".into(), Value::Object(set));
            }
            self.add(p, &section, &key);
            self.raised.push("accel_spi");
        }
        // ---- plain lights on pins of their own, a group of them one entry (the model names them: cfg.rs Hints::lamps)
        for l in d["leds"].as_array().into_iter().flatten() {
            let group = l["name"].as_str().unwrap_or("light");
            for lamp in l["lamps"].as_array().into_iter().flatten() {
                let Some(pin) = dpin(&lamp["pin"]) else { continue };
                // (its section: the [output_pin] on that pin - of that chip, as far as the prefix tells)
                let Some((section, _)) = self.cfg.iter().find(|(n, s)| {
                    n.starts_with("output_pin ")
                        && s.get("pin").is_some_and(|p| {
                            let p = p.trim().trim_start_matches(['!', '^', '~']);
                            let (chip, name) = p.split_once(':').map(|(c, n)| (Some(c.trim()), n.trim())).unwrap_or((None, p));
                            name == pin.1 && chip.is_none_or(|c| c == "mcu") == (pin.0 == 0)
                        })
                }) else {
                    continue;
                };
                let section = section.clone();
                let id = self.take(section.split_whitespace().nth(1).unwrap_or("light"));
                let mut p = Proto::new(&id, "led/lamp");
                p.lines.insert("gate".into(), pin);
                let mut set = Map::new();
                if lamp["color"].as_str().is_some_and(|c| c != "ffffff") {
                    set.insert("color".into(), lamp["color"].clone());
                }
                set.insert("group".into(), json!(group));
                p.fields.insert("set".into(), Value::Object(set));
                self.add(p, &section, "pin");
            }
        }
        // ---- light strips
        for l in d["leds"].as_array().into_iter().flatten() {
            let (Some(pin), Some(name)) = (dpin(&l["pin"]), l["name"].as_str()) else { continue };
            let section = format!("neopixel {name}");
            let id = self.take(name);
            let mut p = Proto::new(&id, "led/ws2812");
            p.lines.insert("signal".into(), pin);
            let mut set = Map::new();
            if l["count"].as_i64().is_some_and(|c| c != 1) {
                set.insert("count".into(), l["count"].clone());
            }
            if l["order"].as_str().is_some_and(|o| o != "GRB") {
                set.insert("order".into(), l["order"].clone());
            }
            if !set.is_empty() {
                p.fields.insert("set".into(), Value::Object(set));
            }
            self.add(p, &section, "pin");
        }
        self.raised.push("leds");
        // ---- the buzzer
        if let Some(pin) = dpin(&d["buzzer"]["pin"]) {
            let (section, key) = self.pins.section_with(&pin, |s| !s.starts_with("display")).unwrap_or_default();
            let mut p = Proto::new("buzzer", "sound/buzzer");
            p.lines.insert("signal".into(), pin);
            if d["buzzer"]["pwm"] == true {
                p.fields.insert("set".into(), json!({"pwm": true}));
            }
            self.add(p, &section, &key);
            self.raised.push("buzzer");
        }
    }
}

/// What a key of cfg.rs's description is, in plain words (for "not_carried").
fn plain(key: &str) -> &'static str {
    match key {
        "probe" | "probe_offset" => "the probe",
        "hotends" => "the further hot ends",
        "heaters" | "chamber_fans" => "further heaters (a chamber heater) and their fans",
        "docks" | "changer" => "the tool changer",
        "doors" => "the door and lid switches",
        "c5_sense" => "the mainboard's fan and odd analogue inputs",
        "fixture" => "the leveling cup",
        "cutter" => "the filament cutter's lever",
        "z_limits" => "the Z limit switches",
        "selector" => "the filament selector",
        "core" | "absent" => "a chip that is the SoC's own core, or one left out",
        "wiper" => "the nozzle wiper",
        "i2c" => "an I2C port expander",
        "x_stop" => "the X stop of the frame",
        "eddy" => "the eddy-current probe",
        "lcd" => "the screen with its knob",
        "z_motors" | "gantry_points" => "the further Z motors of the gantry",
        "pad" => "the pad the nozzle is measured on",
        "z_stall_at" => "where the frame stops the bed",
        "coils" => "the coils around the nozzles",
        "mains" => "the mains watch",
        "feeders" => "the feeders' wheels",
        "analog" => "the docks' and heads' analogue sensors",
        "wire" => "the line between two chips that the probing test uses",
        "frame_give" | "travel" | "sensorless" => "how an axis without an end switch meets the frame",
        "axes" | "drivers" => "a motor, its driver or its end switch",
        "hotend" | "bed" | "thermistor_tables" => "a heater or its thermistor",
        "fans" => "a fan with a speed signal",
        "gauges" | "gauge_per_mm" => "the gauges",
        "accel" | "accels" | "accel_spi" => "an accelerometer",
        "mcus" => "the chips",
        _ => "",
    }
}

/// Two descriptions' values, equal as the simulator reads them: numbers to a part in 10^12 (cfg.rs and the
/// bridge reach a figure by different arithmetic: a gear ratio times, a division).
fn same(a: &Value, b: &Value) -> bool {
    match (a, b) {
        (Value::Number(x), Value::Number(y)) => {
            let (x, y) = (x.as_f64().unwrap_or(0.0), y.as_f64().unwrap_or(0.0));
            x == y || (x - y).abs() <= 1e-12 * x.abs().max(y.abs())
        }
        (Value::Array(x), Value::Array(y)) => x.len() == y.len() && x.iter().zip(y).all(|(a, b)| same(a, b)),
        (Value::Object(x), Value::Object(y)) => x.len() == y.len() && x.iter().all(|(k, v)| y.get(k).is_some_and(|w| same(v, w))),
        _ => a == b,
    }
}

/// The keys in which two descriptions differ (the chips compared by name, family and line only: their firmware
/// files are the start's to find). `name` and `guesses` are not hardware.
pub fn differences(a: &Value, b: &Value) -> Vec<String> {
    let mut keys: Vec<String> = a.as_object().into_iter().flatten().map(|(k, _)| k.clone()).collect();
    keys.extend(b.as_object().into_iter().flatten().map(|(k, _)| k.clone()).filter(|k| a.get(k).is_none()));
    // (what a chip's entry says of its firmware is the start's to find, with the firmware folder)
    let chips = |d: &Value| -> Vec<Value> {
        d["mcus"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|m| {
                let mut m = m.as_object().cloned().unwrap_or_default();
                m.retain(|k, _| !["firmware", "stand_in", "cfg_name", "board", "uid", "simulated_only"].contains(&k.as_str()));
                Value::Object(m)
            })
            .collect()
    };
    keys.into_iter()
        // (a probe fitted as an attached one is - `probes::FITTED` - is the file's alone: cfg.rs has no reading of it)
        .filter(|k| !["name", "guesses", "absent", crate::probes::FITTED].contains(&k.as_str()))
        .filter(|k| {
            let (x, y) = (a.get(k).unwrap_or(&Value::Null), b.get(k).unwrap_or(&Value::Null));
            // (a key that is not there and one that says nothing are the same machine)
            let empty = |v: &Value| v.is_null() || v.as_array().is_some_and(Vec::is_empty) || v.as_object().is_some_and(Map::is_empty);
            if k == "mcus" {
                chips(a) != chips(b)
            } else {
                !(same(x, y) || empty(x) && empty(y))
            }
        })
        .collect()
}

/// Where two values first differ, in a line: "axes[2].driver: 5 against 2" (`ours` second).
pub fn first_difference(path: &str, theirs: &Value, ours: &Value) -> Option<String> {
    if same(theirs, ours) {
        return None;
    }
    match (theirs, ours) {
        (Value::Array(x), Value::Array(y)) if x.len() == y.len() => {
            x.iter().zip(y).enumerate().find_map(|(n, (a, b))| first_difference(&format!("{path}[{n}]"), a, b))
        }
        (Value::Array(x), Value::Array(y)) => Some(format!("{path}: {} item(s) against {}", x.len(), y.len())),
        (Value::Object(x), Value::Object(y)) => {
            let mut keys: Vec<&String> = x.keys().collect();
            keys.extend(y.keys().filter(|k| !x.contains_key(*k)));
            keys.into_iter()
                .find_map(|k| first_difference(&format!("{path}.{k}"), x.get(k).unwrap_or(&Value::Null), y.get(k).unwrap_or(&Value::Null)))
        }
        _ => {
            let short = |v: &Value| {
                let t = super::jsonc::compact(v);
                if t.len() > 60 {
                    format!("{}...", t.chars().take(57).collect::<String>())
                } else {
                    t
                }
            };
            Some(format!("{path}: {} against {}", short(theirs), short(ours)))
        }
    }
}

// ---------------------------------------------------------------------------------------------
// the draft

/// The [adxl345] sections on Klipper's process on the printer's own computer, each a part in the host board's
/// SPI connector that has the computer's pins behind it (`host_pins`; the bridge makes it "host:gpioN"); what
/// fits nowhere: (section, why).
fn host_accels(
    cfg: &cfg::Config,
    host_board: &str,
    lines: &Lines,
    parts: &mut Map<String, Value>,
    came_from: &mut Map<String, Value>,
    said: &mut Vec<String>,
) -> Vec<(String, String)> {
    let host_chips: Vec<&str> = cfg
        .iter()
        .filter(|(_, k)| k.get("serial").is_some_and(|v| v.contains("klipper_host_mcu")))
        .filter_map(|(s, _)| s.strip_prefix("mcu ").map(str::trim))
        .collect();
    let tester = cfg.get("resonance_tester");
    let chip_for = |axis: &str| -> Option<String> {
        let t = tester?;
        t.get(&format!("accel_chip_{axis}")).or(t.get("accel_chip")).map(|v| v.split_whitespace().collect::<Vec<_>>().join(" "))
    };
    let (chip_x, chip_y) = (chip_for("x"), chip_for("y"));
    let mut unread = Vec::new();
    for (section, keys) in cfg {
        if section.split_whitespace().next() != Some("adxl345") {
            continue;
        }
        let cs = keys.get("cs_pin").map(|v| v.trim().trim_start_matches(['!', '^', '~']).trim()).unwrap_or("");
        let Some((chip, _)) = cs.split_once(':') else { continue };
        if !host_chips.contains(&chip.trim()) {
            continue;
        }
        if keys.contains_key("spi_software_sclk_pin") {
            unread.push((section.clone(), "an accelerometer on the computer's own pins, on a software SPI bus: not simulated".to_string()));
            continue;
        }
        let bus = keys.get("spi_bus").map(|b| b.trim().to_string()).unwrap_or_else(|| "spidev0.0".to_string());
        let socket = library::board(host_board).and_then(|b| b["connectors"].as_object().cloned()).and_then(|c| {
            c.iter()
                .find(|(_, c)| c["type"] == "spi" && c["bus"].as_str() == Some(bus.as_str()) && c["host_pins"]["cs"].is_string())
                .map(|(name, _)| name.clone())
        });
        let Some(socket) = socket else {
            unread.push((
                section.clone(),
                format!("an accelerometer on the computer's {bus}: the library's {host_board} has no SPI connector of that bus"),
            ));
            continue;
        };
        let mut id = id_of(section);
        while parts.contains_key(&id) {
            id.push('_');
        }
        let (for_x, for_y) = (chip_x.as_deref() == Some(section.as_str()), chip_y.as_deref() == Some(section.as_str()));
        let feels = match (for_x, for_y) {
            (true, false) if chip_y.is_some() => "x",
            (false, true) if chip_x.is_some() => "y",
            _ => "xy",
        };
        let mut part = json!({"is": "accel/adxl345-spi", "on": format!("host.{socket}"), "mount": {"body": if feels == "y" { "bed" } else { "head" }}});
        if id != *section {
            part["cfg"] = json!(section);
        }
        let mut set = Map::new();
        if keys.contains_key("spi_bus") {
            set.insert("spi_bus".into(), json!(bus));
        }
        if let Some(map) = keys.get("axes_map").map(|m| m.split(',').map(str::trim).collect::<Vec<_>>().join(",")).filter(|m| m != "x,y,z")
        {
            set.insert("axes_map".into(), json!(map));
        }
        if feels != "xy" {
            set.insert("feels".into(), json!(feels));
            part["marks"] = json!({"feels": INFERRED});
        }
        if !set.is_empty() {
            part["set"] = Value::Object(set);
        }
        if let Some(at) = lines.of(section, "cs_pin") {
            came_from.insert(format!("parts.{id}"), json!(at));
        }
        said.push(format!(
            "[{section}] on the computer's own Klipper process ([mcu {chip}]): an ADXL345 on its {bus}, the part \"{id}\" in host.{socket}"
        ));
        parts.insert(id, part);
    }
    unread
}

/// The draft machine of a printer.cfg.
pub fn draft(path: &Path, o: &Options) -> Result<Draft> {
    if !path.is_file() {
        bail!("{}: no such file", path.display());
    }
    let cfg = cfg::read(path);
    let lines = Lines::read(path);
    let file_name = path.file_name().unwrap_or_default().to_string_lossy().to_string();
    // an eddy-current probe that is a Klipper chip of its own on USB (a BTT Eddy: an RP2040 with the LDC1612 on its
    // own I2C): its section and its chip. The chip is the probe's, not a board's: the part probe/btt-eddy stands for both.
    let eddy: Option<(String, String)> = cfg.iter().find_map(|(section, keys)| {
        let chip = keys.get("i2c_mcu")?.trim().to_string();
        let serial = cfg.get(&format!("mcu {chip}"))?.get("serial")?;
        (section.split_whitespace().next() == Some("probe_eddy_current")
            && keys.get("sensor_type").map(|v| v.trim()) == Some("ldc1612")
            && serial.contains("rp2040"))
        .then(|| (section.clone(), chip))
    });
    let eddy_chip = eddy.as_ref().map(|(_, c)| c.as_str());
    let names: Vec<String> = cfg
        .keys()
        .filter(|s| (*s == "mcu" || s.starts_with("mcu ")) && *s != "mcu rpi")
        .map(|s| match s[3..].trim() {
            "" => "mcu".to_string(),
            n => n.to_string(),
        })
        .filter(|n| Some(n.as_str()) != eddy_chip)
        .collect();
    if names.is_empty() {
        bail!("{} names no controller chip (it has no [mcu] section)", path.display());
    }
    for k in o.chip.keys().chain(o.firmware.keys()).chain(o.board.keys().filter(|k| *k != "host")) {
        if !names.contains(k) {
            bail!("\"{k}\" is not a chip of this printer.cfg (its chips are {})", names.join(", "));
        }
    }
    for (k, part) in &o.board {
        let Some(def) = library::board(part) else {
            bail!("board.{k}={part}: no such board in the parts library (`scribbler parts boards` lists them)");
        };
        if k == "host" && !def["host"].is_object() {
            bail!("board.host={part}: that is a controller board, not a printer's own computer");
        }
        if k != "host" && !boards::has_host_line(def) {
            bail!("board.{k}={part}: the library's {part} has no connectors yet (not even its line to the host), so a hardware file cannot use it");
        }
    }
    let mut undecided: Vec<Value> = Vec::new();
    let mut said: Vec<String> = Vec::new();
    let mut chips_said: Vec<Value> = Vec::new();

    // ---- 1. cfg.rs's description, with a family for every chip that can be told one
    let mut hints = o.model.as_ref().map(Hints::of_model).unwrap_or_default();
    hints.elsewhere.extend(eddy_chip.map(str::to_string));
    let mut found: Vec<Family> = Vec::new();
    // (a folder of this call's own: two imports of one program in one second must not share it)
    static CALLS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let tmp = std::env::temp_dir().join(format!(
        "scribbler-import-{}-{}-{}",
        std::process::id(),
        crate::machine::now() as u64,
        CALLS.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
    ));
    let fw: Option<PathBuf> = match &o.fw {
        Some(fw) => Some(fw.clone()),
        None => {
            std::fs::create_dir_all(&tmp)?;
            for name in &names {
                let f = family_of(name, &cfg, &lines, o, &file_name)?;
                if let Some(family) = f.family.as_ref() {
                    let file = format!("{name}.bin");
                    match o.firmware.get(name) {
                        Some(given) => {
                            std::fs::copy(given, tmp.join(&file))?;
                        }
                        None => std::fs::write(tmp.join(&file), stand_in(&format!("{family}xx")))?,
                    }
                    // (cfg.rs tells an STM32F446 and an STM32G0B1 by the dictionary; every other family it is told here)
                    if cfg::generic_family(&format!("{family}xx")).is_none() {
                        hints.chips.insert(name.clone(), (file, family.clone(), None));
                    }
                }
                found.push(f);
            }
            Some(tmp.clone())
        }
    };
    let none_known = o.fw.is_none() && found.iter().all(|f| f.family.is_none());
    let described = if none_known {
        Err(anyhow::anyhow!("none of its chips could be identified"))
    } else {
        cfg::describe_with(path, fw.as_deref(), &hints)
    };
    let _ = std::fs::remove_dir_all(&tmp);
    let whole = described.is_ok();
    let (d, cfg_guesses) = match described {
        Ok((d, g)) => (d, g),
        Err(e) => {
            undecided.push(json!({"at": "", "what": format!("printer.cfg could not be read as a machine ({e}): the draft has the mechanics only, and no parts")}));
            (json!({"mcus": [], "absent": names}), Vec::new())
        }
    };
    let absent: Vec<String> = d["absent"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|n| n.as_str().map(str::to_string))
        .filter(|n| Some(n.as_str()) != eddy_chip)
        .collect();
    let present: Vec<String> = names.iter().filter(|n| !absent.contains(n)).cloned().collect();
    let families: Vec<String> =
        d["mcus"].as_array().into_iter().flatten().map(|m| m["family"].as_str().unwrap_or("").to_string()).collect();
    let pins = Pins { cfg: &cfg, present: present.clone() };

    // ---- 2. the parts, on raw pins
    let mut r = Raise {
        d: &d,
        cfg: &cfg,
        pins: &pins,
        lines: &lines,
        families: families.clone(),
        protos: Vec::new(),
        raised: Vec::new(),
        direct: Vec::new(),
        from: Map::new(),
        z_motors: Vec::new(),
        own: o.model.as_ref().is_none_or(crate::generic::is_generic),
        behind: o.model.as_ref().and_then(crate::board::Board::of_model).map(|b| b.behind_files()).unwrap_or_default(),
        lacked: Vec::new(),
    };
    r.run();
    let Raise { mut protos, from: mut came_from, z_motors, raised, direct, lacked, .. } = r;
    for (section, name, id, is) in lacked {
        undecided.push(json!({"at": lines.of(&section, "sensor_type").unwrap_or_default(),
                              "what": format!("[{section}] sensor_type \"{name}\": the library has no part of this type, so {id} is a {is} for now and its temperatures may read wrong. Set its type by hand, or confirm to keep it")}));
    }

    // ---- 3. the boards
    let model_id = o.model.as_ref().and_then(|m| m["id"].as_str()).unwrap_or("").to_string();
    let mut board_ids: Vec<String> = Vec::new();
    let mut machine_boards = Map::new();
    let mut fits: Vec<boards::Fit> = Vec::new();
    // the chips that Klipper reaches over a CAN bus
    let mut on_can: Vec<bool> = Vec::new();
    for (i, name) in present.iter().enumerate() {
        let short = d["mcus"][i]["name"].as_str().unwrap_or(name).to_string();
        let family = &families[i];
        let mut id = if name == "mcu" { "main".to_string() } else { id_of(&short) };
        while board_ids.contains(&id) || id == "host" {
            id.push('_');
        }
        let fit = boards::choose(i, family, &protos, o.board.get(name).map(String::as_str), &model_id, &short);
        let how = found.iter().find(|f| &f.name == name);
        let by = match (how, &o.fw) {
            (Some(f), _) => f.by.clone(),
            (None, _) => "its firmware in the folder given".to_string(),
        };
        let mut entry = json!({"chip": name, "family": family, "family_by": by, "board": fit.board, "fit": fit.said});
        if let Some(r) = &fit.runner_up {
            entry["runner_up"] = json!(r);
        }
        chips_said.push(entry);
        said.push(format!(
            "chip {name}: {} ({by}); board {} - {}{}",
            family,
            fit.board,
            fit.said,
            fit.runner_up.as_ref().map(|r| format!("; next best: {r}")).unwrap_or_default()
        ));
        if how.is_some_and(|f| f.inferred) {
            undecided.push(json!({"at": format!("boards.{id}"), "what": format!("chip \"{name}\" is taken to be a {family} by {by}: say chip.{name}=FAMILY, or give its firmware (fw.{name}=klipper.bin), to be sure")}));
        }
        if unknown::is_chip_board(&fit.board) {
            undecided.push(json!({"at": format!("boards.{id}"), "what": format!("chip \"{name}\": {}{}: it is on a board that is only a chip, its parts on raw pins (board.{name}=BOARD if the library has its board)", fit.said, fit.runner_up.as_ref().map(|r| format!("; the nearest is {r}")).unwrap_or_default())}));
        } else if !fit.certain {
            undecided.push(json!({"at": format!("boards.{id}"), "what": format!("chip \"{name}\": the board {} was chosen by how its connectors fit the configuration's pins ({}): check that it is this printer's board", fit.board, fit.said)}));
        }
        let mut b = json!({"is": fit.board});
        let def = library::board(&fit.board);
        let def_chip = fit.chip.clone();
        let mut chip = Map::new();
        if def_chip != short {
            chip.insert("name".into(), json!(short));
        }
        if def.is_some_and(|d| d["chips"].as_array().into_iter().flatten().any(|c| c["id"] == json!(def_chip) && !c["firmware"].is_null()))
        {
            chip.insert("firmware".into(), json!("stock"));
        }
        // how Klipper tells the chip: its number on USB, its canbus_uuid on CAN (`identity`)
        let section = if name == "mcu" { "mcu".to_string() } else { format!("mcu {name}") };
        let uuid = cfg
            .get(&section)
            .and_then(|s| s.get("canbus_uuid"))
            .map(|u| u.trim().to_ascii_lowercase())
            .filter(|u| u.len() == 12 && u.chars().all(|c| c.is_ascii_hexdigit()));
        if let Some(uuid) = &uuid {
            chip.insert("canbus_uuid".into(), json!(uuid));
        } else if let Some(uid) = d["mcus"][i]["uid"].as_str() {
            chip.insert("uid".into(), json!(uid));
        }
        on_can.push(uuid.is_some());
        if !chip.is_empty() {
            b["chips"] = json!({ def_chip: chip });
        }
        machine_boards.insert(id.clone(), b);
        if let Some(at) = lines.of(&if name == "mcu" { "mcu".to_string() } else { format!("mcu {name}") }, "") {
            came_from.insert(format!("boards.{id}"), json!(at));
        }
        board_ids.push(id);
        fits.push(fit);
    }
    // the chips that are not in the draft
    for name in &absent {
        // (the SoC's own core is a chip of the host board: below)
        if d["core"]["serial"].is_string()
            && cfg
                .get(&if name == "mcu" { "mcu".to_string() } else { format!("mcu {name}") })
                .and_then(|s| s.get("serial"))
                .map(|s| s.trim())
                == d["core"]["serial"].as_str()
        {
            chips_said.push(json!({"chip": name, "family": d["core"]["family"], "family_by": "its firmware in the folder given", "board": "the host board (the SoC's own core)"}));
            continue;
        }
        let how = found.iter().find(|f| &f.name == name);
        let section = if name == "mcu" { "mcu".to_string() } else { format!("mcu {name}") };
        let can_chip = cfg.get(&section).is_some_and(|s| s.get("canbus_uuid").is_some());
        let why = match how {
            Some(f) if f.family.is_none() => format!(
                "{}{}. Say what it is (chip.{name}=FAMILY; the library has {}) or give its firmware (fw.{name}=klipper.bin)",
                f.by,
                if can_chip { " (it is on a CAN bus)" } else { "" },
                families_list()
            ),
            _ if can_chip => format!(
                "it is on a CAN bus and the firmware folder has nothing for it (give its firmware, fw.{name}=klipper.bin; a board attached to the printer with `scribbler attach` needs none)"
            ),
            _ => "the firmware folder has nothing for it".to_string(),
        };
        chips_said.push(json!({"chip": name, "family": null, "family_by": how.map(|f| f.by.clone()), "board": null}));
        said.push(format!("chip {name}: left out"));
        undecided.push(json!({"at": lines.of(&section, "").unwrap_or_default(), "what": format!("chip \"{name}\" is left out of the draft with everything on its pins: {why}")}));
    }

    // ---- the host board and the lines to it
    let serials: Vec<String> = d["mcus"].as_array().into_iter().flatten().map(|m| m["serial"].as_str().unwrap_or("").to_string()).collect();
    let host = boards::host(&serials, o.board.get("host").map(String::as_str), o.model.as_ref());
    said.push(format!("the printer's own computer: {} - {}", host.board, host.said));
    if !host.certain {
        undecided.push(json!({"at": "boards.host", "what": format!("the printer's own computer: {} ({}); board.host=BOARD names another", host.board, host.said)}));
    }
    let mut all_boards = Map::new();
    all_boards.insert("host".into(), json!({"is": host.board}));
    all_boards.extend(machine_boards);
    let mut nets: Vec<Value> = Vec::new();
    let host_def = library::board(&host.board);
    for (i, id) in board_ids.iter().enumerate() {
        let line = library::board(&fits[i].board)
            .and_then(|b| b["connectors"].as_object())
            .and_then(|cs| cs.iter().find(|(_, c)| c["role"] == "device").map(|(k, _)| k.clone()))
            .unwrap_or_else(|| "HOST".to_string());
        let socket = host_def.and_then(|h| h["connectors"].as_object()).and_then(|cs| {
            cs.iter().find(|(_, c)| c["role"] == "controller" && c["device"].as_str() == Some(&serials[i])).map(|(k, _)| k.clone())
        });
        match socket {
            _ if on_can[i] => {
                // (the bus's bit rate: what the chip's firmware was built for, where the import was given it)
                let mut can = Map::new();
                if let Some(rate) = d["mcus"][i]["can_bitrate"].as_u64() {
                    can.insert("bitrate".into(), json!(rate));
                }
                nets.push(json!({"join": ["host", format!("{id}.{line}")], "can": can}));
            }
            Some(socket) => nets.push(json!({"join": [format!("host.{socket}"), format!("{id}.{line}")]})),
            None if serials[i].is_empty() => undecided.push(json!({"at": format!("boards.{id}"), "what": format!("chip \"{}\" has no serial line in printer.cfg (a chip on CAN?): the draft cannot say how the host reaches it", present[i])})),
            None => nets.push(json!({"join": ["host", format!("{id}.{line}")], "device": serials[i]})),
        }
    }
    // the SoC's own core, where the host board has one: it is a chip of the host board, on a line of the SoC's own
    if let (Some(core), Some(h)) = (d.get("core"), host_def) {
        let chip = h["chips"].as_array().into_iter().flatten().find(|c| c["core"] == true).and_then(|c| c["id"].as_str());
        let line = h["connectors"].as_object().and_then(|cs| cs.iter().find(|(_, c)| c["role"] == "device").map(|(k, _)| k.clone()));
        let socket = h["connectors"]
            .as_object()
            .and_then(|cs| cs.iter().find(|(_, c)| c["role"] == "controller" && c["device"] == core["serial"]).map(|(k, _)| k.clone()));
        match (chip, line, socket) {
            (Some(chip), Some(line), Some(socket)) => {
                all_boards["host"]["chips"] = json!({chip: {"firmware": "stock"}});
                nets.insert(0, json!({"join": [format!("host.{socket}"), format!("host.{line}")]}));
            }
            _ => undecided.push(json!({"at": "boards.host", "what": format!("chip \"{}\" is the SoC's own core, and the host board {} has none: it is left out", core["name"].as_str().unwrap_or("?"), host.board)})),
        }
    }
    // a line between two chips (the probing test's trace), where both boards have it as a connector
    let mut raised_wire = false;
    let mut copied: IndexMap<String, (String, String)> = IndexMap::new();
    if let (Some(a), Some(b)) = (dpin(&d["wire"]["0"]), dpin(&d["wire"]["1"])) {
        let end = |pin: &(usize, String)| {
            let fit = fits.get(pin.0)?;
            let def = library::board(&fit.board)?;
            let name = def["connectors"]
                .as_object()?
                .iter()
                .find(|(_, c)| c["type"] == "line" && c["signals"]["signal"] == json!(format!("{}.{}", fit.chip, pin.1)))?
                .0;
            Some(format!("{}.{name}", board_ids[pin.0]))
        };
        if let (Some(ea), Some(eb)) = (end(&a), end(&b)) {
            nets.push(json!({"join": [ea.clone(), eb.clone()]}));
            raised_wire = true;
            // an end switch the configuration has on that line is on the far board, which copies it onto the line:
            // on the far board's connector of the switch's name, where it has one
            for p in protos.iter().filter(|p| p.is.starts_with("endstop/")) {
                let Some(pin) = p.lines.get("signal") else { continue };
                let far = if *pin == a {
                    &eb
                } else if *pin == b {
                    &ea
                } else {
                    continue;
                };
                let Some((board, _)) = far.split_once('.') else { continue };
                let socket = p.id.to_ascii_uppercase();
                let has = board_ids
                    .iter()
                    .position(|b| b == board)
                    .and_then(|i| fits.get(i))
                    .and_then(|f| library::board(&f.board))
                    .is_some_and(|def| def["connectors"][&socket].is_object());
                if has {
                    copied.insert(p.id.clone(), (format!("{board}.{socket}"), far.clone()));
                }
            }
        }
    }

    // ---- the parts, each where its board has it; two parts on one pin say so, both of them
    let mut parts = Map::new();
    let shared: Vec<String> = protos
        .iter()
        .filter(|p| {
            p.lines
                .iter()
                .filter(|(s, _)| *s != "en")
                .any(|(_, pin)| protos.iter().any(|q| q.id != p.id && q.lines.iter().any(|(s, other)| s != "en" && other == pin)))
        })
        .map(|p| p.id.clone())
        .collect();
    for p in &mut protos {
        let (id, mut part) = boards::place(p, &fits, &board_ids);
        if let Some((on, via)) = copied.get(&id) {
            part["on"] = json!(on);
            part["via"] = json!(via);
            if !part["marks"].is_object() {
                part["marks"] = json!({});
            }
            part["marks"]["on"] = json!(INFERRED);
        } else if shared.contains(&id) {
            part["shared"] = json!(true);
        }
        parts.insert(id, part);
    }
    // the eddy probe of its own chip: one part in the host board's USB socket
    let mut eddy_unread: Option<String> = None;
    if let Some((section, chip)) = &eddy {
        let usb = library::board(&host.board)
            .and_then(|b| b["connectors"].as_object())
            .and_then(|c| c.iter().find(|(_, c)| c["type"] == "usb").map(|(name, _)| name.clone()));
        let keys = &cfg[section];
        let figure = |k: &str| keys.get(k).and_then(|v| v.trim().parse::<f64>().ok());
        match usb {
            Some(usb) => {
                let mut id = id_of(section.split_whitespace().nth(1).unwrap_or("eddy_probe"));
                while parts.contains_key(&id) {
                    id.push('_');
                }
                let mut set = Map::new();
                if chip != "eddy" {
                    set.insert("chip".into(), json!(chip));
                }
                for k in ["x_offset", "y_offset"] {
                    if let Some(v) = figure(k) {
                        set.insert(k.into(), num(v));
                    }
                }
                let mut part = json!({"is": "probe/btt-eddy", "on": format!("host.{usb}"), "cfg": section});
                if !set.is_empty() {
                    part["set"] = Value::Object(set);
                }
                if let Some(at) = lines.of(section, "") {
                    came_from.insert(format!("parts.{id}"), json!(at));
                }
                said.push(format!(
                    "[{section}] with its chip [mcu {chip}]: an eddy probe on USB, the part \"{id}\" (probe/btt-eddy). Its coil's height over the nozzle is not in printer.cfg: the type's 2.5 mm stands"
                ));
                parts.insert(id, part);
            }
            None => {
                eddy_unread = Some(format!(
                    "an eddy probe that is a chip of its own on USB: the library's {} has no USB socket to plug it into. `scribbler attach ID btt-eddy` fits one",
                    host.board
                ))
            }
        }
    }

    // an accelerometer on the printer's computer: an [adxl345] on Klipper's own process there ([mcu rpi], serial
    // /tmp/klipper_host_mcu; cs_pin: rpi:None), in the host board's SPI connector of its spi_bus (none given: the
    // process's first, spidev0.0) where the board has the computer's own pins behind one ("host_pins")
    let host_unread = host_accels(&cfg, &host.board, &lines, &mut parts, &mut came_from, &mut said);
    let host_accel = parts.values().any(|p| p["is"] == "accel/adxl345-spi" && p["on"].as_str().is_some_and(|o| o.starts_with("host.")));

    // ---- the mechanics
    let kin = cfg.get("printer").and_then(|s| s.get("kinematics")).map(|s| s.trim().to_string()).unwrap_or_else(|| "cartesian".to_string());
    let has = |id: &str| parts.contains_key(id);
    let mut motors = Map::new();
    let mut joints = Map::new();
    let bed_slinger = kin == "cartesian";
    for (i, (axis, section, moves, on)) in [
        ("x", "stepper_x", "head", "gantry"),
        ("y", "stepper_y", if bed_slinger { "bed" } else { "gantry" }, "frame"),
        ("z", "stepper_z", if bed_slinger { "gantry" } else { "bed" }, "frame"),
        ("e", "extruder", "filament", "head"),
    ]
    .iter()
    .enumerate()
    {
        let Some(s) = cfg.get(*section) else { continue };
        if has(section) {
            motors.insert(axis.to_string(), json!(section));
        }
        let get = |k: &str| s.get(k).and_then(|v| v.split('#').next().unwrap_or("").trim().parse::<f64>().ok());
        let mut gear = 1.0;
        for g in s.get("gear_ratio").map(String::as_str).unwrap_or("").split(',') {
            if let Some((a, b)) = g.split_once(':') {
                if let (Ok(a), Ok(b)) = (a.trim().parse::<f64>(), b.trim().parse::<f64>()) {
                    gear *= a / b;
                }
            }
        }
        let mut j = Map::new();
        j.insert("moves".into(), json!(moves));
        j.insert("on".into(), json!(on));
        let mut marks = Map::new();
        if i < 3 {
            j.insert("axis".into(), json!(axis));
            let travel = &d["travel"][i];
            let stopped =
                i < 2 && travel.as_array().is_some_and(|t| t.len() == 2 && (t[0].as_f64() != Some(0.0) || t[1].as_f64() != Some(0.0)));
            if stopped {
                j.insert("range".into(), json!([num(travel[0].as_f64().unwrap_or(0.0)), num(travel[1].as_f64().unwrap_or(0.0))]));
                j.insert("hard_stops".into(), json!(true));
                // where the frame stops an axis is cfg.rs's guess (it says so itself)
                marks.insert("range".into(), json!(GUESSED));
            } else if let Some(max) = if i == 2 { d["height"].as_f64().or(get("position_max")) } else { get("position_max") } {
                let min = get("position_min").unwrap_or(0.0);
                if min < max {
                    j.insert("range".into(), json!([num(min), num(max)]));
                    marks.insert("range".into(), json!(FROM_CONFIG));
                }
            }
            // where the frame's bottom stops the bed (cfg.rs's z_stall_at: its guess for a Z homed by its driver's stall,
            // or the model's figure, models.json "z_frame_at"): the joint's frame_at, which the bridge lowers to it
            if let (2, Some(at)) = (i, d["z_stall_at"].as_f64()) {
                j.insert("frame_at".into(), num(at));
                marks.insert("frame_at".into(), json!(GUESSED));
            }
        }
        let turn = get("rotation_distance").unwrap_or(40.0) / gear;
        j.insert("mm_per_rev".into(), num(turn));
        marks.insert("mm_per_rev".into(), json!(if get("rotation_distance").is_some() { FROM_CONFIG } else { GUESSED }));
        j.insert("marks".into(), Value::Object(marks));
        joints.insert(axis.to_string(), Value::Object(j));
        if let Some(at) = lines.of(section, "rotation_distance") {
            came_from.insert(format!("mechanics.joints.{axis}"), json!(at));
        }
        if let Some(at) = lines.of(section, "position_max").filter(|at| at.ends_with("position_max")) {
            came_from.insert(format!("mechanics.joints.{axis}.range"), json!(at));
        }
    }
    let mut bodies = Map::new();
    for b in ["frame", "gantry", "head"] {
        bodies.insert(b.into(), json!({}));
    }
    let size = &d["bed_size"];
    if let (Some(x), Some(y)) = (size[0].as_f64(), size[1].as_f64()) {
        // (cfg.rs's: the probed area of [bed_mesh], else the travel)
        bodies.insert("bed".into(), json!({"size": [num(x), num(y)], "marks": {"size": INFERRED}}));
        if let Some(at) = lines.of("bed_mesh", "mesh_max").or_else(|| lines.of("stepper_x", "position_max")) {
            came_from.insert("mechanics.bodies.bed".into(), json!(at));
        }
    } else {
        bodies.insert("bed".into(), json!({}));
    }
    if parts.values().any(|p| p["mount"]["body"] == "chamber") {
        bodies.insert("chamber".into(), json!({}));
    }
    let mut mechanics = json!({"kinematics": {"type": kin, "motors": motors}, "bodies": bodies, "joints": joints});
    if !z_motors.is_empty() {
        mechanics["kinematics"]["z_motors"] = Value::Array(z_motors);
        if d["gantry_points"].is_array() {
            mechanics["kinematics"]["gantry_points"] = Value::Array(
                d["gantry_points"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .map(|p| json!([num(p[0].as_f64().unwrap_or(0.0)), num(p[1].as_f64().unwrap_or(0.0))]))
                    .collect(),
            );
        }
    }
    if has("hotend") {
        mechanics["tools"] = json!([{"id": 0, "body": "head", "nozzle": [0, 0, 0], "heater": "hotend"}]);
    }
    // the nozzle wiper: a strip of the bed's edge, written as the strip without the reach around it
    let w = &d["wiper"];
    if let (Some(x0), Some(x1), Some(reach)) = (w["x0"].as_f64(), w["x1"].as_f64(), w["reach"].as_f64()) {
        mechanics["wiper"] = json!({"x": [num(x0 + reach), num(x1 - reach)], "y": num(w["y"].as_f64().unwrap_or(0.0)), "reach": num(reach), "counts": num(w["counts"].as_f64().unwrap_or(0.0))});
    }
    let own_start = json!([size[0].as_f64().unwrap_or(0.0) / 2.0, size[1].as_f64().unwrap_or(0.0) / 2.0, 20]);
    if d["start"].is_array() && !same(&d["start"], &own_start) {
        mechanics["start"] = d["start"].clone();
    }

    // ---- the sections with pins that became no part
    let used: Vec<(usize, String)> = protos.iter().flat_map(|p| p.lines.values().cloned()).collect();
    let part_sections: Vec<String> =
        parts.values().filter_map(|p| p["cfg"].as_str().map(str::to_string)).chain(parts.keys().cloned()).collect();
    let mut unread: Vec<Value> = Vec::new();
    for (section, keys) in &cfg {
        let kind = section.split_whitespace().next().unwrap_or("");
        if kind == "mcu" || kind == "board_pins" || part_sections.contains(section) {
            continue;
        }
        // what is on the eddy probe's own chip is the probe's (its coil, its thermistor, its chip's temperature)
        if let Some((_, why)) = host_unread.iter().find(|(s, _)| s == section) {
            unread.push(json!({"section": section, "why": why, "pins": []}));
            continue;
        }
        if let Some((eddy_section, chip)) = &eddy {
            let on_it = keys.iter().any(|(k, v)| {
                (k.ends_with("_mcu") && v.trim() == chip)
                    || (k.ends_with("pin") && v.trim().trim_start_matches(['!', '^', '~']).starts_with(&format!("{chip}:")))
            });
            if on_it {
                if let (true, Some(why)) = (section == eddy_section, &eddy_unread) {
                    unread.push(json!({"section": section, "why": why, "pins": []}));
                }
                continue;
            }
        }
        let pin_keys: Vec<(&String, &String)> =
            keys.iter().filter(|(k, v)| (k.ends_with("pin") || k.ends_with("pins")) && !v.contains("virtual_endstop")).collect();
        if pin_keys.is_empty() {
            continue;
        }
        let read = pin_keys.iter().any(|(_, v)| v.split(',').filter_map(|one| pins.parse(one)).any(|(c, p, _)| used.contains(&(c, p))));
        // (a driver's section is its motor's: read when the motor is there)
        let of_motor = kind.starts_with("tmc") && section.split_whitespace().nth(1).is_some_and(has);
        if read || of_motor {
            continue;
        }
        // the chip a pin is written on: before its colon, the main one where there is none
        let chip_of = |one: &str| -> String {
            let t = one.trim().trim_start_matches(['!', '^', '~']).trim();
            t.split_once(':').map(|(c, _)| c.trim().to_string()).unwrap_or_else(|| "mcu".to_string())
        };
        let on_absent = pin_keys.iter().find_map(|(_, v)| v.split(',').map(chip_of).find_map(|c| absent.iter().find(|a| **a == c)));
        let why = match (on_absent, kind) {
            (Some(chip), _) => format!("on chip \"{chip}\", which is left out of the draft"),
            (_, "probe") => "a probe whose pin cfg.rs could not read as a switch input".to_string(),
            (_, "bltouch") => "a BLTouch or CR Touch whose two pins cfg.rs could not read".to_string(),
            (_, "probe_eddy_current") => "an eddy-current probe whose sensor is on one of the printer's chips: that is not simulated (a BTT Eddy on USB, a chip of its own, is: the part type probe/btt-eddy). It can be added to the file as sensor/ldc1612, which is kept and not built".to_string(),
            (_, "output_pin") => "an output the firmware switches: nothing in the configuration says what is on it".to_string(),
            (_, "smart_effector") => "a nozzle-contact probe: the draft has a probe on another pin already, and today's runtime carries one".to_string(),
            (_, "qdprobe") => "a second input of the firmware's probe: the draft has a probe already, and today's runtime carries one".to_string(),
            (_, "gcode_button") | (_, "duplicate_pin_override") | (_, "static_digital_output") | (_, "multi_pin") => "not hardware by itself: a pin given a use by the firmware's configuration".to_string(),
            (_, "stepper_z1" | "stepper_z2" | "stepper_z3" | "extruder1" | "extruder2" | "extruder3" | "extruder_stepper" | "manual_stepper") => "a further motor: the import raises the motors of X, Y, Z and the first extruder only".to_string(),
            (_, "heater_generic") => "a further heater: the import has no rule for it yet (heater/generic is in the library)".to_string(),
            (_, "temperature_sensor") => "a temperature sensor that is not a thermistor on a chip's analogue input, or one cfg.rs does not read".to_string(),
            _ => "nothing reads this section's pins yet".to_string(),
        };
        let mut entry =
            json!({"section": section, "why": why, "pins": pin_keys.iter().map(|(k, v)| format!("{k}: {}", v.trim())).collect::<Vec<_>>()});
        if let Some(at) = lines.of(section, "") {
            entry["at"] = json!(at.split(' ').next().unwrap_or(""));
        }
        unread.push(entry);
    }

    // ---- the file, read back; a part the reader refuses becomes unread
    let title = o
        .title
        .clone()
        // (a model with a template: the title its template gives its printers)
        .or_else(|| {
            let id = o.model.as_ref().and_then(|m| m["id"].as_str())?;
            super::adopt::template_for(id).and_then(|(_, t)| t["machine"]["title"].as_str().map(str::to_string))
        })
        .or_else(|| o.model.as_ref().and_then(|m| m["name"].as_str().map(str::to_string)))
        .unwrap_or_else(|| format!("Printer from {file_name}"));
    let defs = Defs::library();
    let mut file = Map::new();
    file.insert("format".into(), json!(super::FORMAT));
    file.insert("title".into(), json!(title));
    file.insert("draft".into(), Value::Null);
    file.insert("boards".into(), Value::Object(all_boards));
    file.insert("nets".into(), Value::Array(nets));
    file.insert("parts".into(), Value::Object(parts));
    file.insert("mechanics".into(), mechanics);
    let mut file = Value::Object(file);
    let mut machine = None;
    let mut no_motor: Vec<String> = Vec::new();
    for _ in 0..64 {
        // a joint no motor of the draft drives (its motor's chip is left out, or the motor was refused) is no joint
        // of the file: the reader wants a motor for each
        let driven: Vec<String> =
            file["parts"].as_object().into_iter().flatten().filter_map(|(_, p)| p["drives"].as_str().map(str::to_string)).collect();
        let has = |file: &Value, id: &Value| id.as_str().is_some_and(|id| file["parts"].get(id).is_some());
        if let Some(js) = file["mechanics"]["joints"].as_object_mut() {
            let gone: Vec<String> = js.keys().filter(|j| !driven.contains(j)).cloned().collect();
            for j in gone {
                js.shift_remove(&j);
                no_motor.push(j);
            }
        }
        let kept: Option<Vec<Value>> = file["mechanics"]["kinematics"]["z_motors"]
            .as_array()
            .map(|zs| zs.iter().filter(|z| has(&file, &z["motor"])).cloned().collect());
        if let Some(kept) = kept {
            if kept.len() != file["mechanics"]["kinematics"]["z_motors"].as_array().map_or(0, Vec::len) {
                if let Some(k) = file["mechanics"]["kinematics"].as_object_mut() {
                    k.shift_remove("z_motors");
                    k.shift_remove("gantry_points");
                }
            }
        }
        let text = crate::jsonfmt::to_string(&file);
        let doc = super::jsonc::parse(&text).map_err(|e| anyhow::anyhow!("the draft is not JSON (line {}): {}", e.line, e.what))?;
        let (m, issues) = super::read(&doc, &defs);
        if let Some(m) = m {
            machine = Some(m);
            break;
        }
        // take out the first part an error names; an error elsewhere is the import's own fault
        let bad = issues.iter().filter(|i| i.level == super::Level::Error).find_map(|i| {
            let id = i.path.strip_prefix("parts.")?.split('.').next()?.to_string();
            Some((id, i.what.clone()))
        });
        match bad {
            Some((id, what)) => {
                let p = file["parts"].as_object_mut().and_then(|ps| ps.shift_remove(&id)).unwrap_or_default();
                for (_, v) in
                    file["mechanics"]["kinematics"]["motors"].as_object_mut().into_iter().flatten().filter(|(_, v)| **v == json!(id))
                {
                    *v = Value::Null;
                }
                if let Some(ms) = file["mechanics"]["kinematics"]["motors"].as_object_mut() {
                    ms.retain(|_, v| !v.is_null());
                }
                if file["mechanics"]["tools"][0]["heater"] == json!(id) {
                    file["mechanics"].as_object_mut().map(|m| m.shift_remove("tools"));
                }
                let section = p["cfg"].as_str().unwrap_or(&id).to_string();
                unread.push(json!({"section": section, "at": came_from.get(&format!("parts.{id}")).and_then(Value::as_str).and_then(|a| a.split(' ').next()).unwrap_or(""),
                                   "why": format!("it would be a {} (\"{id}\"), which the hardware file cannot take: {what}", p["is"].as_str().unwrap_or("part")), "pins": [jsonc_compact(&p["on"])]}));
                came_from.remove(&format!("parts.{id}"));
            }
            None => {
                let errors: Vec<String> = issues.iter().filter(|i| i.level == super::Level::Error).map(super::Issue::say).collect();
                bail!(
                    "the import made a hardware file that does not read (a fault of the import, not of printer.cfg):\n{}",
                    errors.join("\n")
                );
            }
        }
    }
    let Some(machine) = machine else { bail!("the import could not make a hardware file that reads") };
    // ---- what the machine shares with filament boxes ([box] filament_sensor and switch_pin, or [cut]): the file's "boxes"
    let machine = match super::boxes::key_from_config(&machine, &cfg) {
        Some(key) => {
            file["boxes"] = key;
            let text = crate::jsonfmt::to_string(&file);
            match super::read_text(&text, &defs) {
                Ok((m, _)) => m,
                Err(_) => {
                    // (a cutter switch on a pin the file cannot name: left out, and said)
                    file.as_object_mut().map(|f| f.shift_remove("boxes"));
                    undecided.push(json!({"at": "boxes", "what": "the filament boxes' coupling ([box] / [cut] of the configuration) could not be written: add \"boxes\" by hand if the printer has filament boxes"}));
                    machine
                }
            }
        }
        None => machine,
    };
    for j in &no_motor {
        undecided.push(json!({"at": "mechanics.joints", "what": format!("the {j} axis is left out of the mechanics: the draft has no motor that drives it")}));
        came_from.retain(|k, _| !k.starts_with(&format!("mechanics.joints.{j}")));
    }

    // ---- what cfg.rs reads and the parts do not carry: the bridge's description of the draft beside cfg.rs's
    let mut not_carried: Vec<Value> = Vec::new();
    // what cfg.rs says it assumed and the parts do not say themselves: the machine's notes (a template's "notes" are
    // these too), so that a start from the file says what a start from printer.cfg said
    let mut notes: Vec<String> = Vec::new();
    match bridge::lower(&machine, &defs, None, Some(&cfg)) {
        Ok(_) if !whole => {}
        Ok(out) => {
            notes = cfg_guesses.iter().filter(|g| !out.guesses.contains(g)).cloned().collect();
            for key in differences(&d, &out.description) {
                if key == "wire" && raised_wire {
                    continue;
                }
                // (a chip on a board that was named, whose file gives the chip another family than its firmware does:
                // the board's word stands, and is no loss)
                if key == "mcus" {
                    let bare = |v: &Value| -> Vec<Value> {
                        v.as_array()
                            .into_iter()
                            .flatten()
                            .enumerate()
                            .map(|(i, m)| {
                                let mut m = m.as_object().cloned().unwrap_or_default();
                                let named = fits.get(i).is_some_and(|f| f.named);
                                m.retain(|k, _| {
                                    !(["firmware", "stand_in", "cfg_name", "board", "uid", "simulated_only"].contains(&k.as_str())
                                        || named && k == "family")
                                });
                                Value::Object(m)
                            })
                            .collect()
                    };
                    if bare(&d["mcus"]) == bare(&out.description["mcus"]) {
                        continue;
                    }
                }
                // (a part read from the configuration where cfg.rs reads nothing: the draft has more, not less)
                let nothing = |v: Option<&Value>| {
                    v.is_none_or(|v| v.is_null() || v.as_array().is_some_and(Vec::is_empty) || v.as_object().is_some_and(Map::is_empty))
                };
                // (an accelerometer on the computer's own SPI, which cfg.rs does not read: host_accels())
                if (direct.contains(&key.as_str()) || (key == "accels" && host_accel)) && nothing(d.get(&key)) {
                    continue;
                }
                // (a thermocouple converter, which cfg.rs takes for an analogue input: the heater is the same otherwise)
                if key == "hotend" && direct.contains(&"hotend") {
                    let no_input = |v: &Value| {
                        let mut h = v.as_object().cloned().unwrap_or_default();
                        h.retain(|k, _| k != "adc_mcu" && k != "adc_channel");
                        Value::Object(h)
                    };
                    if same(&no_input(&d["hotend"]), &no_input(&out.description["hotend"])) {
                        continue;
                    }
                }
                let what = plain(&key);
                let mut entry = json!({"key": key, "what": if what.is_empty() { format!("\"{key}\" of printer.cfg as cfg.rs reads it") } else { what.to_string() }});
                // (a key the import raises, said otherwise by the parts - or one it has no rule for yet)
                entry["why"] = json!(if raised.contains(&key.as_str()) {
                    "the draft's parts give another figure than printer.cfg"
                } else {
                    "the import has no rule for it yet"
                });
                // (where the two first differ: cfg.rs's reading against the draft's)
                if let Some(first) =
                    first_difference(&key, d.get(&key).unwrap_or(&Value::Null), out.description.get(&key).unwrap_or(&Value::Null))
                {
                    entry["differs"] = json!(first);
                }
                not_carried.push(entry);
            }
        }
        Err(refused) => {
            for r in refused {
                undecided.push(
                    json!({"at": r.split(':').next().unwrap_or(""), "what": format!("today's runtime cannot run this machine: {r}")}),
                );
            }
        }
    }
    for g in &cfg_guesses {
        // (cfg.rs's own notes of what it guessed: said once, where a mark does not say it already)
        if g.contains("has no firmware") || g.contains("no firmware in") {
            continue;
        }
        if !g.starts_with("where the frame stops") {
            said.push(format!("guessed by cfg.rs: {g}"));
        }
    }

    let mut block = Map::new();
    block.insert("from".into(), json!(file_name));
    block.insert("about".into(), json!("made by `scribbler hw import` from the printer's configuration and not reviewed: `scribbler hw ID review` lists what is uncertain, `confirm` settles an item, `accept` ends the draft"));
    if !model_id.is_empty() {
        block.insert("model".into(), json!(model_id));
    }
    block.insert("chips".into(), Value::Array(chips_said));
    block.insert("undecided".into(), Value::Array(undecided.clone()));
    block.insert("unread".into(), Value::Array(unread.clone()));
    block.insert("not_carried".into(), Value::Array(not_carried.clone()));
    block.insert("lines".into(), Value::Object(came_from));
    file["draft"] = Value::Object(block);
    if !notes.is_empty() {
        file["notes"] = json!(notes);
    }
    let text = crate::jsonfmt::to_string(&file);
    // (the draft with its block must still read)
    super::read_text(&text, &defs)?;

    let marks = super::review::marks_of(&file);
    said.push(format!(
        "{} part(s) on {} board(s); {} value(s) marked ({})",
        file["parts"].as_object().map_or(0, Map::len),
        file["boards"].as_object().map_or(0, Map::len),
        marks.len(),
        MARKS.iter().map(|m| format!("{} {m}", marks.iter().filter(|(_, x)| x == m).count())).collect::<Vec<_>>().join(", ")
    ));
    for u in &undecided {
        said.push(format!("undecided: {}", u["what"].as_str().unwrap_or("")));
    }
    for u in &unread {
        said.push(format!(
            "unread: [{}] {} - {}",
            u["section"].as_str().unwrap_or(""),
            u["at"].as_str().map(|a| format!("({a})")).unwrap_or_default(),
            u["why"].as_str().unwrap_or("")
        ));
    }
    for n in &not_carried {
        said.push(format!(
            "not carried: {} (\"{}\"{})",
            n["what"].as_str().unwrap_or(""),
            n["key"].as_str().unwrap_or(""),
            n["differs"].as_str().map(|d| format!("; {d}")).unwrap_or_default()
        ));
    }
    Ok(Draft { file, text, said })
}

fn families_list() -> String {
    families().join(", ")
}

fn jsonc_compact(v: &Value) -> String {
    super::jsonc::compact(v)
}
