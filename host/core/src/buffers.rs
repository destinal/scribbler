//! A filament buffer the user puts into the tube from an attached box to a head (`scribbler attach
//! ID buffer on=t0 advance=PIN trailing=PIN` or `fps=PIN`): AFC's external buffer, for a printer
//! whose head has no sensor of its own before the gears (AFC's `pin_tool_start: buffer`), or for
//! any routed head.
//!
//! - The part: a buffer with `travel` mm (40, chosen: about a Turtleneck's) in the head's tube,
//!   100 mm before the head (creality_cfs.c CFS_XBUF_AT). With filament through it, it takes up
//!   the difference between what the box's hub pushes and what the extruder draws: compressed when
//!   the hub pushes against gears that stand, stretched when the extruder pulls - before the box's
//!   own buffer does (chosen; docs/fidelity.md). Without filament it rests in the middle.
//! - Its outputs, on pins of the printer's chips the user chooses: two switches to ground
//!   (advance closes compressed, trailing closes stretched, each within 2 mm of its end:
//!   `^!PIN` in Klipper), or a filament pressure sensor's voltage (compressed / travel of the
//!   converter's range: AFC's `type: FPS_PSF`). printer_boards.c drives them (feed_buf_pins()).
//! - Only where our model of the box feeds the head: the buffer moves with filament only the model
//!   follows; a box that runs its own program is refused (and a buffered head refuses one).
//! - Kept with the printer: machine.json "attachments": {"buffers": [{name, head, kind:
//!   "switches"|"fps", pins, travel}]}; fitted at a start (the run's description "feed" "buffers",
//!   the boxes' "xbuf" lines). scribbler writes no config: `attach` prints the lines AFC needs.
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};

use crate::machine::Machine;

pub fn is_buffer(what: &str) -> bool {
    what == "buffer"
}

pub fn stored(m: &Machine) -> Vec<Value> {
    m.meta["attachments"]["buffers"].as_array().cloned().unwrap_or_default()
}

fn text<'a>(v: &'a Value, key: &str) -> &'a str {
    v[key].as_str().unwrap_or("")
}

/// The travel when none is given (chosen) and what may be given.
const TRAVEL: f64 = 40.0;
const TRAVEL_RANGE: (f64, f64) = (10.0, 200.0);

fn store(m: &mut Machine, buffers: Vec<Value>) -> Result<()> {
    // (the file as it is now: the printer's run and its window write other keys)
    let mut fresh = Machine::open(&m.id)?;
    if buffers.is_empty() {
        if let Some(a) = fresh.meta["attachments"].as_object_mut() {
            a.remove("buffers");
            if a.is_empty() {
                fresh.meta.as_object_mut().map(|o| o.remove("attachments"));
            }
        }
    } else {
        if !fresh.meta["attachments"].is_object() {
            fresh.meta["attachments"] = json!({});
        }
        fresh.meta["attachments"]["buffers"] = json!(buffers);
    }
    fresh.save()?;
    m.meta = fresh.meta;
    Ok(())
}

/// The pins the attached buffers use ("N:PA1"), each with the buffer's name.
pub fn pins_taken(m: &Machine) -> Vec<(String, String)> {
    stored(m)
        .iter()
        .flat_map(|b| {
            let name = text(b, "name").to_string();
            b["pins"]
                .as_array()
                .cloned()
                .unwrap_or_default()
                .into_iter()
                .filter_map(move |p| p.as_str().map(|p| (p.to_string(), name.clone())))
        })
        .collect()
}

/// The head (0..) a buffer is in, where one is.
pub fn on_head(m: &Machine, head: usize) -> Option<Value> {
    stored(m).into_iter().find(|b| b["head"].as_u64() == Some(head as u64))
}

/// The converter input a pin is on, for the chip families whose map we know: STM32F1/F4 and their
/// kin (GD32F30x, AT32F4, GD32E23x: PA0-7 inputs 0-7, PB0-1 8 and 9, PC0-5 10-15), the RP2040
/// (gpio26-29: 0-3).
fn adc_channel(family: &str, pin: &str) -> Option<u32> {
    let stm = ["stm32", "gd32f30", "gd32f10", "at32f4", "gd32e23"].iter().any(|f| family.starts_with(f));
    if stm {
        let (port, n) = (pin.as_bytes().get(1).copied()?, pin.get(2..)?.parse::<u32>().ok()?);
        return match port {
            b'A' if n < 8 => Some(n),
            b'B' if n < 2 => Some(8 + n),
            b'C' if n < 6 && !family.starts_with("gd32e23") => Some(10 + n),
            _ => None,
        };
    }
    None
}

/// The printer's configuration as its last start read it (cfg-now, with its includes); empty before a first start.
fn config_last_seen(m: &Machine) -> crate::cfg::Config {
    let now = m.dir.join("cfg-now");
    let path = [now.join(crate::machine::AS_ON_PRINTER), now.join("printer.cfg")].into_iter().find(|p| p.is_file());
    path.map(|p| crate::cfg::read(&p)).unwrap_or_default()
}

/// The section of the configuration that uses the pin ("N:PA8"), where one does: a value naming it
/// as Klipper does (PA8, ^!PA8, e0:PA8 for the chip [mcu e0]; the first chip's also mcu:PA8).
fn config_uses(cfg: &crate::cfg::Config, desc: &Value, pin: &str) -> Option<String> {
    let (n, p) = pin.split_once(':').unwrap_or(("0", pin));
    let n: usize = n.parse().unwrap_or(0);
    let chip = desc["mcus"][n]["name"].as_str().unwrap_or("mcu");
    let names: Vec<String> = if n == 0 {
        vec![p.to_string(), format!("mcu:{p}"), format!("{chip}:{p}")]
    } else {
        vec![format!("{chip}:{p}"), format!("{chip}_mcu:{p}")]
    };
    for (section, keys) in cfg {
        for v in keys.values() {
            let uses = v
                .split(|c: char| c.is_whitespace() || c == ',')
                .map(|t| t.trim_start_matches(['^', '!', '~']).trim())
                .any(|t| names.iter().any(|x| x.eq_ignore_ascii_case(t)));
            if uses {
                return Some(section.clone());
            }
        }
    }
    None
}

/// Attaches a buffer by the command line's words: on=tN advance=PIN trailing=PIN | fps=PIN, travel=MM, name=NAME.
pub fn attach(m: &mut Machine, words: &[&str], say: &dyn Fn(&str)) -> Result<Value> {
    const KNOWN: &[&str] = &["on", "advance", "trailing", "fps", "travel", "name"];
    for w in words {
        if !KNOWN.iter().any(|k| w.starts_with(&format!("{k}="))) {
            bail!(
                "\"{w}\"? a buffer takes on=HEAD advance=PIN trailing=PIN (two switches) or fps=PIN (a pressure sensor), travel=MM, name="
            );
        }
    }
    let option = |key: &str| words.iter().find_map(|a| a.strip_prefix(key).and_then(|v| v.strip_prefix('=')));
    let heads = crate::attach::heads(m);
    if heads.is_empty() {
        bail!("this printer has filament boxes of its own: a buffer goes into the tube of an attached box routed to a head of a printer without boxes");
    }
    let head = match option("on") {
        Some(w) => w.strip_prefix('t').unwrap_or(w).parse::<usize>().ok().filter(|h| *h < heads.len()).ok_or_else(|| {
            anyhow!("on={w}? the head whose tube it is in: {}", (0..heads.len()).map(|h| format!("t{h}")).collect::<Vec<_>>().join(", "))
        })?,
        None if heads.len() == 1 => 0,
        None => {
            bail!("on=HEAD: the head whose tube it is in ({})", (0..heads.len()).map(|h| format!("t{h}")).collect::<Vec<_>>().join(", "))
        }
    };
    let mut buffers = stored(m);
    if let Some(b) = buffers.iter().find(|b| b["head"].as_u64() == Some(head as u64)) {
        bail!("t{head}'s tube has the buffer {} already", text(b, "name"));
    }
    if let Some(u) = crate::attach::firmware_feeding(m, head) {
        bail!(
            "{u} feeds t{head} and runs its own program: where its filament is in the tube only the box knows, so a buffer in that tube \
               would not move (a buffer goes where our model of the box feeds the head: kind=model)"
        );
    }
    let desc = m.desc();
    let travel = match option("travel") {
        Some(v) => v.parse::<f64>().ok().filter(|x| *x >= TRAVEL_RANGE.0 && *x <= TRAVEL_RANGE.1).ok_or_else(|| {
            anyhow!("travel={v}? mm the buffer moves from stretched to compressed, {} to {}", TRAVEL_RANGE.0, TRAVEL_RANGE.1)
        })?,
        None => TRAVEL,
    };
    let (kind, words_pins): (&str, Vec<&str>) = match (option("advance"), option("trailing"), option("fps")) {
        (Some(a), Some(t), None) => ("switches", vec![a, t]),
        (None, None, Some(f)) => ("fps", vec![f]),
        _ => bail!(
            "its outputs: advance=PIN trailing=PIN (two switches to ground) or fps=PIN (a pressure sensor on a converter input) - \
                    free pins as printer.cfg names them (PA1, nozzle_mcu:PB0)"
        ),
    };
    let pins: Vec<String> = words_pins.iter().map(|w| crate::probes::desc_pin(&desc, w)).collect::<Result<_>>()?;
    if pins.len() == 2 && pins[0] == pins[1] {
        bail!("advance and trailing: two pins");
    }
    let mut adc = None;
    for p in &pins {
        if crate::probes::used(&desc, p, &[]) {
            bail!("{} is taken on this printer (its description uses it)", crate::probes::cfg_pin(&desc, p));
        }
        if let Some(n) = crate::probes::pin_owner(m, p) {
            bail!("{} is the attached probe {n}'s", crate::probes::cfg_pin(&desc, p));
        }
        if let Some((_, n)) = pins_taken(m).into_iter().find(|(q, _)| q == p) {
            bail!("{} is the buffer {n}'s", crate::probes::cfg_pin(&desc, p));
        }
        if let Some(section) = config_uses(&config_last_seen(m), &desc, p) {
            bail!("{} is taken on this printer: its configuration's [{section}] uses it", crate::probes::cfg_pin(&desc, p));
        }
    }
    if kind == "fps" {
        let (chip, pin) = pins[0].split_once(':').unwrap_or(("0", &pins[0]));
        let n: usize = chip.parse().unwrap_or(0);
        let family = desc["mcus"][n]["family"].as_str().unwrap_or("");
        let channel = adc_channel(family, pin).ok_or_else(|| {
            anyhow!(
                "fps={}: not a converter input this emulator knows on its chip ({}): \
                                                                     PA0-7, PB0-1, PC0-5 on the STM32F1/F4 kin",
                words_pins[0],
                if family.is_empty() { "unknown" } else { family }
            )
        })?;
        adc = Some((n, channel));
    }
    let taken = |x: &str| {
        buffers.iter().any(|b| text(b, "name") == x)
            || crate::attach::name_taken(m, x)
            || crate::probes::stored(m).iter().any(|p| text(p, "name") == x)
    };
    let name = match option("name") {
        Some(x) => {
            let b = x.as_bytes();
            if b.is_empty()
                || b.len() > 16
                || !b[0].is_ascii_lowercase()
                || !b.iter().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || *c == b'_')
            {
                bail!("name: a lower-case letter, then letters, digits and '_', 16 at most: not \"{x}\"");
            }
            if taken(x) {
                bail!("there is a \"{x}\" already");
            }
            x.to_string()
        }
        None => (1..).map(|i| format!("buffer{i}")).find(|x| !taken(x)).unwrap(),
    };
    let mut b = json!({"name": name, "head": head, "kind": kind, "pins": pins, "travel": travel});
    if let Some((n, ch)) = adc {
        b["adc"] = json!({"mcu": n, "channel": ch});
    }
    buffers.push(b.clone());
    store(m, buffers)?;
    say(&format!("{name}: {}{}", words_of(m, &b), if m.running() { " - fitted at the printer's next start" } else { "" }));
    if !crate::attach::feeds_head(m, head) {
        say(&format!(
            "no attached box feeds t{head} yet: its filament goes through the buffer once one does (scribbler attach ID BOX feeds=t{head})"
        ));
    }
    // as they go into the file: not indented (an indented line is the line before it continued)
    say("AFC's config for it (yours to add to AFC's own files, after its sections; scribbler writes none):");
    for l in config_lines(m, &b) {
        say(&l);
    }
    Ok(b)
}

/// A buffer in words.
fn words_of(m: &Machine, b: &Value) -> String {
    let desc = m.desc();
    let pins: Vec<String> =
        b["pins"].as_array().into_iter().flatten().filter_map(Value::as_str).map(|p| crate::probes::cfg_pin(&desc, p)).collect();
    format!(
        "a buffer with {} mm of travel in t{}'s tube, 100 mm before the head; {}",
        b["travel"].as_f64().unwrap_or(TRAVEL),
        b["head"],
        if text(b, "kind") == "fps" {
            format!("a pressure sensor on {} (compressed: high)", pins.join(""))
        } else {
            format!(
                "its switches to ground on {} (advance: closed compressed) and {} (trailing: closed stretched)",
                pins.first().cloned().unwrap_or_default(),
                pins.get(1).cloned().unwrap_or_default()
            )
        }
    )
}

/// The lines AFC's configuration needs for it (the user's to write: scribbler writes no config).
pub fn config_lines(m: &Machine, b: &Value) -> Vec<String> {
    lines_for(&m.desc(), b)
}

fn lines_for(desc: &Value, b: &Value) -> Vec<String> {
    let pins: Vec<String> =
        b["pins"].as_array().into_iter().flatten().filter_map(Value::as_str).map(|p| crate::probes::cfg_pin(desc, p)).collect();
    let mut out = vec![format!("[AFC_buffer {}]", text(b, "name"))];
    if text(b, "kind") == "fps" {
        out.push("type: FPS_PSF".into());
        out.push(format!("adc_pin: {}", pins.join("")));
    } else {
        out.push(format!("advance_pin: ^!{}", pins.first().cloned().unwrap_or_default()));
        out.push(format!("trailing_pin: ^!{}", pins.get(1).cloned().unwrap_or_default()));
    }
    // (a section given again later in the configuration: Klipper takes its keys over the earlier ones)
    let head = b["head"].as_u64().unwrap_or(0);
    out.push(format!("[AFC_extruder {}]", if head == 0 { "extruder".to_string() } else { format!("extruder{head}") }));
    out.push("pin_tool_start: buffer".into());
    out.push(format!("buffer: {}", text(b, "name")));
    out
}

pub fn detach(m: &mut Machine, name: &str, say: &dyn Fn(&str)) -> Result<Option<Value>> {
    let mut buffers = stored(m);
    let Some(i) = buffers.iter().position(|b| text(b, "name") == name) else { return Ok(None) };
    let b = buffers.remove(i);
    store(m, buffers)?;
    say(&format!("{name}: taken out of t{}'s tube{}", b["head"], if m.running() { " at the printer's next start" } else { "" }));
    Ok(Some(b))
}

/// The run's description: the buffers in the heads' tubes ("feed" "buffers": printer_boards.c), where
/// `attach::fit` made a "feed".
pub fn fit(m: &Machine, desc: &mut Value) {
    if !desc["feed"].is_object() {
        return;
    }
    let list = desc_list(&stored(m));
    if !list.is_empty() {
        desc["feed"]["buffers"] = json!(list);
    }
}

/// The buffers as the run's description has them (printer_boards.c "feed" "buffers").
fn desc_list(buffers: &[Value]) -> Vec<Value> {
    buffers
        .iter()
        .map(|b| {
            let mut d = json!({"head": b["head"], "travel": b["travel"]});
            if text(b, "kind") == "fps" {
                d["adc_mcu"] = b["adc"]["mcu"].clone();
                d["adc_channel"] = b["adc"]["channel"].clone();
            } else {
                d["advance"] = b["pins"][0].clone();
                d["trailing"] = b["pins"][1].clone();
            }
            d
        })
        .collect()
}

/// The boxes' description lines for the buffers in the tubes of these heads ("xbuf PATH MM": creality_cfs.c).
pub fn xbuf_lines(m: &Machine, heads: &[usize]) -> String {
    xbuf_lines_of(&stored(m), heads)
}

fn xbuf_lines_of(buffers: &[Value], heads: &[usize]) -> String {
    buffers
        .iter()
        .filter(|b| b["head"].as_u64().is_some_and(|h| heads.contains(&(h as usize))))
        .map(|b| format!("xbuf {} {}\n", b["head"], b["travel"].as_f64().unwrap_or(TRAVEL)))
        .collect()
}

/// As `attach ID` and the status show them: each buffer's settings, its pins as printer.cfg names
/// them, and while the printer runs where it stands (from the head's shared file).
pub fn tree(m: &Machine) -> Value {
    let desc = m.desc();
    let running = m.running();
    json!(stored(m)
        .iter()
        .map(|b| {
            let mut t = b.clone();
            t["pins_cfg"] = json!(b["pins"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(Value::as_str)
                .map(|p| crate::probes::cfg_pin(&desc, p))
                .collect::<Vec<_>>());
            t["about"] = json!(words_of(m, b));
            if running {
                t["now"] = now(m, b);
            }
            t
        })
        .collect::<Vec<_>>())
}

/// Where a buffer stands now: {"through": bool, "compressed": mm, "advance", "trailing"} (the switches' closing, as printer_boards.c has it).
pub fn now(m: &Machine, b: &Value) -> Value {
    let head = b["head"].as_u64().unwrap_or(0) as usize;
    let travel = b["travel"].as_f64().unwrap_or(TRAVEL);
    let file = crate::attach::feed_file(&m.run_dir(), head);
    let um = std::fs::read(&file)
        .ok()
        .filter(|d| d.len() >= 56 && d[..4] != [0, 0, 0, 0])
        .map(|d| i32::from_le_bytes([d[48], d[49], d[50], d[51]]));
    match um {
        Some(u) if u >= 0 => {
            let x = u as f64 / 1000.0;
            json!({"through": true, "compressed": (x * 10.0).round() / 10.0, "advance": x >= travel - 2.0, "trailing": x <= 2.0})
        }
        _ => json!({"through": false, "compressed": travel / 2.0, "advance": false, "trailing": false}),
    }
}

pub fn tree_lines(t: &Value) -> Vec<String> {
    let list = t.as_array().cloned().unwrap_or_default();
    if list.is_empty() {
        return Vec::new();
    }
    let mut out = vec!["Buffers in the tubes".to_string()];
    for b in &list {
        let now = match b["now"].as_object() {
            Some(n) if n["through"] == true => format!(
                " - now {} mm compressed{}{}",
                n["compressed"],
                if n["advance"] == true { ", advance closed" } else { "" },
                if n["trailing"] == true { ", trailing closed" } else { "" }
            ),
            Some(_) => " - no filament through it".into(),
            None => String::new(),
        };
        out.push(format!("  {}  {}{now}", text(b, "name"), text(b, "about")));
    }
    out
}

pub fn catalogue_lines() -> Vec<String> {
    vec![
        "Buffers (in the tube of an attached box routed to a head; AFC's [AFC_buffer]):".to_string(),
        format!("  buffer    on=tN advance=PIN trailing=PIN (two switches) | fps=PIN (a pressure sensor), travel=MM ({TRAVEL} by default)"),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn converter_inputs() {
        assert_eq!(adc_channel("gd32f303", "PA3"), Some(3));
        assert_eq!(adc_channel("stm32f103", "PB1"), Some(9));
        assert_eq!(adc_channel("at32f403a", "PC5"), Some(15));
        assert_eq!(adc_channel("gd32e230", "PC0"), None);
        assert_eq!(adc_channel("stm32f103", "PA8"), None);
        assert_eq!(adc_channel("n32g455", "PA0"), None);
    }

    #[test]
    fn config_pins() {
        let desc = json!({"mcus": [{"name": "mcu"}, {"name": "e0"}]});
        let cfg = crate::cfg::parse(
            "[fan_generic exhaust_fan]\npin: !PA8\n[filament_motion_sensor e0_filament]\nswitch_pin: e0:PA1\n#x: PA2\n",
            std::path::Path::new("."),
        );
        assert_eq!(config_uses(&cfg, &desc, "0:PA8").as_deref(), Some("fan_generic exhaust_fan"));
        assert_eq!(config_uses(&cfg, &desc, "1:PA1").as_deref(), Some("filament_motion_sensor e0_filament"));
        assert_eq!(config_uses(&cfg, &desc, "0:PA1"), None);
        assert_eq!(config_uses(&cfg, &desc, "0:PA2"), None);
    }

    #[test]
    fn described() {
        let sw = json!({"name": "buffer1", "head": 0, "kind": "switches", "pins": ["0:PA1", "1:PB3"], "travel": 40.0});
        let fps = json!({"name": "fps1", "head": 2, "kind": "fps", "pins": ["0:PA3"], "adc": {"mcu": 0, "channel": 3}, "travel": 30.0});
        let l = desc_list(&[sw.clone(), fps.clone()]);
        assert_eq!(l[0], json!({"head": 0, "travel": 40.0, "advance": "0:PA1", "trailing": "1:PB3"}));
        assert_eq!(l[1], json!({"head": 2, "travel": 30.0, "adc_mcu": 0, "adc_channel": 3}));
        assert_eq!(xbuf_lines_of(&[sw.clone(), fps.clone()], &[0, 1]), "xbuf 0 40\n");
        let desc = json!({"mcus": [{"name": "mcu"}, {"name": "nozzle"}]});
        let c = lines_for(&desc, &sw).join("\n");
        assert!(
            c.contains("advance_pin: ^!PA1")
                && c.contains("trailing_pin: ^!nozzle_mcu:PB3")
                && c.starts_with("[AFC_buffer buffer1]\n")
                && c.contains("[AFC_extruder extruder]\npin_tool_start: buffer\nbuffer: buffer1"),
            "{c}"
        );
        assert!(lines_for(&desc, &fps).join("\n").contains("type: FPS_PSF\nadc_pin: PA3"));
    }
}
