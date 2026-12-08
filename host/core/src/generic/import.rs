//! `scribbler hw import printer.cfg` (F5, stage 1): a draft machine file from any printer's printer.cfg,
//! what it cannot know marked as undecided ("draft": {"undecided": [...]}), for the user to settle.
//!
//! The machine file is the importer's (`hw::import::from_config`: cfg.rs's reading of printer.cfg); what is
//! added here is for a printer.cfg of no model this program knows:
//! - each chip's family: from the firmware given for it (`fw.NAME=klipper.bin`, its dictionary), else from its
//!   USB name (/dev/serial/by-id/usb-Klipper_stm32f446xx_...: marked), else `chip.NAME=FAMILY`; a chip with none
//!   of these is left out of the draft (marked). Nothing is run: a firmware file is only read for its dictionary;
//! - each chip's board: `board.NAME=PART` (a board of the parts library), else the library's one board with that
//!   chip on it (marked as a guess), else none (marked);
//! - what cfg.rs had to guess (its notes) and what the machine file's check finds, marked.
//!
//! printer.cfg is only read. The draft is written where the user says (--out), or shown.

use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::io::Write;
use std::path::{Path, PathBuf};

/// The families a chip of a generic printer may be said to be (`chip.NAME=`), and the name Klipper's
/// dictionary gives each (config MCU).
const FAMILIES: [(&str, &str); 2] = [("stm32f446", "stm32f446xx"), ("stm32g0b1", "stm32g0b1xx")];

/// The family of a chip by its USB name, as Klipper's USB serial names it (usb-Klipper_stm32f446xx_<number>-if00).
pub fn family_of_serial(serial: &str) -> Option<&'static str> {
    let mcu = serial.strip_prefix("/dev/serial/by-id/usb-Klipper_")?.split('_').next()?;
    FAMILIES.iter().find(|(_, m)| *m == mcu).map(|(f, _)| *f)
}

/// The one board of the parts library with a chip of that family on it.
fn board_with(family: &str) -> Option<String> {
    let all: Vec<String> = crate::hw::library::list("boards")
        .into_iter()
        .filter(|(id, b)| {
            !crate::hw::netlist::unknown::is_chip_board(id) && b["chips"].as_array().into_iter().flatten().any(|c| c["family"] == family)
        })
        .map(|(id, _)| id)
        .collect();
    (all.len() == 1).then(|| all[0].clone())
}

/// A stand-in program for a chip whose family is known but whose firmware was not given: only a dictionary
/// that names the chip (what cfg.rs reads of a firmware file). It never runs: the draft is not a printer.
fn stand_in(mcu: &str) -> Vec<u8> {
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    let _ = z.write_all(json!({"config": {"MCU": mcu}}).to_string().as_bytes());
    z.finish().unwrap_or_default()
}

/// The draft machine file of a printer.cfg. `options`: fw.NAME=FILE, chip.NAME=FAMILY, board.NAME=PART.
pub fn draft(cfg: &Path, options: &Value) -> Result<Value> {
    if !cfg.is_file() {
        bail!("{}: no such file", cfg.display());
    }
    let text = crate::cfg::read(cfg);
    let names = super::chips_of(&text);
    if names.is_empty() {
        bail!("{} names no controller chip ([mcu])", cfg.display());
    }
    let opt = |k: &str| options.get(k).and_then(Value::as_str);
    for k in options.as_object().into_iter().flatten().map(|(k, _)| k) {
        let Some((what, name)) = k.split_once('.') else { bail!("{k}: fw.NAME=FILE, chip.NAME=FAMILY or board.NAME=PART") };
        if !["fw", "chip", "board"].contains(&what) || !names.iter().any(|n| n == name) {
            bail!("{k}: printer.cfg's chips are {} (fw.NAME=FILE, chip.NAME=FAMILY, board.NAME=PART)", names.join(", "));
        }
    }
    let mut undecided: Vec<Value> = Vec::new();
    let mark = |u: &mut Vec<Value>, at: &str, what: String| u.push(json!({"at": at, "what": what}));
    // the chips' programs, each under its printer.cfg name, in a folder of this run's own
    let fw = std::env::temp_dir().join(format!("scribbler-import-{}-{}", std::process::id(), crate::machine::now() as u64));
    std::fs::create_dir_all(&fw)?;
    let made = (|| -> Result<Value> {
        let mut families: Vec<(String, &str)> = Vec::new();
        for name in &names {
            let section = if name == "mcu" { "mcu".to_string() } else { format!("mcu {name}") };
            let serial = text.get(&section).and_then(|s| s.get("serial")).map(|s| s.trim().to_string()).unwrap_or_default();
            if let Some(file) = opt(&format!("fw.{name}")) {
                let file = PathBuf::from(file);
                let mcu = crate::firmware::dictionary(&file)
                    .and_then(|d| d["config"]["MCU"].as_str().map(str::to_string))
                    .ok_or_else(|| anyhow!("fw.{name}={}: not a Klipper firmware (no dictionary in it)", file.display()))?;
                std::fs::copy(&file, fw.join(format!("{name}.bin")))?;
                if let Some((f, _)) = FAMILIES.iter().find(|(_, m)| mcu.starts_with(m)) {
                    families.push((name.clone(), f));
                }
                continue;
            }
            let family = match opt(&format!("chip.{name}")) {
                Some(f) => Some(
                    FAMILIES
                        .iter()
                        .find(|(x, _)| *x == f)
                        .map(|(x, _)| *x)
                        .ok_or_else(|| anyhow!("chip.{name}={f}: the families known are {}", FAMILIES.map(|(x, _)| x).join(", ")))?,
                ),
                None => {
                    let f = family_of_serial(&serial);
                    if let Some(f) = f {
                        mark(
                            &mut undecided,
                            name,
                            format!("chip \"{name}\": {f}, by its USB name (give fw.{name}=klipper.bin, its firmware, to be sure)"),
                        );
                    }
                    f
                }
            };
            match family {
                Some(f) => {
                    let mcu = FAMILIES.iter().find(|(x, _)| *x == f).map(|(_, m)| *m).unwrap_or(f);
                    std::fs::write(fw.join(format!("{name}.bin")), stand_in(mcu))?;
                    families.push((name.clone(), f));
                }
                None => mark(
                    &mut undecided,
                    name,
                    format!(
                        "chip \"{name}\": its family is unknown (give fw.{name}=klipper.bin or chip.{name}=FAMILY): left out of the draft"
                    ),
                ),
            }
        }
        if families.is_empty() {
            bail!("no chip of printer.cfg is one this program knows: give fw.NAME=klipper.bin (the firmware flashed into it) or chip.NAME=FAMILY ({})", FAMILIES.map(|(x, _)| x).join(", "));
        }
        let model = crate::machine::model("generic-cb1").unwrap_or(Value::Null);
        let mut hw = crate::hw::import::from_config(cfg, Some(&fw), &crate::hw::import::Context::of_model(&model))?;
        // the chips' boards, and simulated: there is no emulated model of these chips
        for b in hw["boards"].as_array_mut().into_iter().flatten() {
            let Some(chip) = b["chips"][0]["id"].as_str().map(str::to_string) else { continue };
            let Some(cfg_name) = names.iter().find(|n| crate::hw::import::short_name(n) == chip).cloned() else { continue };
            let family = families.iter().find(|(n, _)| *n == cfg_name).map(|(_, f)| *f);
            if family.is_some() {
                b["chips"][0]["run"] = json!(crate::simchips::SIMULATED);
            }
            if !b["part"].is_null() {
                continue;
            }
            match (opt(&format!("board.{cfg_name}")), family.and_then(board_with)) {
                (Some(part), _) => {
                    if crate::hw::library::board(part).is_none() {
                        bail!("board.{cfg_name}={part}: no such board in the parts library (`scribbler parts boards`)");
                    }
                    b["part"] = json!(part);
                }
                (None, Some(part)) => {
                    mark(&mut undecided, &cfg_name, format!("chip \"{cfg_name}\": on the board {part}, the library's one board with its chip (board.{cfg_name}=PART if not)"));
                    b["part"] = json!(part);
                }
                (None, None) => {
                    mark(&mut undecided, &cfg_name, format!("chip \"{cfg_name}\": its board is unknown (board.{cfg_name}=PART)"))
                }
            }
        }
        for n in hw["notes"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            mark(&mut undecided, "printer.cfg", n.to_string());
        }
        for i in crate::hw::check::check(&hw).iter().filter(|i| i.level != "info") {
            mark(&mut undecided, &i.at, format!("{}: {}", i.level, i.what));
        }
        hw["draft"] = json!({"from": cfg.file_name().unwrap_or_default().to_string_lossy(), "undecided": undecided,
                             "about": "made by `scribbler hw import` from a printer.cfg: what it could not know is under \"undecided\""});
        Ok(hw)
    })();
    let _ = std::fs::remove_dir_all(&fw);
    made
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn families_by_usb_name() {
        assert_eq!(family_of_serial("/dev/serial/by-id/usb-Klipper_stm32f446xx_3A0028001951303439363932-if00"), Some("stm32f446"));
        assert_eq!(family_of_serial("/dev/serial/by-id/usb-Klipper_stm32g0b1xx_1234-if00"), Some("stm32g0b1"));
        assert_eq!(family_of_serial("/dev/ttyS1"), None);
    }

    #[test]
    fn the_voron_drafted() {
        let dir = std::env::temp_dir().join(format!("scribbler-import-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let cfg = dir.join("printer.cfg");
        std::fs::write(&cfg, include_str!("voron24-octopus-ebb36.cfg")).unwrap();
        // the Octopus by its USB name; the EBB36 on CAN said to be a G0B1
        let hw = draft(&cfg, &json!({"chip.EBBCan": "stm32g0b1"})).unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        let boards = hw["boards"].as_array().unwrap();
        let part = |chip: &str| boards.iter().find(|b| b["chips"][0]["id"] == chip).map(|b| b["part"].clone());
        assert_eq!(part("mcu"), Some(json!("bigtreetech/octopus-v1.1")), "{boards:#?}");
        assert_eq!(part("EBBCan"), Some(json!("bigtreetech/ebb36-v1.2")));
        assert_eq!(hw["kinematics"]["type"], "corexy");
        let undecided: Vec<String> =
            hw["draft"]["undecided"].as_array().unwrap().iter().map(|u| u["what"].as_str().unwrap().to_string()).collect();
        assert!(undecided.iter().any(|u| u.contains("by its USB name")), "{undecided:#?}");
        assert!(undecided.iter().any(|u| u.contains("the library's one board")), "{undecided:#?}");
        // with nothing said of the chip on CAN, it is left out, marked
        let cfg2 = std::env::temp_dir().join(format!("scribbler-import-test2-{}.cfg", std::process::id()));
        std::fs::write(&cfg2, include_str!("voron24-octopus-ebb36.cfg")).unwrap();
        let hw = draft(&cfg2, &json!({})).unwrap();
        let _ = std::fs::remove_file(&cfg2);
        assert!(hw["draft"]["undecided"].as_array().unwrap().iter().any(|u| u["what"].as_str().unwrap().contains("left out of the draft")));
    }
}
