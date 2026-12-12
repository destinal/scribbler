//! The config check ("lint", hw-netlist-design.md section 5): what the firmware's configuration
//! expects on each chip pin, against what the machine has there. printer.cfg is READ here, as the
//! printer left it, and never written; the machine never follows it (the one declared exception,
//! a UART driver's microsteps, is the bridge's and is not judged here).
//!
//! - `Cfg`: printer.cfg and the files it includes, nothing else, with the file and line of every
//!   key; the SAVE_CONFIG block applied over the rest, as Klipper applies it.
//! - `check`: every key whose name ends in `pin` or `pins` is resolved through the chip to the
//!   part on that pin (the generic rule); for the kinds of section in `lint-klipper.json` the
//!   key's role is known and the part must be of the right kind, on the right signal, and the
//!   part the section belongs to (the typed rule), and a few figures are compared (steps per mm,
//!   the end switch's place, travel, the thermistor's type, the driver's kind and its address on its serial line).
//! - A part with `"enabled": false` is absent: a section that needs it is reported as such.
//! - A finding has a stable key; `ack` keeps keys in the machine file's `"ack"` list (written in
//!   place), and an acknowledged finding is counted and not shown.
//! - Nothing here stops a start, unless asked: `start --strict` or the setting `lint=strict`
//!   refuses on "would not start" and "will misbehave" findings that are not acknowledged.

use super::{jsonc, Defs, Driver, Machine, Part};
use crate::hw::library;
use indexmap::IndexMap;
use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};
use std::sync::OnceLock;

pub(super) fn table() -> &'static Value {
    static T: OnceLock<Value> = OnceLock::new();
    T.get_or_init(|| serde_json::from_str(include_str!("lint-klipper.json")).expect("lint-klipper.json"))
}

/// A key's value with where it is written.
#[derive(Debug, Clone)]
pub struct Val {
    pub text: String,
    pub file: String,
    pub line: usize,
}

#[derive(Debug, Clone)]
pub struct Sec {
    pub file: String,
    pub line: usize,
    pub keys: IndexMap<String, Val>,
}

/// The configuration Klipper reads: printer.cfg and its include closure.
#[derive(Debug, Clone, Default)]
pub struct Cfg {
    pub sections: IndexMap<String, Sec>,
    /// the files read, printer.cfg first
    pub files: Vec<String>,
}

impl Cfg {
    /// `files`: the configuration folder's files by name (those printer.cfg does not include are not read).
    pub fn read(files: &IndexMap<String, String>) -> Cfg {
        let mut cfg = Cfg::default();
        cfg.file(files, "printer.cfg");
        cfg
    }

    fn file(&mut self, files: &IndexMap<String, String>, name: &str) {
        if self.files.iter().any(|f| f == name) {
            return;
        }
        let Some(text) = files.get(name) else { return };
        self.files.push(name.to_string());
        let (mut cur, mut key): (Option<String>, Option<String>) = (None, None);
        let mut saved = false;
        for (n, raw) in text.lines().enumerate() {
            let mut raw = raw;
            if let Some(rest) = raw.strip_prefix("#*#") {
                // the block SAVE_CONFIG keeps at the file's end: its sections go over the rest
                if rest.contains("SAVE_CONFIG") {
                    saved = true;
                    (cur, key) = (None, None);
                    continue;
                }
                if !saved {
                    continue;
                }
                raw = rest.strip_prefix(' ').unwrap_or(rest);
            }
            let line = raw.split(['#', ';']).next().unwrap_or("").trim_end();
            if line.trim().is_empty() {
                continue;
            }
            let indented = raw.starts_with([' ', '\t']);
            if let (false, Some(end)) = (indented || !line.starts_with('['), line.find(']')) {
                let section = line[1..end].split_whitespace().collect::<Vec<_>>().join(" ");
                key = None;
                if let Some(pattern) = section.strip_prefix("include ") {
                    let pattern = pattern.trim().trim_start_matches("./");
                    let mut names: Vec<&String> = files.keys().filter(|f| crate::cfg::wildcard(pattern, f)).collect();
                    names.sort();
                    for f in names {
                        self.file(files, f);
                    }
                    cur = None;
                } else {
                    self.sections.entry(section.clone()).or_insert_with(|| Sec {
                        file: name.to_string(),
                        line: n + 1,
                        keys: IndexMap::new(),
                    });
                    cur = Some(section);
                }
            } else if let Some(sec) = cur.as_ref().and_then(|c| self.sections.get_mut(c)) {
                if let (true, Some(k)) = (indented, &key) {
                    if let Some(v) = sec.keys.get_mut(k) {
                        v.text.push('\n');
                        v.text.push_str(line.trim());
                    }
                } else if let Some(at) = line.find([':', '=']) {
                    let k = line[..at].trim().to_string();
                    sec.keys.insert(k.clone(), Val { text: line[at + 1..].trim().to_string(), file: name.to_string(), line: n + 1 });
                    key = Some(k);
                }
            }
        }
    }

    pub fn get(&self, section: &str, key: &str) -> Option<&Val> {
        self.sections.get(section)?.keys.get(key)
    }

    fn number(&self, section: &str, key: &str) -> Option<f64> {
        self.get(section, key)?.text.trim().parse().ok()
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Class {
    /// Klipper will fail to connect, or raise at start-up
    NoStart,
    /// it starts, and something will be wrong
    Wrong,
    /// a part is fitted and no section mentions its pins
    Unused,
    /// the configuration uses a pin and nothing is connected
    Nothing,
    /// the configuration needs a part that the file keeps disabled
    Disabled,
    /// for information
    Note,
}

impl Class {
    /// in a finding's key
    pub fn word(self) -> &'static str {
        match self {
            Class::NoStart => "nostart",
            Class::Wrong => "wrong",
            Class::Unused => "unused",
            Class::Nothing => "nothing",
            Class::Disabled => "disabled",
            Class::Note => "note",
        }
    }

    /// at the head of a finding's line
    pub fn label(self) -> &'static str {
        match self {
            Class::NoStart => "NO START",
            Class::Wrong => "WRONG",
            Class::Unused => "UNUSED",
            Class::Nothing => "NOTHING",
            Class::Disabled => "DISABLED",
            Class::Note => "note",
        }
    }

    pub fn meaning(self) -> &'static str {
        match self {
            Class::NoStart => "would not start: Klipper will fail to connect, or stop with an error at its start",
            Class::Wrong => "will misbehave: it starts, and something will be wrong",
            Class::Unused => "unused hardware: a part is fitted and no section mentions its pins",
            Class::Nothing => "nothing there: the configuration uses a pin and nothing is connected",
            Class::Disabled => "disabled: the configuration needs a part that the hardware file keeps disabled",
            Class::Note => "for information",
        }
    }
}

/// A change of the machine file that makes a finding go away by taking what the configuration
/// expects: values set in place (`jsonc::set`), nothing else.
#[derive(Debug, Clone)]
pub struct Fix {
    pub say: String,
    pub edits: Vec<(String, Value)>,
}

#[derive(Debug, Clone)]
pub struct Finding {
    pub class: Class,
    /// stable: the class, the section and key, the pin or the value
    pub key: String,
    /// "[extruder] sensor_pin PC4" - what the configuration says (empty for a part nothing mentions)
    pub says: String,
    /// where it says so ("printer.cfg", 120)
    pub at: Option<(String, usize)>,
    pub what: String,
    /// "-> ..." lines: what to do, where the thing is
    pub hints: Vec<String>,
    /// the part concerned, and its one-line form with its line in the machine file
    pub part: Option<String>,
    pub part_form: Option<String>,
    pub fix: Option<Fix>,
    pub acked: bool,
}

#[derive(Debug, Clone, Default)]
pub struct Report {
    /// where the configuration was read ("read from the printer's storage (it is off)")
    pub source: String,
    pub files: Vec<String>,
    pub findings: Vec<Finding>,
    /// pins and figures that agree
    pub ok: usize,
    /// pins on the printer's own computer (Klipper's host process): not a chip of the machine, not checked
    pub host: usize,
    /// keys in the file's "ack" list that no finding has any more
    pub stale: Vec<String>,
    /// the printer has no printer.cfg to check (None: it has)
    pub no_config: Option<String>,
    /// the figures a calibration finds (the file's "calibration"): where the configuration has each - read from
    /// it at each start, never compared
    pub calibration: Vec<String>,
    /// corrections of the library a start did not take (a board edited by hand: `update`), said beside the check
    pub corrections: Vec<String>,
}

impl Report {
    pub fn count(&self, class: Class) -> usize {
        self.findings.iter().filter(|f| f.class == class && !f.acked).count()
    }

    pub fn problems(&self) -> usize {
        self.count(Class::NoStart) + self.count(Class::Wrong)
    }

    pub fn acknowledged(&self) -> usize {
        self.findings.iter().filter(|f| f.acked).count()
    }

    /// What `--strict` refuses a start for.
    pub fn blocking(&self) -> Vec<&Finding> {
        self.findings.iter().filter(|f| !f.acked && matches!(f.class, Class::NoStart | Class::Wrong)).collect()
    }

    /// "2 problems, 1 unused, 1 disabled" - empty when there is nothing to say (notes do not count).
    pub fn summary(&self) -> String {
        let mut said = Vec::new();
        let plural = |n: usize, one: &str, many: &str| format!("{n} {}", if n == 1 { one } else { many });
        if self.problems() > 0 {
            said.push(plural(self.problems(), "problem", "problems"));
        }
        for (class, word) in [(Class::Unused, "unused"), (Class::Nothing, "with nothing there"), (Class::Disabled, "disabled")] {
            if self.count(class) > 0 {
                said.push(format!("{} {word}", self.count(class)));
            }
        }
        said.join(", ")
    }

    /// The one line for a start, `hw ID` and `status`.
    pub fn line(&self, id: &str) -> String {
        if let Some(why) = &self.no_config {
            return format!("config check: nothing to check ({why})");
        }
        let acked = match self.acknowledged() {
            0 => String::new(),
            n => format!(" ({n} acknowledged)"),
        };
        match self.summary() {
            s if s.is_empty() => format!("config check: clean{acked} - printer.cfg and the hardware file agree"),
            s => format!("config check: {s}{acked}: `scribbler hw {id} lint`"),
        }
    }

    /// `hw ID lint`: the report in plain sentences.
    pub fn lines(&self, name: &str, id: &str, all: bool) -> Vec<String> {
        if let Some(why) = &self.no_config {
            return vec![format!("Config check for {name}: nothing to check ({why})")];
        }
        let also = match self.files.len().saturating_sub(1) {
            0 => String::new(),
            n => format!(" and {n} included file{}", if n == 1 { "" } else { "s" }),
        };
        let mut head = self.summary();
        if head.is_empty() {
            head = "clean".to_string();
        }
        let notes = self.count(Class::Note);
        if notes > 0 {
            head += &format!(", {notes} note{}", if notes == 1 { "" } else { "s" });
        }
        let mut out = vec![format!("Config check for {name} (printer.cfg{also}, {})   {head}", self.source), String::new()];
        let mut n = 0;
        for f in &self.findings {
            if f.acked && !all {
                continue;
            }
            n += 1;
            let at = f.at.as_ref().map(|(file, line)| format!("   ({file}:{line})")).unwrap_or_default();
            let head = if f.says.is_empty() { f.part_form.clone().unwrap_or_default() } else { format!("{}{at}", f.says) };
            out.push(format!("{n:2}. {:9}{head}{}", f.class.label(), if f.acked { "   [acknowledged]" } else { "" }));
            out.push(format!("             {}", f.what));
            if let (false, Some(form)) = (f.says.is_empty(), &f.part_form) {
                out.push(format!("             the part: {form}"));
            }
            for h in &f.hints {
                out.push(format!("             -> {h}"));
            }
            if let Some(fix) = &f.fix {
                out.push(format!("             -> to take what printer.cfg says: scribbler hw {id} fix {}   ({})", arg(&f.key), fix.say));
            }
            out.push(format!("             key: {}", f.key));
        }
        if n > 0 {
            out.push(String::new());
        }
        out.push(format!(
            "{} pin{} and figure{} agree{}{}",
            self.ok,
            if self.ok == 1 { "" } else { "s" },
            if self.ok == 1 { "" } else { "s" },
            if self.host > 0 {
                format!("; {} on the printer's own computer (Klipper's host process), not a chip of this machine: not checked", self.host)
            } else {
                String::new()
            },
            match self.acknowledged() {
                0 => String::new(),
                k if all => format!("; {k} acknowledged, shown above"),
                k => format!("; {k} acknowledged and not shown (`scribbler hw {id} lint --all` shows them)"),
            }
        ));
        if !self.calibration.is_empty() {
            let missing = self.calibration.iter().filter(|c| c.ends_with("the hardware file's own figure is used")).count();
            let saved = self.calibration.iter().filter(|c| c.contains("saved calibration")).count();
            out.push(format!(
                "{} calibration figure{} read {} at each start, not compared{}{}",
                self.calibration.len() - missing,
                if self.calibration.len() - missing == 1 { " is" } else { "s are" },
                if saved == 0 {
                    "from the configuration".to_string()
                } else {
                    format!("from the printer's saved calibration ({saved}) and its configuration")
                },
                if missing > 0 {
                    format!("; {missing} the configuration does not have (the hardware file's own figure is used)")
                } else {
                    String::new()
                },
                if all { ":" } else { " (`--all` lists them)" }
            ));
            if all {
                out.extend(self.calibration.iter().map(|c| format!("    {c}")));
            }
        }
        for c in &self.corrections {
            out.push(format!("note: {}", c.replace("hw ID ", &format!("hw {id} "))));
        }
        for k in &self.stale {
            out.push(format!(
                "note: \"{k}\" is acknowledged in the hardware file and no longer found (`scribbler hw {id} unack {}` takes it out)",
                arg(k)
            ));
        }
        if all {
            let not: Vec<&str> = table()["not_compared"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
            out.push(format!("not compared: {}", not.join("; ")));
        }
        if n > 0 {
            out.push(format!("known and meant? `scribbler hw {id} ack KEY` (or its number, or all) keeps it in the hardware file and it is not reported again. scribbler never changes printer.cfg."));
        }
        out
    }

    pub fn json(&self, id: &str) -> Value {
        json!({
            "line": self.line(id),
            "clean": self.summary().is_empty() && self.no_config.is_none(),
            "no_config": self.no_config,
            "source": self.source,
            "files": self.files,
            "problems": self.problems(),
            "would_not_start": self.count(Class::NoStart),
            "will_misbehave": self.count(Class::Wrong),
            "unused": self.count(Class::Unused),
            "nothing_there": self.count(Class::Nothing),
            "disabled": self.count(Class::Disabled),
            "notes": self.count(Class::Note),
            "acknowledged": self.acknowledged(),
            "agree": self.ok,
            "calibration": self.calibration,
            "on_host": self.host,
            "stale_acks": self.stale,
            "findings": self.findings.iter().map(|f| json!({
                "class": f.class.word(), "label": f.class.label(), "meaning": f.class.meaning(), "key": f.key, "says": f.says,
                "file": f.at.as_ref().map(|a| a.0.clone()), "line": f.at.as_ref().map(|a| a.1),
                "what": f.what, "hints": f.hints, "part": f.part, "part_form": f.part_form,
                "fix": f.fix.as_ref().map(|x| x.say.clone()), "acknowledged": f.acked,
            })).collect::<Vec<_>>(),
        })
    }
}

/// A key as a word for a command line (quoted where the shell would split it).
fn arg(key: &str) -> String {
    if key.contains([' ', '!', '*', '?', '"', '$', '(', ')']) {
        format!("'{key}'")
    } else {
        key.to_string()
    }
}

/// A pin as a configuration writes it: "^!nozzle_mcu:PA5".
#[derive(Debug, Clone)]
struct PinRef {
    chip: String,
    pin: String,
    inverted: bool,
}

fn pin_refs(value: &str) -> Vec<PinRef> {
    // ("nozzle_mcu: PB8", as Creality's files write some: the chip and its pin are one word)
    static COLON: OnceLock<regex::Regex> = OnceLock::new();
    let value = COLON.get_or_init(|| regex::Regex::new(r":\s+").expect("a pattern")).replace_all(value, ":");
    value
        .split([',', ' ', '\t', '\n'])
        .filter(|w| !w.is_empty())
        .map(|word| {
            let bare = word.trim_start_matches(['^', '~', '!']);
            let inverted = word[..word.len() - bare.len()].contains('!');
            match bare.split_once(':') {
                Some((chip, pin)) => PinRef { chip: chip.trim().to_string(), pin: pin.trim().to_string(), inverted },
                None => PinRef { chip: "mcu".to_string(), pin: bare.to_string(), inverted },
            }
        })
        .filter(|p| !p.pin.is_empty())
        .collect()
}

/// A section's kind ("tmc2208 stepper_x" -> "tmc2208") and the rest of its name.
fn kind_of(section: &str) -> (&str, &str) {
    section.split_once(' ').unwrap_or((section, ""))
}

pub(super) fn spec_for(section: &str) -> Option<&'static Value> {
    let (kind, _) = kind_of(section);
    table()["sections"]
        .as_array()?
        .iter()
        .find(|s| s["kind"].as_array().into_iter().flatten().filter_map(Value::as_str).any(|k| crate::cfg::wildcard(k, kind)))
}

fn noun(rule: &str) -> String {
    table()["nouns"][rule].as_str().map(str::to_string).unwrap_or_else(|| format!("a part of kind \"{rule}\""))
}

/// The machine's chip a configuration's chip name means ("mcu", "nozzle_mcu", "leveling_mcu").
pub(super) fn chip_named(m: &Machine, name: &str) -> Option<usize> {
    let short = match name {
        "leveling_mcu" | "bed_mcu" => "bed",
        n => n.strip_suffix("_mcu").unwrap_or(n),
    };
    m.chips.iter().position(|c| c.id == name).or_else(|| m.chips.iter().position(|c| c.id == short))
}

/// Is a configuration's chip name one of these chips' ("nozzle_mcu" for "nozzle")?
fn chip_in(chips: &[String], name: &str) -> bool {
    let short = match name {
        "leveling_mcu" | "bed_mcu" => "bed",
        n => n.strip_suffix("_mcu").unwrap_or(n),
    };
    chips.iter().any(|c| c == name || c == short)
}

/// One part on one line, as `hw ID` shows it and as `hw ID add` will take it.
pub fn part_form(p: &Part) -> String {
    let on = match &p.raw["on"] {
        Value::Null => String::new(),
        Value::String(s) => format!(" on {s}"),
        other => format!(" on {}", jsonc::compact(other)),
    };
    let mut line = format!("{} = {}{on}", p.id, p.is);
    for key in ["drives", "senses", "feeds_from", "run"] {
        if let Some(x) = p.raw[key].as_str() {
            line += &format!(" {key}={x}");
        }
    }
    for (k, x) in p.raw["set"].as_object().into_iter().flatten() {
        line += &format!(" {k}={x}");
    }
    line
}

/// The parts the file keeps disabled, each resolved as if it alone were enabled again (its pins
/// are what a section that needs it points at). One that would not fit any more is left out.
pub fn ghosts(doc: &jsonc::Doc, defs: &Defs) -> Vec<Part> {
    let mut out = Vec::new();
    for (id, p) in doc.value["parts"].as_object().into_iter().flatten() {
        if p["enabled"] != false {
            continue;
        }
        let mut with = doc.clone();
        if let Some(o) = with.value["parts"][id].as_object_mut() {
            o.remove("enabled");
        }
        if let (Some(m), _) = super::read(&with, defs) {
            out.extend(m.part(id).cloned());
        }
    }
    out
}

struct Check<'a> {
    m: &'a Machine,
    doc: &'a jsonc::Doc,
    defs: &'a Defs,
    cfg: &'a Cfg,
    ghosts: &'a [Part],
    /// the configuration's chips: Klipper's name -> the machine's chip (None: not one of the machine's)
    mcus: IndexMap<String, Option<usize>>,
    /// (chip, pin) -> the parts on it: (index, signal)
    on: HashMap<(usize, String), Vec<(usize, String)>>,
    ghost_on: HashMap<(usize, String), Vec<(usize, String)>>,
    /// pins a board says are wired to something the runtime does not model
    unmodelled: HashMap<(usize, String), String>,
    /// the ends of the plain lines between chips (`Machine::wires`): a pin -> the line's other end
    lines: HashMap<(usize, String), (usize, String)>,
    /// parts read at the far end of a line ("via"): the part -> that pin
    via: HashMap<usize, (usize, String)>,
    /// pins some section mentions
    mentioned: HashSet<(usize, String)>,
    /// the configuration's own names for pins ([board_pins NAME] aliases: Z_STEP=PJ8): (Klipper's chip name, alias) -> the pin
    aliases: HashMap<(String, String), String>,
    out: Report,
}

impl Check<'_> {
    fn chip_text(&self, chip: usize) -> String {
        self.m.chips[chip].id.clone()
    }

    /// "PC5 (main.TH0)": a part's signal as a person finds it.
    fn place(&self, p: &Part, signal: &str) -> String {
        let pin = p.signals.get(signal).map(|x| x.pin.clone()).unwrap_or_else(|| "?".into());
        match &p.raw["on"] {
            Value::String(s) => format!("{pin} ({s})"),
            _ => pin,
        }
    }

    fn form(&self, p: &Part, disabled: bool) -> String {
        let line = self.doc.line(&format!("parts.{}", p.id)).map(|l| format!("   ({}:{l})", crate::hw::FILE)).unwrap_or_default();
        format!("{}{}{line}", part_form(p), if disabled { " DISABLED" } else { "" })
    }

    fn find(
        &mut self,
        class: Class,
        key: String,
        says: String,
        at: Option<&Val>,
        what: String,
        part: Option<(&Part, bool)>,
    ) -> &mut Finding {
        let part_form = part.map(|(p, d)| self.form(p, d));
        self.out.findings.push(Finding {
            class,
            key: format!("{}:{}", class.word(), key.replace(' ', "/")),
            says,
            at: at.map(|v| (v.file.clone(), v.line)),
            what,
            hints: Vec::new(),
            part: part.map(|(p, _)| p.id.clone()),
            part_form,
            fix: None,
            acked: false,
        });
        self.out.findings.last_mut().unwrap()
    }

    /// The file's `"boxes"` against the configuration's [box] (and a K3's [cut]): the filament switch the boxes
    /// feed, and the pin of the switch at the cutter. `fix` writes the configuration's into the file.
    fn boxes(&mut self) {
        let cfg = self.cfg;
        let has = self.m.boxes.clone().unwrap_or_default();
        if let Some(val) = cfg.get("box", "filament_sensor") {
            let name = val.text.trim().to_string();
            let section = format!("filament_switch_sensor {name}");
            let wants = self.m.parts.iter().find(|p| p.rule == "filament-switch" && p.cfg == section).map(|p| p.id.clone());
            // (a file that names no switch has the boxes feed the machine's first one)
            let first = self
                .m
                .parts
                .iter()
                .find(|p| p.rule == "filament-switch" && p.params.get("present") == Some(&json!("low")))
                .map(|p| p.id.clone());
            match (wants, &has.feeds) {
                (Some(w), Some(h)) if w == *h => self.out.ok += 1,
                (Some(w), None) if Some(&w) == first.as_ref() => self.out.ok += 1,
                (Some(w), h) => {
                    let what = match h {
                        Some(h) => format!("the hardware file has the filament boxes feeding {h} (\"boxes\": \"feeds\"), and the configuration has them feeding {w}: with boxes fitted, the simulated filament arrives at {h} and the firmware waits for it at {w}"),
                        None => format!("the hardware file does not say which filament switch the boxes feed (\"boxes\": \"feeds\"), and the configuration says {w}: with boxes fitted, the simulated filament arrives at the machine's first filament switch"),
                    };
                    self.find(
                        Class::Wrong,
                        format!("box.filament_sensor={name}"),
                        format!("[box] filament_sensor {name}"),
                        Some(val),
                        what,
                        None,
                    )
                    .fix = Some(Fix {
                        say: format!("the boxes feed {w} (\"boxes\": \"feeds\")"),
                        edits: vec![("boxes.feeds".to_string(), json!(w))],
                    });
                }
                // (a switch the machine does not have: the pin check says what there is to say of it)
                (None, _) => {}
            }
        }
        for section in ["box", "cut"] {
            let Some(val) = cfg.get(section, "switch_pin") else { continue };
            let Some(mut r) = pin_refs(&val.text).into_iter().next() else { continue };
            if let Some(pin) = self.aliases.get(&(r.chip.clone(), r.pin.clone())) {
                r.pin = pin.clone();
            }
            let Some(Some(chip)) = self.mcus.get(&r.chip).copied() else { break };
            let wants = super::Pin { chip, pin: r.pin.clone() };
            if has.cutter_switch.as_ref() == Some(&wants) {
                self.out.ok += 1;
                break;
            }
            let written = super::boxes::pin_written(self.m, &wants);
            let what = match &has.cutter_switch {
                Some(h) => format!("the hardware file has the cutter's switch on {} (\"boxes\": \"cutter_switch\"), and the configuration reads it on {}:{}: with boxes fitted, the simulated switch changes a pin the firmware does not read", super::boxes::pin_written(self.m, h), r.chip, r.pin),
                None => format!("the hardware file does not say where the cutter's switch is (\"boxes\": \"cutter_switch\"), and the configuration reads it on {}:{}: with boxes fitted, the firmware never sees the cutter's switch change", r.chip, r.pin),
            };
            self.find(
                Class::Wrong,
                format!("{section}.switch_pin={}:{}", r.chip, r.pin),
                format!("[{section}] switch_pin {}", val.text.trim()),
                Some(val),
                what,
                None,
            )
            .fix = Some(Fix {
                say: format!("the cutter's switch is on {written} (\"boxes\": \"cutter_switch\")"),
                edits: vec![("boxes.cutter_switch".to_string(), json!(written))],
            });
            break;
        }
    }

    /// Where a part with one signal would be written to sit on a pin: the connector of its kind
    /// that has that pin, else the raw pin.
    fn where_is(&self, p: &Part, chip: usize, pin: &str) -> Option<String> {
        let ty = self.defs.get("devices", &p.is)?;
        if ty["netlist"]["signals"].as_array().map(Vec::len) != Some(1) {
            return None;
        }
        let c = &self.m.chips[chip];
        let def = self.defs.board(&self.doc.value["boards"][&c.board])?;
        let wanted = format!("{}.{pin}", c.id);
        for (name, conn) in def["connectors"].as_object().into_iter().flatten() {
            let signals = conn["signals"].as_object();
            if conn["type"] == ty["netlist"]["plugs"] && signals.is_some_and(|s| s.len() == 1 && s.values().any(|v| v == &json!(wanted))) {
                return Some(format!("{}.{name}", c.board));
            }
        }
        Some(format!("{}.{}.{pin}", c.board, c.id))
    }

    /// A section points at the pin of a part the file keeps disabled.
    fn disabled(&mut self, ghost: (usize, String), tail: String, says: String, val: &Val, pin: &str, direction: &str) {
        let (g, signal) = ghost;
        let p = self.ghosts[g].clone();
        let effect = match direction {
            "in" => "the firmware will read a constant level there",
            "out" => "the firmware will drive a line with nothing on it",
            _ => "the firmware will find nothing there",
        };
        let line = self.doc.line(&format!("parts.{}.enabled", p.id)).map(|l| format!(", {}:{l}", crate::hw::FILE)).unwrap_or_default();
        let id = p.id.clone();
        let f = self.find(
            Class::Disabled,
            tail,
            says,
            Some(val),
            format!("needs {id}'s {signal} line on {pin}, and {id} is disabled in the hardware file (\"enabled\": false{line}): {effect}"),
            Some((&p, true)),
        );
        f.fix = Some(Fix { say: format!("enables {id} again"), edits: vec![(format!("parts.{id}.enabled"), json!(true))] });
    }

    /// A software SPI line of a section ([tmc2240 stepper_x] spi_software_sclk_pin, [extruder] spi_software_mosi_pin
    /// of a MAX6675) that has no part on its pin: the bus of the section's own device, which its select line (cs)
    /// finds on the same chip. The hardware file carries a driver's select line but not its bus lines, and a
    /// device without such a line (nothing is sent to a MAX6675) leaves that line of the bus unconnected: both
    /// are fine. A device that has the line on another pin: Err (the part, its line). None: not a software SPI
    /// line, or no device of the section selected on that chip.
    fn soft_spi(&self, owner: &str, chip: usize, key: &str) -> Option<Result<(), (Part, &'static str)>> {
        let line = match key {
            "spi_software_sclk_pin" => "clk",
            "spi_software_mosi_pin" => "mosi",
            "spi_software_miso_pin" => "miso",
            _ => return None,
        };
        let p = self.m.parts.iter().find(|p| p.cfg == owner && p.signals.get("cs").is_some_and(|cs| cs.chip == chip))?;
        match p.signals.get(line) {
            None => Some(Ok(())),
            Some(_) => Some(Err((p.clone(), line))),
        }
    }

    /// One pin of one key.
    #[expect(clippy::too_many_arguments, reason = "what its one caller knows about the pin; a struct for them would be built only there")]
    fn pin(&mut self, section: &str, key: &str, val: &Val, r: &PinRef, spec: Option<&Value>, owner: &str, untabled: &mut Vec<String>) {
        let Some(chip) = self.mcus.get(&r.chip) else { return }; // a virtual pin (probe:z_virtual_endstop): Klipper's own
        let Some(chip) = *chip else {
            // a chip of the configuration that is not one of the machine's: the host process's are not checked
            let sec = if r.chip == "mcu" { "mcu".to_string() } else { format!("mcu {}", r.chip) };
            if is_host(self.cfg, &sec) {
                self.out.host += 1;
            }
            return;
        };
        let family = self.m.chips[chip].family.clone();
        let written = format!(
            "{}{}",
            if r.inverted { "!" } else { "" },
            if r.chip == "mcu" { r.pin.clone() } else { format!("{}:{}", r.chip, r.pin) }
        );
        let says = format!("[{section}] {key} {written}");
        let tail = format!("{section}.{key}:{}.{}", self.chip_text(chip), r.pin);
        // (Creality's [creality_extra_endstop] takes the word None for "no further end switch": the CFS-C line's
        // stock configuration has three, and the printer starts)
        if r.pin == "None" && section == "creality_extra_endstop" {
            return;
        }
        // (a SoC's own core - the SPARKX i8's own board: the library does not list its pins, any is taken)
        if !self.m.chips[chip].core && !library::chip_has_pin(&family, &r.pin) {
            self.find(
                Class::NoStart,
                tail,
                says,
                Some(val),
                format!("a {family} has no pin {}: Klipper will stop with an error at its start", r.pin),
                None,
            );
            return;
        }
        let at = (chip, r.pin.clone());
        self.mentioned.insert(at.clone());
        let here: Vec<(usize, String)> = self.on.get(&at).cloned().unwrap_or_default();
        let ghost = self.ghost_on.get(&at).and_then(|g| g.first()).cloned();
        let Some(spec) = spec else {
            // the generic rule: is something there?
            if !here.is_empty() || self.unmodelled.contains_key(&at) {
                self.out.ok += 1;
                if !here.is_empty() && !untabled.contains(&r.pin) {
                    untabled.push(r.pin.clone());
                }
            } else if let Some(g) = ghost {
                self.disabled(g, tail, says, val, &r.pin, "");
            } else if let Some(bus) = self.soft_spi(owner, chip, key) {
                match bus {
                    Ok(()) => self.out.ok += 1,
                    Err((p, line)) => {
                        let what = format!("{}'s {line} line is on {} in the hardware file", p.id, self.place(&p, line));
                        self.find(Class::Wrong, tail, says, Some(val), what, Some((&p, false)));
                    }
                }
            } else {
                self.find(
                    Class::Nothing,
                    tail,
                    says,
                    Some(val),
                    format!("nothing is connected to {} of chip {} in the hardware file", r.pin, self.chip_text(chip)),
                    None,
                );
            }
            return;
        };
        let (rule, signal) = (spec["rule"].as_str().unwrap_or(""), spec["signal"].as_str().unwrap_or(""));
        let direction = spec["dir"].as_str().unwrap_or("");
        if rule == "line" {
            // one end of a line to another chip: is there such a net, and does it end where the section's other key says?
            let other_key = spec["other"].as_str().unwrap_or("");
            let partner = self
                .cfg
                .get(section, other_key)
                .and_then(|v| pin_refs(&v.text).into_iter().next())
                .and_then(|o| Some(((*self.mcus.get(&o.chip)?)?, o.pin)));
            match (self.lines.get(&at).cloned(), partner) {
                (Some(far), Some(p)) if far != p => {
                    self.find(Class::Wrong, tail, says, Some(val), format!("the firmware takes this line to end on {} of chip {} ([{section}] {other_key}); in the hardware file it ends on {} of chip {} (\"nets\"): the firmware's test of the line will fail",
                                                                           p.1, self.chip_text(p.0), far.1, self.chip_text(far.0)), None);
                }
                (Some(_), _) => self.out.ok += 1,
                (None, _) if self.unmodelled.contains_key(&at) => self.out.ok += 1,
                (None, _) => {
                    self.find(Class::Nothing, tail, says, Some(val), format!("expects a line from {} of chip {} to another chip; the hardware file has no such net (\"nets\": a join of two \"line\" connectors): the firmware's test of the line will fail",
                                                                             r.pin, self.chip_text(chip)), None);
                }
            }
            return;
        }
        // (a key may be content with parts of other rules too - "also": a [temperature_sensor] that reads something
        // else than a thermistor through an analogue input)
        let is_rule = |p: &Part| p.rule == rule || spec["also"].as_array().is_some_and(|a| a.iter().any(|r| r == p.rule.as_str()));
        let mine: Vec<usize> = self.m.parts.iter().enumerate().filter(|(_, p)| p.cfg == owner && is_rule(p)).map(|(i, _)| i).collect();
        let fits: Vec<&(usize, String)> = here.iter().filter(|(i, s)| is_rule(&self.m.parts[*i]) && s == signal).collect();
        let right = fits.iter().find(|(i, _)| mine.contains(i)).or_else(|| fits.first().filter(|_| mine.is_empty())).map(|(i, _)| *i);
        if let Some(i) = right {
            // the right part on the right pin: does the "!" agree?
            let p = self.m.parts[i].clone();
            let inv = &spec["inverted"];
            let machine_inverted = match (inv["param"].as_str(), inv["connector"].as_str()) {
                (Some(param), _) => Some(p.params.get(param) == Some(&inv["is"])),
                (_, Some(c)) => Some(p.connector[c] == inv["is"]),
                _ => None,
            };
            // (an end switch whose pin an [hd_home X|Y] shares - [duplicate_pin_override], the Creator 5's X: a shared
            // pin is read with its first user's polarity, and Kalico sets up hd_home first; that section's own key
            // is the one compared)
            let others = key == "endstop_pin"
                && self.cfg.sections.contains_key("duplicate_pin_override")
                && self.cfg.sections.iter().any(|(s, sec)| {
                    kind_of(s).0 == "hd_home"
                        && sec.keys.get("pin").is_some_and(|v| pin_refs(&v.text).iter().any(|o| o.chip == r.chip && o.pin == r.pin))
                });
            match machine_inverted {
                Some(mi) if mi != r.inverted && !others => {
                    let means = inv["means"].as_str().unwrap_or("it will act the other way round");
                    let (what, fix) = match inv["param"].as_str() {
                        Some(param) => {
                            let now = p.params.get(param).cloned().unwrap_or(Value::Null);
                            let other = if now == inv["is"] { inv["else"].clone() } else { inv["is"].clone() };
                            (
                                format!(
                                    "the configuration {} this line; the hardware file's {} has {param} {now}, which goes with {}: {means}",
                                    if r.inverted { "inverts (\"!\")" } else { "does not invert (no \"!\")" },
                                    p.id,
                                    if mi { "a \"!\"" } else { "no \"!\"" }
                                ),
                                Some(Fix {
                                    say: format!("sets {}'s {param} to {other}", p.id),
                                    edits: vec![(format!("parts.{}.set.{param}", p.id), other)],
                                }),
                            )
                        }
                        None => (
                            format!(
                                "the configuration {} this line; the board's connector for {} is active {}: {means}",
                                if r.inverted { "inverts (\"!\")" } else { "does not invert (no \"!\")" },
                                p.id,
                                if mi { "low, which goes with a \"!\"" } else { "high, which goes with no \"!\"" }
                            ),
                            None,
                        ),
                    };
                    let f = self.find(Class::Wrong, format!("{tail}:polarity"), says, Some(val), what, Some((&p, false)));
                    f.fix = fix;
                }
                _ => self.out.ok += 1,
            }
            return;
        }
        if let Some((i, _)) = fits.first() {
            // the right kind of part, but another section's
            let (p, own) = (self.m.parts[*i].clone(), self.m.parts[mine[0]].clone());
            let f = self.find(
                Class::Wrong,
                tail,
                says,
                Some(val),
                format!(
                    "{} is {}'s {signal} ([{}]'s part); [{section}]'s own is {}, on {}",
                    r.pin,
                    p.id,
                    p.cfg,
                    own.id,
                    self.place(&own, signal)
                ),
                Some((&own, false)),
            );
            f.hints.push(format!("printer.cfg's [{section}] would act on {}, not on {}", p.id, own.id));
            return;
        }
        if let Some((i, s)) = here.first() {
            if spec["any"] == true {
                self.out.ok += 1;
                return;
            }
            // (an end the section's own part gives otherwise: the K3's X and Y are homed by their motors' own stall
            // bits - [stepper_x] endstop_pin PJ7, which the chip reads where a pin would be - and its [extruder]'s
            // end is the nozzle changer's clamp switch, which the extruder's motor works)
            if key == "endstop_pin"
                && here.iter().any(|(i, s)| {
                    let p = &self.m.parts[*i];
                    p.cfg == owner && ((p.rule == "motor" && s == "stall") || (p.rule == "switch" && s == "signal"))
                })
            {
                self.out.ok += 1;
                return;
            }
            // (a thermocouple converter in the thermistor's place: the section's sensor_pin is its select line)
            if key == "sensor_pin"
                && here.iter().any(|(i, s)| self.m.parts[*i].rule == "thermistor" && self.m.parts[*i].cfg == owner && s == "cs")
            {
                self.out.ok += 1;
                return;
            }
            let p = self.m.parts[*i].clone();
            let what = format!("expects {}'s {signal} line; {} is {}'s {s} ({})", noun(rule), r.pin, p.id, self.place(&p, s));
            let own = mine.first().map(|i| self.m.parts[*i].clone());
            let f = self.find(Class::Wrong, tail, says, Some(val), what, Some((&p, false)));
            if let Some(own) = own {
                f.hints.push(format!(
                    "[{section}]'s own part, {}, is on {}",
                    own.id,
                    own.signals.get(signal).map(|x| x.pin.clone()).unwrap_or_default()
                ));
            }
            return;
        }
        if let Some(g) = ghost {
            self.disabled(g, tail, says, val, &r.pin, direction);
            return;
        }
        if let Some(i) = mine.first().filter(|i| self.m.parts[**i].signals.contains_key(signal)) {
            // the section's part is elsewhere
            let own = self.m.parts[*i].clone();
            let to = self.where_is(&own, chip, &r.pin);
            let f = self.find(
                Class::Wrong,
                tail,
                says,
                Some(val),
                format!(
                    "expects {}'s {signal} line on {}; the hardware file has it on {}, and nothing on {}",
                    own.id,
                    r.pin,
                    self.place(&own, signal),
                    r.pin
                ),
                Some((&own, false)),
            );
            if let Some(to) = to {
                f.fix = Some(Fix { say: format!("moves {} to {to}", own.id), edits: vec![(format!("parts.{}.on", own.id), json!(to))] });
            }
            return;
        }
        if self.unmodelled.contains_key(&at) {
            self.out.ok += 1;
            return;
        }
        let effect = match direction {
            "in" => "an input: the firmware will read a constant level",
            "out" => "an output: harmless, it drives nothing",
            _ => "the firmware will find nothing there",
        };
        self.find(
            Class::Nothing,
            tail,
            says,
            Some(val),
            format!(
                "expects {}'s {signal} line; nothing is connected to {} of chip {} in the hardware file ({effect})",
                noun(rule),
                r.pin,
                self.chip_text(chip)
            ),
            None,
        );
    }

    /// The figures of a section that the machine has too.
    fn figures(&mut self, section: &str, owner: &str, checks: &[&str]) {
        let cfg = self.cfg;
        let part = |me: &Self, rule: &str| me.m.parts.iter().find(|p| p.cfg == owner && p.rule == rule).cloned();
        let motor = part(self, "motor");
        let joint = motor.as_ref().and_then(|p| p.raw["drives"].as_str()).map(str::to_string);
        // a joint's mm a turn that the machine reads from the configuration at each start ("calibration": the K1 Max's
        // CFS-C firmware changes its configuration between 40 and 72 itself) is the configuration's: listed, not compared
        let calibrated = joint.as_ref().is_some_and(|j| {
            self.m
                .calibration
                .iter()
                .any(|c| c.sets == format!("mechanics.joints.{j}.mm_per_rev") && c.section == section && c.key == "rotation_distance")
        });
        if let (true, Some(p), Some(j), Some(rd)) =
            (checks.contains(&"steps") && !calibrated, &motor, &joint, cfg.number(section, "rotation_distance"))
        {
            // steps per mm: Klipper's full_steps_per_rotation x microsteps x gear / rotation_distance
            let val = cfg.get(section, "rotation_distance").unwrap();
            let gear: f64 = cfg
                .get(section, "gear_ratio")
                .map(|g| {
                    g.text
                        .split(',')
                        .filter_map(|pair| {
                            let (a, b) = pair.split_once(':')?;
                            Some(a.trim().parse::<f64>().ok()? / b.trim().parse::<f64>().ok()?)
                        })
                        .product()
                })
                .unwrap_or(1.0);
            let full = cfg.number(section, "full_steps_per_rotation").unwrap_or(200.0);
            let micro = cfg.number(section, "microsteps").unwrap_or(16.0);
            let (spr, mm) = (
                p.params.get("steps_per_rev").and_then(Value::as_f64).unwrap_or(200.0),
                self.m.mechanics["joints"][j]["mm_per_rev"].as_f64().unwrap_or(0.0),
            );
            let (theirs, ours) = (full * micro * gear / rd, spr * micro / mm);
            if mm > 0.0 && (theirs - ours).abs() > 1e-6 * ours.abs().max(1.0) {
                let fix = (full == spr).then(|| {
                    let new = rd / gear;
                    Fix {
                        say: format!("sets the {j} joint's mm_per_rev to {new}"),
                        edits: vec![(format!("mechanics.joints.{j}.mm_per_rev"), json!(new))],
                    }
                });
                let f = self.find(Class::Wrong, format!("{section}.rotation_distance={}", val.text), format!("[{section}] rotation_distance {}", val.text), Some(val),
                                  format!("gives {theirs:.2} steps/mm (at {micro} microsteps); the hardware file's {j} joint moves {mm} mm a turn of {} ({ours:.2} steps/mm): moves will be {:.1}% of what the firmware thinks", p.id, 100.0 * theirs / ours),
                                  Some((p, false)));
                f.fix = fix;
            } else {
                self.out.ok += 1;
            }
        }
        if let (true, Some(j)) = (checks.contains(&"range"), &joint) {
            let range = self.m.mechanics["joints"][j]["range"].clone();
            for (key, index, beyond) in [("position_min", 0, -1.0), ("position_max", 1, 1.0)] {
                let (Some(v), Some(end)) = (cfg.number(section, key), range[index].as_f64()) else { continue };
                let val = cfg.get(section, key).unwrap();
                if (v - end) * beyond > 1e-6 {
                    let f = self.find(Class::Wrong, format!("{section}.{key}={}", val.text), format!("[{section}] {key} {}", val.text), Some(val),
                                      format!("the firmware allows moves to {v}; the hardware file's {j} joint ends at {end} (\"range\"): the simulated machine stops there and the firmware does not know"), None);
                    f.fix = Some(Fix {
                        say: format!("sets the {j} joint's range to reach {v}"),
                        edits: vec![(format!("mechanics.joints.{j}.range[{index}]"), json!(v))],
                    });
                } else {
                    self.out.ok += 1;
                }
            }
        }
        if checks.contains(&"endstop") {
            let virtual_stop =
                cfg.get(section, "endstop_pin").is_some_and(|v| pin_refs(&v.text).iter().any(|r| !self.mcus.contains_key(&r.chip)));
            if let (false, Some(sw), Some(v)) = (virtual_stop, part(self, "endstop"), cfg.number(section, "position_endstop")) {
                let val = cfg.get(section, "position_endstop").unwrap();
                let pos = sw.raw["at"]["pos"].as_f64().unwrap_or(0.0);
                if (v - pos).abs() > 1e-6 {
                    let f = self.find(Class::Wrong, format!("{section}.position_endstop={}", val.text), format!("[{section}] position_endstop {}", val.text), Some(val),
                                      format!("the firmware takes the switch to be at {v}; the hardware file has {} at {pos}: every position will be off by {}", sw.id, v - pos), Some((&sw, false)));
                    f.fix = Some(Fix { say: format!("puts {} at {v}", sw.id), edits: vec![(format!("parts.{}.at.pos", sw.id), json!(v))] });
                } else {
                    self.out.ok += 1;
                }
            }
        }
        if let (true, Some(t), Some(val)) = (checks.contains(&"sensor_type"), part(self, "thermistor"), cfg.get(section, "sensor_type")) {
            let names: Vec<&str> = table()["sensor_types"][&t.is].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
            if names.is_empty() || names.contains(&val.text.trim()) {
                self.out.ok += 1;
            } else {
                // a type of the library that Klipper calls so, if there is one
                let other = table()["sensor_types"]
                    .as_object()
                    .into_iter()
                    .flatten()
                    .find(|(_, n)| n.as_array().is_some_and(|n| n.iter().any(|x| x == val.text.trim())))
                    .map(|(k, _)| k.clone());
                let f = self.find(Class::Wrong, format!("{section}.sensor_type={}", val.text.trim()), format!("[{section}] sensor_type {}", val.text.trim()), Some(val),
                                  format!("the firmware reads the thermistor as \"{}\"; the hardware file's {} is a {} (Klipper's \"{}\"): the temperature will read wrong", val.text.trim(), t.id, t.is, names.join("\" or \"")), Some((&t, false)));
                if let Some(other) = other {
                    f.fix =
                        Some(Fix { say: format!("makes {} a {other}", t.id), edits: vec![(format!("parts.{}.is", t.id), json!(other))] });
                }
            }
        }
        if let (true, Some(j), Some(val)) =
            (checks.contains(&"sensorless"), joint.as_ref().filter(|j| *j == "x" || *j == "y"), cfg.get(section, "endstop_pin"))
        {
            // homing against the frame (endstop_pin: tmc2209_stepper_x:virtual_endstop): the joint must have a frame to meet
            let stall = pin_refs(&val.text).iter().any(|r| r.chip.starts_with("tmc") && r.pin.contains("virtual_endstop"));
            if stall && self.m.mechanics["joints"][j]["hard_stops"] != true {
                let f = self.find(Class::Wrong, format!("{section}.endstop_pin={}", val.text.trim()), format!("[{section}] endstop_pin {}", val.text.trim()), Some(val),
                                  format!("the firmware homes this axis by running it against the frame until its driver says \"stalled\"; the hardware file's {j} joint has no frame to meet (no \"hard_stops\": true with the range the frame allows): the homing will not end"), None);
                f.fix = Some(Fix {
                    say: format!("gives the {j} joint hard stops at the ends of its range"),
                    edits: vec![(format!("mechanics.joints.{j}.hard_stops"), json!(true))],
                });
            } else if stall {
                self.out.ok += 1;
            }
        }
        if let (true, Some(a)) = (checks.contains(&"axes_map"), part(self, "accel")) {
            // how the accelerometer sits: Klipper's axes_map against the part's
            let sec = &cfg.sections[section];
            let at = cfg.get(section, "axes_map").cloned().unwrap_or(Val { text: "x,y,z".into(), file: sec.file.clone(), line: sec.line });
            let plain = |t: &str| t.split(',').map(str::trim).collect::<Vec<_>>().join(",");
            let (theirs, ours) = (plain(&at.text), plain(a.params.get("axes_map").and_then(Value::as_str).unwrap_or("x,y,z")));
            if theirs == ours {
                self.out.ok += 1;
            } else {
                let f = self.find(Class::Wrong, format!("{section}.axes_map={theirs}"), format!("[{section}] axes_map {theirs}"), Some(&at),
                                  format!("the firmware takes the chip to sit as \"{theirs}\"; the hardware file's {} sits as \"{ours}\" (its axes_map): the firmware will take one axis's shaking for another's", a.id), Some((&a, false)));
                f.fix = Some(Fix {
                    say: format!("sets {}'s axes_map to {theirs}", a.id),
                    edits: vec![(format!("parts.{}.set.axes_map", a.id), json!(theirs))],
                });
            }
        }
        if let (true, Some(p)) = (checks.contains(&"driver"), &motor) {
            let (kind, _) = kind_of(section);
            let expected: Vec<&str> = table()["drivers"][kind].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
            let sec = &cfg.sections[section];
            let at = Val { text: String::new(), file: sec.file.clone(), line: sec.line };
            match &p.driver {
                Some(d) if d.interface == "none" => {
                    self.find(Class::NoStart, format!("{section}:driver"), format!("[{section}]"), Some(&at),
                              format!("the firmware talks to a {kind} for {}; its driver on the board ({}) is a {} with no line to talk over: Klipper will get no answer and stop", p.id, d.id, d.is), Some((p, false)));
                }
                Some(d) if !expected.is_empty() && !expected.contains(&d.is.as_str()) => {
                    self.find(
                        Class::Wrong,
                        format!("{section}:driver"),
                        format!("[{section}]"),
                        Some(&at),
                        format!(
                            "the firmware takes {}'s driver for a {kind}; on the board ({}) it is a {}: its registers are another driver's",
                            p.id, d.id, d.is
                        ),
                        Some((p, false)),
                    );
                }
                Some(d) => {
                    self.out.ok += 1;
                    if let Some(ours) = d.params.get("address").and_then(Value::as_i64) {
                        self.address(section, p, d, ours);
                    }
                }
                None => {}
            }
        }
    }

    /// A driver strapped to an address answers only requests sent to it; Klipper sends the section's
    /// `uart_address` (0 where it has none). Another address: no answer at all, or another motor's driver answers.
    fn address(&mut self, section: &str, p: &Part, d: &Driver, ours: i64) {
        let cfg = self.cfg;
        let said = cfg.get(section, "uart_address");
        let theirs = match said.map(|v| v.text.trim().parse::<i64>()) {
            None => 0,
            Some(Ok(a)) => a,
            // (not a number: Klipper's own error at start-up, not the machine's)
            Some(Err(_)) => return,
        };
        if theirs == ours {
            self.out.ok += 1;
            return;
        }
        let sec = &cfg.sections[section];
        let at = said.cloned().unwrap_or(Val { text: String::new(), file: sec.file.clone(), line: sec.line });
        // the driver that has that address on the same line, if any
        let line = p.signals.get("uart");
        let other = self
            .m
            .parts
            .iter()
            .find(|o| {
                o.id != p.id
                    && line.is_some_and(|l| o.signals.get("uart").is_some_and(|ol| (ol.chip, &ol.pin) == (l.chip, &l.pin)))
                    && o.driver.as_ref().and_then(|od| od.params.get("address")).and_then(Value::as_i64) == Some(theirs)
            })
            .map(|o| o.id.clone());
        let asks = if said.is_some() {
            format!("the firmware talks to {}'s driver at address {theirs}", p.id)
        } else {
            format!("the firmware talks to {}'s driver at address 0 (the section has no uart_address)", p.id)
        };
        let (class, what) = match &other {
            Some(o) => (
                Class::Wrong,
                format!("{asks}; on the board ({}) it has address {ours}, and {theirs} is {o}'s driver: the firmware will set up {o}'s driver as {}'s", d.id, p.id),
            ),
            None => (
                Class::NoStart,
                format!("{asks}; on the board ({}) it has address {ours}: no driver answers at {theirs}, and Klipper stops", d.id),
            ),
        };
        let says = if said.is_some() { format!("[{section}] uart_address {theirs}") } else { format!("[{section}]") };
        let f = self.find(class, format!("{section}.uart_address={theirs}"), says, Some(&at), what, Some((p, false)));
        // the printer's own word on its driver ("driver": {"set": {"address": N}}, beside an "is" where it has one)
        f.fix = Some(Fix {
            say: format!("gives {}'s driver address {theirs}", p.id),
            edits: vec![(format!("parts.{}.driver.set.address", p.id), json!(theirs))],
        });
    }
}

/// Is this [mcu ...] section Klipper's process on the printer's own computer?
fn is_host(cfg: &Cfg, section: &str) -> bool {
    cfg.get(section, "serial").is_some_and(|s| s.text.contains("klipper_host_mcu"))
}

/// The check: a machine (with the parts its file keeps disabled, `ghosts`) against a configuration.
pub fn check(m: &Machine, doc: &jsonc::Doc, defs: &Defs, ghosts: &[Part], cfg: &Cfg, source: &str) -> Report {
    let mut c = Check {
        m,
        doc,
        defs,
        cfg,
        ghosts,
        mcus: IndexMap::new(),
        on: HashMap::new(),
        ghost_on: HashMap::new(),
        unmodelled: HashMap::new(),
        lines: HashMap::new(),
        mentioned: HashSet::new(),
        aliases: HashMap::new(),
        via: HashMap::new(),
        out: Report { source: source.to_string(), files: cfg.files.clone(), ..Report::default() },
    };
    for (i, p) in m.parts.iter().enumerate() {
        for (signal, pin) in &p.signals {
            c.on.entry((pin.chip, pin.pin.clone())).or_default().push((i, signal.clone()));
        }
    }
    for w in &m.wires {
        c.lines.insert((w.a.chip, w.a.pin.clone()), (w.b.chip, w.b.pin.clone()));
        c.lines.insert((w.b.chip, w.b.pin.clone()), (w.a.chip, w.a.pin.clone()));
        // a part its chip copies onto a line ("via": that end of the line - the Hi's X switch on the tool head): the
        // firmware reads it at the line's other end
        for (i, p) in m.parts.iter().enumerate() {
            for (near, far) in [(0, &w.b), (1, &w.a)] {
                if p.raw["via"] == json!(w.ends[near]) {
                    c.on.entry((far.chip, far.pin.clone())).or_default().push((i, "signal".to_string()));
                    c.via.insert(i, (far.chip, far.pin.clone()));
                }
            }
        }
    }
    for (i, p) in ghosts.iter().enumerate() {
        for (signal, pin) in p.signals.iter().filter(|(s, _)| *s != "en") {
            c.ghost_on.entry((pin.chip, pin.pin.clone())).or_default().push((i, signal.clone()));
        }
    }
    for (id, b) in doc.value["boards"].as_object().into_iter().flatten() {
        let Some(def) = defs.board(b) else { continue };
        for (pin, what) in def["unmodelled"].as_object().into_iter().flatten() {
            if let Some((chip, pin)) = pin.split_once('.') {
                if let Some(i) = m.chips.iter().position(|c| &c.board == id && (c.id == chip || c.def == chip)) {
                    c.unmodelled.insert((i, pin.to_string()), what.as_str().unwrap_or("").to_string());
                }
            }
        }
    }

    // (the pin of the cutter's switch that the file's "boxes" names: simulated with the filament boxes, not a part)
    if let Some(pin) = m.boxes.as_ref().and_then(|b| b.cutter_switch.as_ref()) {
        c.unmodelled.entry((pin.chip, pin.pin.clone())).or_insert_with(|| "the switch at the filament cutter (\"boxes\")".to_string());
    }
    // ---- the chips: where the configuration expects each, and where the machine has it
    for (section, sec) in &cfg.sections {
        let (kind, rest) = kind_of(section);
        if kind != "mcu" {
            continue;
        }
        let name = if rest.is_empty() { "mcu" } else { rest };
        let chip = chip_named(m, name);
        c.mcus.insert(name.to_string(), chip);
        let serial = sec.keys.get("serial").or_else(|| sec.keys.get("canbus_uuid"));
        match (chip, serial) {
            // a chip on a CAN bus: Klipper finds it by its canbus_uuid (`identity`)
            (Some(i), Some(val)) if m.chips[i].can.is_some() || sec.keys.get("serial").is_none() => {
                let has = m.chips[i].canbus_uuid.clone().unwrap_or_default();
                let wants = val.text.trim().to_ascii_lowercase();
                if m.chips[i].can.is_some() && sec.keys.get("serial").is_none() && has == wants {
                    c.out.ok += 1;
                } else if m.chips[i].can.is_some() && sec.keys.get("serial").is_none() {
                    c.find(Class::NoStart, format!("{section}.canbus_uuid={wants}"), format!("[{section}] canbus_uuid {wants}"), Some(val),
                           format!("the hardware file has chip {} on its CAN bus as {has} (\"canbus_uuid\" beside the chip): Klipper will not find it as {wants}", m.chips[i].id), None);
                } else if m.chips[i].can.is_some() {
                    c.find(Class::NoStart, format!("{section}.serial={}", val.text.trim()), format!("[{section}] serial {}", val.text.trim()), Some(val),
                           format!("the hardware file has chip {} on a CAN bus (its net has \"can\"), canbus_uuid {has}: Klipper will not reach it on a serial line", m.chips[i].id), None);
                } else {
                    c.find(Class::NoStart, format!("{section}.canbus_uuid={wants}"), format!("[{section}] canbus_uuid {wants}"), Some(val),
                           format!("the hardware file has chip {} on {} (its board's line to the host board, \"nets\"), not on a CAN bus: Klipper will not find it by a canbus_uuid", m.chips[i].id, m.chips[i].serial.clone().unwrap_or_default()), None);
                }
            }
            (Some(i), Some(val)) => {
                let has = m.chips[i].serial.clone().unwrap_or_default();
                if has == val.text.trim() {
                    c.out.ok += 1;
                } else {
                    c.find(Class::NoStart, format!("{section}.serial={}", val.text.trim()), format!("[{section}] serial {}", val.text.trim()), Some(val),
                           format!("the hardware file has chip {} on {has} (its board's line to the host board, \"nets\"): Klipper will not reach it on {}", m.chips[i].id, val.text.trim()), None);
                }
            }
            (None, Some(val)) if m.off.iter().any(|o| chip_in(&o.chips, name)) => {
                let o = m.off.iter().find(|o| chip_in(&o.chips, name)).unwrap();
                let line = doc.line(&o.path).map(|l| format!(", {}:{l}", crate::hw::FILE)).unwrap_or_default();
                c.find(Class::Disabled, format!("{section}.serial={}", val.text.trim()), format!("[{section}] serial {}", val.text.trim()), Some(val),
                       format!("needs chip {name}, and {} is disabled in the hardware file (\"enabled\": false{line}) with the {} part(s) on it: Klipper will wait for the chip and stop", o.name(), o.parts.len()), None)
                    .fix = Some(Fix { say: format!("enables {} again", o.name()), edits: vec![(o.path.clone(), json!(true))] });
            }
            // the chip of an eddy probe that is a part of the file (probe/btt-eddy): the probe's own, fitted with it
            (None, Some(_))
                if m.parts.iter().any(|p| p.rule == "eddy-probe" && p.params.get("chip").and_then(Value::as_str) == Some(name)) =>
            {
                c.out.ok += 1;
            }
            // an AMS behind OpenAMS's Cortex Bridge: the relay's port for it, by its uid (`crate::openams`)
            (None, Some(val)) if val.text.trim().starts_with("/dev/oams/") => {
                let wants = val.text.trim().trim_start_matches("/dev/oams/").to_ascii_lowercase();
                let ams: Vec<(String, String)> = m
                    .parts
                    .iter()
                    .filter(|p| p.rule == "ams")
                    .filter_map(|p| Some((p.id.clone(), crate::openams::uid_of_part(&p.is, &p.id, p.params.get("serial"))?)))
                    .collect();
                if ams.iter().any(|(_, uid)| *uid == wants) {
                    c.out.ok += 1;
                } else {
                    c.find(
                        Class::NoStart,
                        format!("{section}.serial={}", val.text.trim()),
                        format!("[{section}] serial {}", val.text.trim()),
                        Some(val),
                        format!(
                            "no AMS of the hardware file has the uid {wants} ({}): Klipper will wait for it and stop",
                            if ams.is_empty() {
                                "it has no AMS".to_string()
                            } else {
                                format!("its AMS: {}", ams.iter().map(|(n, u)| format!("{n} /dev/oams/{u}")).collect::<Vec<_>>().join(", "))
                            }
                        ),
                        None,
                    );
                }
            }
            (None, Some(val)) if !is_host(cfg, section) => {
                let chips: Vec<String> = m
                    .chips
                    .iter()
                    .map(|c| format!("{} on {}", c.id, c.serial.as_deref().or(c.can.as_ref().map(|_| "CAN")).unwrap_or("?")))
                    .collect();
                c.find(
                    Class::NoStart,
                    format!("{section}.serial={}", val.text.trim()),
                    format!("[{section}] serial {}", val.text.trim()),
                    Some(val),
                    format!(
                        "the hardware file has no chip \"{name}\" (its chips: {}): Klipper will wait for one and stop",
                        chips.join(", ")
                    ),
                    None,
                );
            }
            _ => {}
        }
    }
    for (i, chip) in m.chips.iter().enumerate() {
        if !c.mcus.values().any(|x| *x == Some(i)) {
            c.find(
                Class::Unused,
                format!("chip.{}", chip.id),
                String::new(),
                None,
                format!(
                    "chip {} ({}, on {}): no [mcu] section of the configuration names it",
                    chip.id,
                    chip.family,
                    chip.serial.as_deref().or(chip.can.as_ref().map(|_| "a CAN bus")).unwrap_or("?")
                ),
                None,
            )
            .part_form = Some(format!("chip {} = {} on board {}", chip.id, chip.family, chip.board));
        }
    }

    // ---- the configuration's own names for pins: [board_pins NAME] "aliases: X_STEP=PJ0, ..." for the chips of "mcu:" (the first, unless given)
    for (section, sec) in &cfg.sections {
        if kind_of(section).0 != "board_pins" {
            continue;
        }
        let chips: Vec<String> = sec
            .keys
            .get("mcu")
            .map(|v| v.text.split(',').map(|c| c.trim().to_string()).collect())
            .unwrap_or_else(|| vec!["mcu".to_string()]);
        for item in sec.keys.get("aliases").map(|v| v.text.as_str()).unwrap_or("").split([',', '\n']) {
            if let Some((alias, pin)) = item.split_once('=') {
                for chip in &chips {
                    c.aliases.insert((chip.clone(), alias.trim().to_string()), pin.trim().to_string());
                }
            }
        }
    }

    // ---- every section's pins, then its figures
    let quiet: Vec<&str> = table()["quiet"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    for (section, sec) in &cfg.sections {
        let (kind, rest) = kind_of(section);
        if quiet.contains(&kind) || kind == "mcu" {
            continue;
        }
        let spec = spec_for(section);
        let owner = if spec.is_some_and(|s| s["of"] == "rest") { rest } else { section.as_str() };
        let mut untabled = Vec::new();
        for (key, val) in &sec.keys {
            // (a key that does not end in "pin" is one where the table says it holds a pin: [motor_control] motor_x_stall)
            let key_spec = spec.map(|s| &s["keys"][key]).filter(|k| k.is_object());
            if !(key.ends_with("pin") || key.ends_with("pins") || key_spec.is_some()) || key.starts_with("variable_") {
                continue;
            }
            for (n, mut r) in pin_refs(&val.text).into_iter().enumerate() {
                // (a key with several pins, each another signal - "each": [prtouch_v3] pres_cs0_pin: clock, data)
                let key_spec = key_spec.map(|k| if k["each"].is_array() { &k["each"][n] } else { k }).filter(|k| k.is_object());
                if let Some(pin) = c.aliases.get(&(r.chip.clone(), r.pin.clone())) {
                    r.pin = pin.clone();
                }
                c.pin(section, key, val, &r, key_spec, owner, &mut untabled);
            }
        }
        if spec.is_none() && !untabled.is_empty() {
            let at = Val { text: String::new(), file: sec.file.clone(), line: sec.line };
            c.find(
                Class::Note,
                section.to_string(),
                format!("[{section}]"),
                Some(&at),
                format!(
                    "the check has no table for this kind of section: its pins ({}) were only checked for something being connected",
                    untabled.join(", ")
                ),
                None,
            );
        }
        if let Some(spec) = spec {
            let checks: Vec<&str> = spec["checks"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
            c.figures(section, owner, &checks);
        }
    }

    // ---- parts no section mentions
    for (i, p) in m.parts.iter().enumerate() {
        if c.via.get(&i).is_some_and(|far| c.mentioned.contains(far)) {
            continue;
        }
        let pins: Vec<&super::Pin> = p.signals.iter().filter(|(s, _)| *s != "en").map(|(_, pin)| pin).collect();
        // (a part another finding is about already - moved, say - is not reported a second time)
        // (nor one whose own section is there and is of a kind that names no pin - the table's "pins_in_code": the firmware has that pin in its code - the
        // Creator 5's [ff_eddy levelboard], whose chip counts its coil on a pin of the chip's own choosing)
        let in_code = cfg.sections.contains_key(&p.cfg) && spec_for(&p.cfg).is_some_and(|s| s["pins_in_code"] == true);
        if !pins.is_empty()
            && !in_code
            && !pins.iter().any(|pin| c.mentioned.contains(&(pin.chip, pin.pin.clone())))
            && !c.out.findings.iter().any(|f| f.part.as_deref() == Some(p.id.as_str()))
        {
            let names: Vec<String> = pins.iter().map(|pin| pin.pin.clone()).collect();
            let form = c.form(p, false);
            let f = c.find(
                Class::Unused,
                p.id.clone(),
                String::new(),
                None,
                format!(
                    "{} is fitted, and no section of the configuration mentions {}: the firmware does not know it",
                    p.id,
                    names.join(" or ")
                ),
                Some((p, false)),
            );
            f.part_form = Some(form);
        }
    }

    // ... and lines between chips that no section mentions
    for w in &m.wires {
        if !c.mentioned.contains(&(w.a.chip, w.a.pin.clone())) && !c.mentioned.contains(&(w.b.chip, w.b.pin.clone())) {
            let form = format!("line {} - {}", w.ends[0], w.ends[1]);
            let what = format!("a line joins {} of chip {} and {} of chip {}, and no section of the configuration mentions either pin: the firmware does not know it", w.a.pin, m.chips[w.a.chip].id, w.b.pin, m.chips[w.b.chip].id);
            c.find(Class::Unused, format!("line.{}.{}", m.chips[w.a.chip].id, w.a.pin), String::new(), None, what, None).part_form =
                Some(form);
        }
    }

    // ---- what the machine shares with filament boxes ("boxes"): [box] filament_sensor and switch_pin ([cut] on a K3)
    c.boxes();

    // ---- the figures a calibration finds: where the configuration has each (the bridge reads them at each start)
    for cal in &m.calibration {
        let keys: Vec<&String> = std::iter::once(&cal.key).chain(&cal.minus).collect();
        let at: Vec<String> = keys
            .iter()
            .filter_map(|k| cfg.get(&cal.section, k).map(|v| format!("[{}] {k} = {} ({}:{})", cal.section, v.text, v.file, v.line)))
            .collect();
        let complete = at.len() == keys.len()
            || (cal.or.is_some()
                && cfg.sections.contains_key(&cal.section)
                && at.len() + 1 == keys.len()
                && cfg.get(&cal.section, &cal.key).is_none());
        c.out.calibration.push(if complete {
            format!("{}: read from the configuration - {}", cal.sets, at.join(", "))
        } else {
            format!(
                "{}: the configuration has no [{}] {}: the hardware file's own figure is used",
                cal.sets,
                cal.section,
                keys.iter().map(|k| k.as_str()).collect::<Vec<_>>().join(" / ")
            )
        });
    }

    // ---- where the firmware believes each tool holder is, against where the file has it
    let believed = |section: &str, key: &str| {
        cfg.get(section, key).and_then(|v| Some((v.text.trim().parse::<f64>().ok()?, Some((v.file.clone(), v.line)))))
    };
    c.out.findings.extend(holders_believed(m, &believed));

    // ---- what the file says is known
    let acks: Vec<String> = doc.value["ack"].as_array().into_iter().flatten().filter_map(|a| a.as_str().map(str::to_string)).collect();
    for f in &mut c.out.findings {
        f.acked = acks.contains(&f.key);
    }
    c.out.stale = acks.into_iter().filter(|a| !c.out.findings.iter().any(|f| &f.key == a)).collect();
    // the worst first, each class in the configuration's order
    let rank = |c: Class| {
        [Class::NoStart, Class::Wrong, Class::Disabled, Class::Nothing, Class::Unused, Class::Note]
            .iter()
            .position(|x| *x == c)
            .unwrap_or(9)
    };
    c.out.findings.sort_by_key(|f| rank(f.class));
    c.out
}

/// A configuration's number for a section's key, and where it is written (None: the saved calibration).
type Believed<'a> = dyn Fn(&str, &str) -> Option<(f64, Option<(String, usize)>)> + 'a;

/// A note for each tool holder the firmware believes elsewhere than it is: a Creator 5's `[creator5_toolchanger]
/// tN_dock_x/y` (its saved calibration over them) against the holder's place in the file (`mechanics.changer.docks[].at`:
/// hardware since the template's rev 3). Not an error - a real printer is like that until its holder calibration runs -
/// but a pickup or a return there is off by as much. `believed(section, key)`: the number and where it is written.
fn holders_believed(m: &Machine, believed: &Believed) -> Vec<Finding> {
    if m.mechanics["changer"]["model"] != "carriage-lock" {
        return Vec::new();
    }
    let mut out = Vec::new();
    for (i, d) in m.mechanics["changer"]["docks"].as_array().into_iter().flatten().enumerate() {
        let tool = d["tool"].as_u64().unwrap_or(i as u64);
        let (Some(x), Some(y)) = (d["at"][0].as_f64(), d["at"][1].as_f64()) else { continue };
        let (Some((bx, at)), Some((by, _))) =
            (believed("creator5_toolchanger", &format!("t{tool}_dock_x")), believed("creator5_toolchanger", &format!("t{tool}_dock_y")))
        else {
            continue;
        };
        let (dx, dy) = (bx - x, by - y);
        if dx.abs() < 0.0005 && dy.abs() < 0.0005 {
            continue;
        }
        let round = |v: f64| (v * 1000.0).round() / 1000.0;
        out.push(Finding {
            class: Class::Note,
            key: format!("note:holder.t{tool}"),
            says: format!("[creator5_toolchanger] t{tool}_dock_x {} t{tool}_dock_y {}", round(bx), round(by)),
            at,
            what: format!(
                "the firmware thinks T{tool}'s holder is at X {} Y {}, but it is at X {x} Y {y} (mechanics.changer.docks[{i}].at): off by {} mm in X and {} mm in Y. Picking up or returning T{tool} will be that far off, as on a real printer; the firmware's holder calibration fixes it",
                round(bx),
                round(by),
                round(dx),
                round(dy)
            ),
            hints: Vec::new(),
            part: None,
            part_form: None,
            fix: None,
            acked: false,
        });
    }
    out
}

/// The check for a printer that runs from its hardware file. `fresh`: read the configuration as
/// it is now (through adb while it runs, out of its storage while it is off); else as the last
/// start read it (cfg-now: no cost, for `status`).
pub fn of_printer(m: &crate::machine::Machine, fresh: bool) -> anyhow::Result<Report> {
    if !super::adopted(&m.dir) {
        anyhow::bail!("{}", crate::hw::no_file(&m.id));
    }
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let defs = super::defs_of(&m.dir);
    let doc = jsonc::parse(&text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))?;
    let (machine, _) = super::read_text(&text, &defs)?;
    let (files, source) = if fresh {
        match crate::hw::config_now::current(m) {
            Ok(x) => x,
            Err(e) => (IndexMap::new(), format!("{e:#}")),
        }
    } else {
        (m.config_last_seen(), "as the printer's last start read it".to_string())
    };
    if files.get("printer.cfg").is_none_or(|t| t.trim().is_empty()) {
        return Ok(Report {
            no_config: Some(if fresh && !source.is_empty() {
                format!("no printer.cfg: {source}")
            } else {
                "this printer has no printer.cfg yet".to_string()
            }),
            ..Report::default()
        });
    }
    let mut report = check(&machine, &doc, &defs, &ghosts(&doc, &defs), &Cfg::read(&files), &source);
    report.corrections = super::update::boards_not_taken(&m.dir);
    // a Creator 5's saved calibration stands over the configuration's figures (`cfg::saved_calibration`): said so
    if let Ok(text) = std::fs::read_to_string(m.dir.join("cfg-now").join(crate::cfg::CALIBRATION)) {
        const SECTION: &str = "creator5_toolchanger";
        let mut c = crate::cfg::Config::new();
        c.insert(SECTION.to_string(), crate::cfg::Section::new());
        crate::cfg::saved_calibration(&mut c, &text);
        if let Some(from) = c.get(crate::cfg::CALIBRATION_FROM) {
            for (line, cal) in report.calibration.iter_mut().zip(&machine.calibration).filter(|(_, cal)| cal.section == SECTION) {
                let keys: Vec<&String> = std::iter::once(&cal.key).chain(&cal.minus).collect();
                let saved: Vec<String> =
                    keys.iter().filter_map(|k| from.get(*k).map(|t| format!("{t} = {} (for {k})", c[SECTION][*k]))).collect();
                if !saved.is_empty() {
                    *line = format!(
                        "{}: read from the printer's saved calibration ({}, as its last start read it out of its storage) - {}{}",
                        cal.sets,
                        crate::cfg::CALIBRATION_ON_PRINTER,
                        saved.join(", "),
                        if saved.len() < keys.len() { "; the rest from the configuration" } else { "" }
                    );
                }
            }
            // the holders as the firmware believes them with its saved calibration over the configuration
            let cfg = Cfg::read(&files);
            let believed = |section: &str, key: &str| {
                let saved = from.get(key).and_then(|_| c[SECTION].get(key)).and_then(|v| v.trim().parse::<f64>().ok());
                match saved {
                    Some(v) => Some((v, None)),
                    None => cfg.get(section, key).and_then(|v| Some((v.text.trim().parse::<f64>().ok()?, Some((v.file.clone(), v.line))))),
                }
            };
            let acked: Vec<String> = report.findings.iter().filter(|f| f.acked).map(|f| f.key.clone()).collect();
            report.findings.retain(|f| !f.key.starts_with("note:holder."));
            report.findings.extend(holders_believed(&machine, &believed).into_iter().map(|mut f| {
                f.acked = acked.contains(&f.key);
                f
            }));
        }
    }
    Ok(report)
}

/// Does this printer's start refuse on findings? (`start --strict` sets the variable for its
/// one start; the setting `lint=strict` keeps it.)
pub fn strict(m: &crate::machine::Machine) -> bool {
    m.meta["settings"]["lint"] == "strict" || std::env::var("SCRIBBLER_LINT").is_ok_and(|v| v == "strict")
}

/// At a start, after the machine compiled: one line where there is something to say. Never an
/// error by default - a printer powers on whatever its configuration says - and with `strict`
/// only for "would not start" and "will misbehave" findings that are not acknowledged.
pub fn at_start(m: &crate::machine::Machine) -> anyhow::Result<()> {
    let report = match of_printer(m, false) {
        Ok(r) => r,
        Err(e) => {
            eprintln!("note: the config check could not be run ({e:#}); the start continues");
            return Ok(());
        }
    };
    if report.no_config.is_none() && !report.summary().is_empty() {
        eprintln!("{}", report.line(&m.id));
    }
    let blocking = report.blocking();
    if strict(m) && !blocking.is_empty() {
        let mut said = vec![format!("not started (strict config check): printer.cfg and the hardware file disagree in {} place(s) that would keep Klipper from starting or make the printer misbehave:", blocking.len())];
        for f in blocking {
            said.push(format!(
                "  {} {}: {}",
                f.class.label(),
                if f.says.is_empty() { f.part.clone().unwrap_or_default() } else { f.says.clone() },
                f.what
            ));
        }
        said.push(format!("`scribbler hw {0} lint` says more; `scribbler hw {0} ack KEY` for what is meant; without --strict (and with the setting lint=report) the printer starts whatever the check says", m.id));
        anyhow::bail!("{}", said.join("\n"));
    }
    Ok(())
}

/// The finding a word of a command means: its key, or its number in the list as `lint` shows it.
fn chosen<'a>(report: &'a Report, word: &str, all: bool) -> anyhow::Result<&'a Finding> {
    let shown: Vec<&Finding> = report.findings.iter().filter(|f| all || !f.acked).collect();
    if let Ok(n) = word.parse::<usize>() {
        return shown
            .get(n.wrapping_sub(1))
            .copied()
            .ok_or_else(|| anyhow::anyhow!("the check has {} finding(s) to show; there is no number {n}", shown.len()));
    }
    report
        .findings
        .iter()
        .find(|f| f.key == word)
        .ok_or_else(|| anyhow::anyhow!("no finding has the key \"{word}\" now (`lint` lists them with their keys)"))
}

/// `hw ID ack KEY|N|all`: the finding is known and meant - its key goes into the file's "ack"
/// list, in place, and it is counted and not reported from then on.
pub fn ack(m: &crate::machine::Machine, word: &str) -> anyhow::Result<Vec<String>> {
    let report = of_printer(m, true)?;
    let keys: Vec<String> = if word == "all" {
        report.findings.iter().filter(|f| !f.acked).map(|f| f.key.clone()).collect()
    } else {
        let f = chosen(&report, word, false)?;
        if f.acked {
            return Ok(vec![format!("{}: acknowledged already", f.key)]);
        }
        vec![f.key.clone()]
    };
    if keys.is_empty() {
        return Ok(vec!["nothing to acknowledge: the check has no finding that is not acknowledged".to_string()]);
    }
    let mut text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let mut out = Vec::new();
    for k in &keys {
        text = jsonc::append(&text, "ack", &json!(k)).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
        let line = jsonc::parse(&text)
            .ok()
            .and_then(|d| d.line(&format!("ack[{}]", d.value["ack"].as_array().map(Vec::len).unwrap_or(1) - 1)))
            .map(|l| format!(" ({}:{l})", crate::hw::FILE))
            .unwrap_or_default();
        out.push(format!("acknowledged: {k}{line}"));
    }
    super::read_text(&text, &super::defs_of(&m.dir))?;
    super::run::save(&m.dir, &text)?;
    out.push(format!(
        "kept in the hardware file's \"ack\" list: counted and not reported again; `scribbler hw {} unack KEY` takes it back",
        m.id
    ));
    Ok(out)
}

/// `hw ID unack KEY|all`: out of the list again.
pub fn unack(m: &crate::machine::Machine, word: &str) -> anyhow::Result<Vec<String>> {
    let mut text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
    let mut out = Vec::new();
    loop {
        let doc = jsonc::parse(&text).map_err(|e| anyhow::anyhow!("{}:{}  {}", crate::hw::FILE, e.line, e.what))?;
        let list: Vec<String> = doc.value["ack"].as_array().into_iter().flatten().filter_map(|a| a.as_str().map(str::to_string)).collect();
        let Some(i) = list.iter().position(|k| word == "all" || k == word) else { break };
        text = jsonc::remove_item(&text, &format!("ack[{i}]")).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
        out.push(format!("no longer acknowledged: {}", list[i]));
    }
    if out.is_empty() {
        anyhow::bail!("the hardware file's \"ack\" list has no \"{word}\"");
    }
    // (an empty list is no list: the file is what it was before the first ack)
    if jsonc::parse(&text).is_ok_and(|d| d.value["ack"].as_array().is_some_and(Vec::is_empty)) {
        text = jsonc::remove_member(&text, "ack").map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
    }
    super::read_text(&text, &super::defs_of(&m.dir))?;
    super::run::save(&m.dir, &text)?;
    Ok(out)
}

/// `hw ID fix KEY|N` and `fix --all-from-config`: the machine takes what the configuration
/// expects, for findings that have one obvious cure - values of the hardware file set in place.
/// printer.cfg is not touched. Nothing is written unless the file then still compiles.
pub fn fix(m: &crate::machine::Machine, word: Option<&str>) -> anyhow::Result<Vec<String>> {
    let mut out = Vec::new();
    let mut done: Vec<String> = Vec::new();
    loop {
        let report = of_printer(m, true)?;
        let f = match word {
            Some(w) if done.is_empty() => chosen(&report, w, false)?.clone(),
            Some(_) => break,
            None => match report.findings.iter().find(|f| !f.acked && f.fix.is_some() && !done.contains(&f.key)) {
                Some(f) => f.clone(),
                None => break,
            },
        };
        done.push(f.key.clone());
        let Some(cure) = &f.fix else {
            anyhow::bail!(
                "{}: this finding has no one-step cure - {}. Edit {} by hand, or acknowledge it (`scribbler hw {} ack {}`)",
                f.key,
                f.what,
                crate::hw::FILE,
                m.id,
                arg(&f.key)
            );
        };
        let mut text = std::fs::read_to_string(m.dir.join(crate::hw::FILE))?;
        for (path, value) in &cure.edits {
            text = jsonc::set(&text, path, value).map_err(|e| anyhow::anyhow!("{}: {e}", crate::hw::FILE))?;
        }
        if let Err(e) = super::lowered_text(&m.dir, &m.dir.join("cfg-now"), &text) {
            if word.is_some() {
                anyhow::bail!("{}: NOT fixed - the machine could not be built with the change ({}) - {e:#}", f.key, cure.say);
            }
            out.push(format!("not fixed: {} - the machine could not be built with the change ({})", f.key, cure.say));
            continue;
        }
        super::run::save(&m.dir, &text)?;
        out.push(format!("fixed: {} - {}", f.key, cure.say));
    }
    if out.is_empty() {
        out.push("nothing to fix: no finding that is not acknowledged has a one-step cure".to_string());
    } else if out.iter().any(|l| l.starts_with("fixed")) {
        out.push(format!(
            "the hardware file was changed (printer.cfg was not); {}",
            if m.running() {
                format!("from the printer's next start: stop it and start it whole (scribbler stop {0}; scribbler start {0})", m.id)
            } else {
                "from the printer's next start".to_string()
            }
        ));
        out.push(of_printer(m, true)?.line(&m.id));
    }
    Ok(out)
}

#[cfg(test)]
mod tests;
