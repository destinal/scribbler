//! The boards of a draft (`draft`): for each chip of a printer.cfg, the library board whose connectors
//! fit the parts on its pins best - scored, with the runner-up said - or, where none fits well, a board
//! that is only a chip (`unknown`), the parts on raw pins. A poor fit is never taken silently: the
//! audit's SKR Mini E3 on an EBB36 was "the library's one board with its chip".

use super::unknown;
use crate::hw::library;
use indexmap::IndexMap;
use serde_json::{json, Map, Value};

/// A part as the raise makes it: its type, and each of its lines on a pin of a chip (the chip by its place
/// among the description's chips).
#[derive(Debug, Clone)]
pub struct Proto {
    pub id: String,
    pub is: String,
    pub lines: IndexMap<String, (usize, String)>,
    /// a motor's driver chip, by type (None: one without a bus)
    pub driver: Option<String>,
    /// that driver's address on a serial line it shares with other drivers (uart_address), where one is said
    pub address: Option<i64>,
    /// the configuration switches it with the line low ("!")
    pub active_low: bool,
    /// a thermistor's pull-up, where the configuration says one
    pub pullup: Option<f64>,
    /// an accelerometer on a hardware bus of its chip: which
    pub bus: Option<Value>,
    /// the part's other keys: drives, at, mount, senses, cfg, set
    pub fields: Map<String, Value>,
    pub marks: Map<String, Value>,
}

impl Proto {
    pub fn new(id: &str, is: &str) -> Proto {
        Proto {
            id: id.to_string(),
            is: is.to_string(),
            lines: IndexMap::new(),
            driver: None,
            address: None,
            active_low: false,
            pullup: None,
            bus: None,
            fields: Map::new(),
            marks: Map::new(),
        }
    }

    /// The one chip all its lines are on (the drivers' shared enable line apart), if it is one.
    fn chip(&self) -> Option<usize> {
        let mut chips = self.lines.iter().filter(|(s, _)| *s != "en").map(|(_, (c, _))| *c);
        let first = chips.next()?;
        chips.all(|c| c == first).then_some(first)
    }

    fn counted(&self) -> usize {
        self.lines.keys().filter(|s| *s != "en").count()
    }
}

/// Where a part goes on a board: the connector, and for a motor the lines of its driver that this printer's
/// configuration has otherwise than the board (a raw pin, or none).
#[derive(Debug, Clone, Default)]
pub struct Placement {
    pub connector: String,
    pub overrides: Map<String, Value>,
}

/// A chip's board, and how well it fits.
#[derive(Debug, Clone, Default)]
pub struct Fit {
    /// the library board ("creality/ke-mainboard"; "generic/chip-stm32g0b1" where none fits)
    pub board: String,
    /// the chip's name in the board's definition
    pub chip: String,
    /// "31 of 33 lines of the configuration are on its connectors"
    pub said: String,
    pub runner_up: Option<String>,
    /// said by the user or the model's own board: nothing to check
    pub certain: bool,
    /// the board was named - by the user (board.NAME=) or as the model's own - and not found by the chip's family
    pub named: bool,
    pub placements: IndexMap<String, Placement>,
}

/// The share of a chip's lines a board must have on its connectors to be taken as the chip's board, in percent,
/// and how many lines at least.
pub const GOOD_FIT_PERCENT: usize = 75;
pub const GOOD_FIT_LINES: usize = 3;

/// How a board's definition has the parts of chip `i`: (lines matched, placements).
fn fit(def: &Value, chip_def: &str, i: usize, protos: &[Proto]) -> (usize, IndexMap<String, Placement>) {
    let pin = |(_, p): &(usize, String)| json!(format!("{chip_def}.{p}"));
    let mut matched = 0;
    let mut placements: IndexMap<String, Placement> = IndexMap::new();
    let mut used: Vec<&String> = Vec::new();
    let empty = Map::new();
    let connectors = def["connectors"].as_object().unwrap_or(&empty);
    for p in protos.iter().filter(|p| p.chip() == Some(i)) {
        let ty = library::device(&p.is);
        let plugs = ty.map(|t| t["netlist"]["plugs"].clone()).unwrap_or_default();
        if plugs == "coils" {
            // a motor socket whose driver steps on the motor's pins
            let found = connectors.iter().filter(|(name, _)| !used.contains(name)).find(|(_, c)| {
                let drv = &def["onboard"][c["from"].as_str().and_then(|f| f.split('.').next()).unwrap_or("")];
                c["type"] == "coils"
                    && p.lines.get("step").is_some_and(|s| drv["pins"]["step"] == pin(s))
                    && p.lines.get("dir").is_some_and(|s| drv["pins"]["dir"] == pin(s))
            });
            // ... or a socket for a driver module, whose lines are the motor's
            let socket = connectors.iter().filter(|(name, _)| !used.contains(name)).find(|(_, c)| {
                c["type"] == "coils"
                    && c["from"].is_null()
                    && p.lines.get("step").is_some_and(|s| c["signals"]["step"] == pin(s))
                    && p.lines.get("dir").is_some_and(|s| c["signals"]["dir"] == pin(s))
            });
            if let (None, Some((name, c))) = (found, socket) {
                let mut overrides = Map::new();
                // (the part names the module: `place`)
                overrides.insert("is".to_string(), json!(true));
                matched += 2;
                for line in ["uart", "uart_tx", "diag", "cs"] {
                    match (p.lines.get(line), c["signals"][line].is_null()) {
                        (Some(o), false) if c["signals"][line] == pin(o) => matched += 1,
                        (Some(_), _) => {
                            overrides.insert(line.to_string(), json!(true));
                        }
                        (None, false) => {
                            overrides.insert(line.to_string(), Value::Null);
                        }
                        (None, true) => {}
                    }
                }
                if p.address.is_some() {
                    overrides.insert("set".to_string(), json!(true));
                }
                used.push(name);
                placements.insert(p.id.clone(), Placement { connector: name.clone(), overrides });
                continue;
            }
            let Some((name, c)) = found else { continue };
            let drv = &def["onboard"][c["from"].as_str().and_then(|f| f.split('.').next()).unwrap_or("")];
            let mut overrides = Map::new();
            matched += 2;
            for line in ["uart", "uart_tx", "diag", "cs"] {
                let ours = p.lines.get(line);
                let theirs = &drv["pins"][line];
                match (ours, theirs.is_null()) {
                    (Some(o), false) if *theirs == pin(o) => matched += 1,
                    (Some(_), _) => {
                        // (written as a raw pin of the machine once the boards have their names: `place`)
                        overrides.insert(line.to_string(), json!(true));
                    }
                    (None, false) => {
                        overrides.insert(line.to_string(), Value::Null);
                    }
                    (None, true) => {}
                }
            }
            // the soldered driver's address is the board's; the configuration's own where it says another
            if drv["set"]["address"].as_i64() != p.address {
                overrides.insert("set".to_string(), json!(true));
            }
            used.push(name);
            placements.insert(p.id.clone(), Placement { connector: name.clone(), overrides });
            continue;
        }
        let wants: Vec<&str> =
            ty.into_iter().flat_map(|t| t["netlist"]["signals"].as_array().into_iter().flatten()).filter_map(Value::as_str).collect();
        let found = connectors.iter().filter(|(name, _)| !used.contains(name)).find(|(_, c)| {
            c["type"] == plugs
                && c["from"].is_null()
                && !wants.is_empty()
                && wants.iter().all(|w| p.lines.get(*w).is_some_and(|l| c["signals"][*w] == pin(l)))
                && p.lines.keys().all(|l| wants.contains(&l.as_str()))
        });
        if let Some((name, _)) = found {
            matched += p.counted();
            used.push(name);
            placements.insert(p.id.clone(), Placement { connector: name.clone(), overrides: Map::new() });
        }
    }
    (matched, placements)
}

/// A board tried for a chip: lines matched, whether it is the model's own, the board, its chip, where each part goes.
type Scored = (usize, bool, String, String, IndexMap<String, Placement>);

/// Has this board's definition a line to the host (a connector of role "device")? One without cannot be a board
/// of a hardware file: the library's older board files, which list pins and no connectors.
pub fn has_host_line(def: &Value) -> bool {
    def["connectors"].as_object().into_iter().flatten().any(|(_, c)| c["role"] == "device")
}

/// The board of chip `i` (a `family`, called `short` by the simulator): `forced` (board.NAME=), else the
/// library's best fit if it is a good one, else a board that is only a chip.
pub fn choose(i: usize, family: &str, protos: &[Proto], forced: Option<&str>, model: &str, short: &str) -> Fit {
    let total: usize = protos.iter().filter(|p| p.chip() == Some(i)).map(Proto::counted).sum();
    let chip_only = |said: String, runner_up: Option<String>| Fit {
        board: unknown::chip_board(family),
        chip: "mcu".to_string(),
        said,
        runner_up,
        certain: false,
        named: false,
        placements: IndexMap::new(),
    };
    if let Some(board) = forced {
        let def = library::board(board).cloned().unwrap_or_default();
        let chips: Vec<&Value> = def["chips"].as_array().into_iter().flatten().collect();
        let chip =
            chips.iter().find(|c| c["family"] == family).or(chips.first()).and_then(|c| c["id"].as_str()).unwrap_or("mcu").to_string();
        let (matched, placements) = fit(&def, &chip, i, protos);
        let wrong = !chips.iter().any(|c| c["family"] == family);
        return Fit {
            board: board.to_string(),
            chip,
            said: format!(
                "said (board.NAME=); {matched} of {total} lines of the configuration are on its connectors{}",
                if wrong { format!(" - its chip is not a {family}") } else { String::new() }
            ),
            runner_up: None,
            certain: true,
            named: true,
            placements,
        };
    }
    // every library board with a chip of the family, scored
    let mut scored: Vec<Scored> = Vec::new();
    for (id, def) in library::list("boards") {
        if unknown::is_chip_board(&id) || def["host"].is_object() || !has_host_line(def) {
            continue;
        }
        let own = def["fits"].as_array().into_iter().flatten().any(|f| f["model"] == model && f["chip"] == short);
        let chips: Vec<&Value> = def["chips"].as_array().into_iter().flatten().filter(|c| c["core"] != true).collect();
        // (a model's own board is the model's word for this chip, also where the board's file gives the chip another
        // family than its firmware names: the QIDI Plus 4's tool head, an STM32F103 build on a chip emulated as a GD32F303)
        let named = own && chips.len() == 1 && !chips.iter().any(|c| c["family"] == family);
        for c in chips.iter().filter(|c| c["family"] == family || named) {
            let Some(chip) = c["id"].as_str() else { continue };
            let (matched, placements) = fit(def, chip, i, protos);
            scored.push((matched, own, id.clone(), chip.to_string(), placements));
        }
    }
    // the best first: more lines; among equals the model's own board, then by name
    scored.sort_by(|a, b| b.0.cmp(&a.0).then(b.1.cmp(&a.1)).then(a.2.cmp(&b.2)));
    let of = |n: usize| format!("{n} of {total} lines");
    let Some(best) = scored.first() else {
        return chip_only(format!("the library has no board with a {family} and connectors to compare"), None);
    };
    if total == 0 && !best.1 {
        return chip_only("nothing of the configuration is on its pins, so no board can be told".to_string(), None);
    }
    // (a model's own board is the model's word, as board.NAME= is the user's: taken whatever the score, which is said)
    let good = best.1 || best.0 * 100 >= GOOD_FIT_PERCENT * total && best.0 >= GOOD_FIT_LINES.min(total);
    if !good {
        return chip_only(
            format!("no library board fits its {total} lines well enough (a board is taken when it has {GOOD_FIT_PERCENT}% of them or more on its connectors)"),
            Some(format!("{} ({})", best.2, of(best.0))),
        );
    }
    let equals: Vec<&str> = scored.iter().skip(1).filter(|s| s.0 == best.0 && s.1 == best.1).map(|s| s.2.as_str()).collect();
    let runner_up = scored.iter().skip(1).find(|s| s.2 != best.2).map(|s| format!("{} ({})", s.2, of(s.0)));
    Fit {
        board: best.2.clone(),
        chip: best.3.clone(),
        said: format!(
            "{} of the configuration are on its connectors{}{}",
            of(best.0),
            if best.1 { ", and it is this model's board" } else { "" },
            if equals.is_empty() { String::new() } else { format!("; {} fit(s) as well: {}", equals.len(), equals.join(", ")) }
        ),
        runner_up,
        certain: best.1 && best.0 == total,
        named: best.1,
        placements: best.4.clone(),
    }
}

/// The printer's own computer.
#[derive(Debug, Clone)]
pub struct Host {
    pub board: String,
    pub said: String,
    pub certain: bool,
}

/// Whether a host board's connector is the serial line a configuration names: its device, or another name of it
/// ("device_aliases": a Raspberry Pi's /dev/serial0 for /dev/ttyAMA0).
pub fn is_device(c: &Value, serial: &str) -> bool {
    c["device"].as_str() == Some(serial) || c["device_aliases"].as_array().is_some_and(|a| a.iter().any(|d| d.as_str() == Some(serial)))
}

/// The host board whose serial lines the chips are on: `forced` (board.host=), the model's, else the library's
/// host boards that have every one of the configuration's devices; none: a BigTreeTech CB1 stands in.
pub fn host(serials: &[String], forced: Option<&str>, model: Option<&Value>) -> Host {
    if let Some(board) = forced {
        return Host { board: board.to_string(), said: "said (board.host=)".to_string(), certain: true };
    }
    if let Some(board) = model.and_then(|m| m["id"].as_str()).and_then(|id| library::board_for(id, "host")) {
        return Host { board, said: "this model's".to_string(), certain: true };
    }
    let have_all = |def: &Value| {
        !serials.is_empty()
            && serials.iter().all(|s| {
                !s.is_empty()
                    && def["connectors"].as_object().into_iter().flatten().any(|(_, c)| c["role"] == "controller" && is_device(c, s))
            })
    };
    let fitting: Vec<String> =
        library::list("boards").into_iter().filter(|(_, b)| b["host"].is_object() && have_all(b)).map(|(id, _)| id).collect();
    match fitting.len() {
        0 => Host {
            board: "bigtreetech/cb1".to_string(),
            said: "nothing in a printer.cfg says what it is, and no host board of the library has these serial lines: a BigTreeTech CB1 stands in".to_string(),
            certain: false,
        },
        1 => Host { board: fitting[0].clone(), said: "the library's one host board with these serial lines".to_string(), certain: false },
        n => Host {
            board: fitting[0].clone(),
            said: format!("the first of the library's {n} host boards with these serial lines (the others: {})", fitting[1..].join(", ")),
            certain: false,
        },
    }
}

/// A part of the draft as the file writes it: on its board's connector where the board has one for it, else on
/// raw pins.
pub fn place(p: &Proto, fits: &[Fit], board_ids: &[String]) -> (String, Value) {
    let raw = |(c, pin): &(usize, String)| format!("{}.{}.{pin}", board_ids[*c], fits[*c].chip);
    let placement = p.chip().and_then(|c| fits[c].placements.get(&p.id).map(|pl| (c, pl)));
    let mut part = Map::new();
    part.insert("is".into(), json!(p.is));
    let motor = library::device(&p.is).is_some_and(|t| t["netlist"]["plugs"] == "coils");
    match placement {
        Some((c, pl)) => {
            part.insert("on".into(), json!(format!("{}.{}", board_ids[c], pl.connector)));
            let overrides: Map<String, Value> = pl
                .overrides
                .iter()
                .map(|(line, v)| {
                    if line == "is" {
                        // (a driver module in a socket: its type)
                        return (line.clone(), json!(p.driver.as_deref().unwrap_or(unknown::NO_BUS_DRIVER)));
                    }
                    if line == "set" {
                        // (the driver's address on a shared line, as this printer's configuration has it)
                        return (line.clone(), json!({"address": p.address}));
                    }
                    (line.clone(), if v.is_null() { Value::Null } else { p.lines.get(line).map(|l| json!(raw(l))).unwrap_or(Value::Null) })
                })
                .collect();
            if overrides.len() == 1 && overrides.contains_key("is") {
                part.insert("driver".into(), overrides["is"].clone());
            } else if !overrides.is_empty() {
                part.insert("driver".into(), Value::Object(overrides));
            }
        }
        None if motor || p.lines.len() != 1 => {
            let on: Map<String, Value> = p.lines.iter().map(|(line, l)| (line.clone(), json!(raw(l)))).collect();
            part.insert("on".into(), Value::Object(on));
            if let (true, Some(d)) = (motor, p.driver.as_ref().filter(|d| *d != unknown::NO_BUS_DRIVER)) {
                match p.address {
                    Some(a) => part.insert("driver".into(), json!({"is": d, "set": {"address": a}})),
                    None => part.insert("driver".into(), json!(d)),
                };
            }
        }
        None => {
            part.insert("on".into(), json!(p.lines.values().next().map(raw).unwrap_or_default()));
        }
    }
    // on raw pins no connector says what the line is like: the part says it
    if placement.is_none() && !motor && p.lines.len() == 1 && (p.active_low || p.pullup.is_some()) {
        let mut line = Map::new();
        if p.active_low {
            line.insert("active".into(), json!("low"));
        }
        if let Some(ohm) = p.pullup {
            line.insert("pullup_ohm".into(), json!(ohm));
        }
        part.insert("line".into(), Value::Object(line));
    }
    for key in ["drives", "at", "mount", "senses", "cfg", "set"] {
        if let Some(v) = p.fields.get(key) {
            part.insert(key.into(), v.clone());
        }
    }
    if !p.marks.is_empty() {
        part.insert("marks".into(), Value::Object(p.marks.clone()));
    }
    (p.id.clone(), Value::Object(part))
}
