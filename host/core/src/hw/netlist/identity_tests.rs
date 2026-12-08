//! Chips on USB and CAN (`identity`), and a printer of the user's own from its printer.cfg to a format 3 file.

use super::draft::{draft, Options};
use super::{bridge, read_text, Defs, Level};
use serde_json::{json, Value};
use std::io::Write;
use std::path::{Path, PathBuf};

const VORON: &str = include_str!("../../generic/voron24-octopus-ebb36.cfg");

/// A stand-in firmware file: only a dictionary (what is read of one); never run.
pub(super) fn dict_only(config: Value) -> Vec<u8> {
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    z.write_all(json!({"config": config}).to_string().as_bytes()).unwrap();
    z.finish().unwrap()
}

/// A folder with the Voron's printer.cfg and its two chips' firmware in fw/, as a generic printer has them.
pub(super) fn voron(name: &str) -> (PathBuf, PathBuf, PathBuf) {
    let dir = std::env::temp_dir().join(format!("scribbler-identity-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    let fw = dir.join("fw");
    std::fs::create_dir_all(&fw).unwrap();
    let cfg = dir.join("printer.cfg");
    std::fs::write(&cfg, VORON).unwrap();
    std::fs::write(fw.join("mcu.bin"), dict_only(json!({"MCU": "stm32f446xx"}))).unwrap();
    std::fs::write(fw.join("EBBCan.bin"), dict_only(json!({"MCU": "stm32g0b1xx", "CANBUS_FREQUENCY": 1000000}))).unwrap();
    (dir, cfg, fw)
}

fn lowered(text: &str, fw: Option<&Path>, cfg: &Path) -> Value {
    let defs = Defs::library();
    let (m, issues) = read_text(text, &defs).unwrap();
    assert!(issues.iter().all(|i| i.level != Level::Error), "{issues:#?}");
    let config = crate::cfg::read(cfg);
    bridge::lower(&m, &defs, fw, Some(&config)).unwrap().description
}

#[test]
fn a_chip_on_usb_and_one_on_can_are_carried_and_lowered_as_cfg_rs_has_them() {
    let (dir, cfg, fw) = voron("chips");
    let d = draft(&cfg, &Options { fw: Some(fw.clone()), ..Options::default() }).unwrap();
    let f = &d.file;
    // the chip on USB: its number beside it, the device on its line
    assert_eq!(f["boards"]["main"]["chips"]["mcu"]["uid"], "3A0028001951303439363932", "{}", d.text);
    assert_eq!(f["nets"][0]["join"], json!(["host", "main.HOST"]));
    assert!(f["nets"][0]["device"].as_str().unwrap().starts_with("/dev/serial/by-id/usb-Klipper_stm32f446xx_"));
    // the chip on CAN is in the draft: its canbus_uuid beside it, its line a CAN bus at the firmware's rate
    let head = f["boards"]["ebbcan"]["chips"]["mcu"].clone();
    assert_eq!((&head["name"], &head["canbus_uuid"]), (&json!("EBBCan"), &json!("4b194b3a6c2d")), "{}", d.text);
    assert_eq!(f["nets"][1], json!({"join": ["host", "ebbcan.HOST"], "can": {"bitrate": 1000000}}));
    assert!(!d.said.iter().any(|l| l.contains("left out")), "{}", d.said.join("\n"));
    // lowered: each chip's entry as cfg.rs writes it, key for key
    let (theirs, _) = crate::cfg::describe_with(&cfg, Some(&fw), &crate::cfg::Hints::default()).unwrap();
    let ours = lowered(&d.text, Some(&fw), &cfg);
    assert_eq!(serde_json::to_string(&ours["mcus"]).unwrap(), serde_json::to_string(&theirs["mcus"]).unwrap());
    assert_eq!(ours["mcus"][1]["serial"], Value::Null);
    assert_eq!(ours["mcus"][1]["can_bitrate"], 1000000);
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn the_firmware_s_bit_rate_goes_before_the_file_s() {
    let (dir, cfg, fw) = voron("rate");
    let d = draft(&cfg, &Options { fw: Some(fw.clone()), ..Options::default() }).unwrap();
    let mut slow = d.file.clone();
    slow["nets"][1]["can"]["bitrate"] = json!(500000);
    let slow = crate::jsonfmt::to_string(&slow);
    // with the firmware: its rate, and that is said
    assert_eq!(lowered(&slow, Some(&fw), &cfg)["mcus"][1]["can_bitrate"], 1000000);
    let defs = Defs::library();
    let (m, _) = read_text(&slow, &defs).unwrap();
    let out = bridge::lower(&m, &defs, Some(&fw), None).unwrap();
    assert!(
        out.from_firmware.iter().any(|l| l.contains("EBBCan") && l.contains("1000000") && l.contains("500000")),
        "{:?}",
        out.from_firmware
    );
    // a firmware that says none: the file's
    std::fs::write(fw.join("EBBCan.bin"), dict_only(json!({"MCU": "stm32g0b1xx"}))).unwrap();
    assert_eq!(lowered(&slow, Some(&fw), &cfg)["mcus"][1]["can_bitrate"], 500000);
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn what_is_wrong_with_a_chip_s_identity_is_said() {
    let (dir, cfg, fw) = voron("wrong");
    let d = draft(&cfg, &Options { fw: Some(fw), ..Options::default() }).unwrap();
    let errors = |text: &str| -> Vec<String> {
        match read_text(text, &Defs::library()) {
            Ok((_, issues)) => issues.iter().filter(|i| i.level == Level::Error).map(|i| i.say()).collect(),
            Err(e) => vec![format!("{e:#}")],
        }
    };
    let has = |text: &str, what: &str| {
        let e = errors(text);
        assert!(e.iter().any(|l| l.contains(what)), "{what}: {e:#?}");
    };
    // the file with one thing changed, as text
    let with = |change: &dyn Fn(&mut Value)| {
        let mut f = d.file.clone();
        change(&mut f);
        crate::jsonfmt::to_string(&f)
    };
    has(&with(&|f| f["boards"]["main"]["chips"]["mcu"]["uid"] = json!("3A0028")), "24 hex digits");
    has(&with(&|f| f["boards"]["ebbcan"]["chips"]["mcu"]["canbus_uuid"] = json!("4b19")), "12 hex digits");
    // a canbus_uuid without the bus, a bus without the canbus_uuid
    has(&with(&|f| f["nets"][1] = json!({"join": ["host", "ebbcan.HOST"], "device": "/dev/ttyACM1"})), "is no CAN bus");
    has(&with(&|f| f["boards"]["ebbcan"]["chips"]["mcu"] = json!({"name": "EBBCan"})), "has no \"canbus_uuid\"");
    has(&with(&|f| f["nets"][1]["can"] = json!({"bitrate": 0})), "bit rate");
    has(&with(&|f| f["nets"][1]["can"] = json!({"adapter": "peak"})), "candlelight");
    has(&with(&|f| f["nets"][1]["device"] = json!("/dev/ttyACM1")), "not both");
    has(&with(&|f| f["nets"][1]["can"] = json!({"speed": 1})), "\"speed\" is not a key");
    assert_eq!(
        super::identity::uid_of_device("/dev/serial/by-id/usb-Klipper_stm32f446xx_3a0028001951303439363932-if00").as_deref(),
        Some("3A0028001951303439363932")
    );
    assert_eq!(super::identity::uid_of_device("/dev/ttyACM0"), None);
    let _ = std::fs::remove_dir_all(&dir);
}

/// The whole of it: the Voron's printer.cfg as a format 3 file gives the printer.json cfg.rs gives, byte for byte.
#[test]
fn a_printer_of_the_user_s_own_lowers_byte_for_byte() {
    let (dir, cfg, fw) = voron("whole");
    let d =
        draft(&cfg, &Options { fw: Some(fw.clone()), title: Some("Creality printer, from x/printer.cfg".into()), ..Options::default() })
            .unwrap();
    let (mut theirs, _) = crate::cfg::describe_with(&cfg, Some(&fw), &crate::cfg::Hints::default()).unwrap();
    theirs["name"] = json!("Creality printer, from x/printer.cfg");
    let ours = lowered(&d.text, Some(&fw), &cfg);
    let diff = super::draft::differences(&theirs, &ours);
    assert!(diff.is_empty(), "{diff:?}\n{}", d.said.join("\n"));
    assert_eq!(serde_json::to_string_pretty(&ours).unwrap(), serde_json::to_string_pretty(&theirs).unwrap());
    // the two boards are BTT's own, found by their connectors: the Octopus's motors in its driver sockets, each
    // naming its driver module; a "stalled" line on an end switch input is the part's own
    let f = &d.file;
    assert_eq!(
        (&f["boards"]["main"]["is"], &f["boards"]["ebbcan"]["is"]),
        (&json!("bigtreetech/octopus-v1.1"), &json!("bigtreetech/ebb36-v1.2"))
    );
    assert_eq!(f["parts"]["stepper_x"]["on"], "main.MOTOR0");
    assert_eq!(f["parts"]["stepper_x"]["driver"], json!({"is": "driver/tmc2209", "diag": "main.mcu.PG6"}));
    assert_eq!((&f["parts"]["stepper_z"]["on"], &f["parts"]["stepper_z"]["driver"]), (&json!("main.MOTOR2"), &json!("driver/tmc2209")));
    assert_eq!((&f["parts"]["extruder"]["on"], &f["parts"]["hotend"]["on"]), (&json!("ebbcan.E_MOTOR"), &json!("ebbcan.HOTEND0")));
    assert_eq!((&f["parts"]["bed_heater"]["on"], &f["parts"]["bed_temp"]["on"]), (&json!("main.BED_OUT"), &json!("main.TB")));
    let _ = std::fs::remove_dir_all(&dir);
}

/// A generic printer as a start leaves it while it follows its printer.cfg: its configuration's copy, its chips'
/// firmware, the printer.json of that start and the format 1 file made beside it.
fn generic_printer(name: &str) -> crate::machine::Machine {
    let (dir, cfg, fw) = voron(name);
    std::fs::create_dir_all(dir.join("cfg-now")).unwrap();
    let now = dir.join("cfg-now").join("printer.cfg");
    std::fs::rename(&cfg, &now).unwrap();
    let m = crate::machine::Machine {
        id: format!("own-test-{name}"),
        dir,
        meta: json!({"name": name, "model": "generic-cb1", "settings": {"chips": "simulated", "network": "none"}}),
    };
    m.save().unwrap();
    let (mut d, mut guesses) = crate::cfg::describe_with(&now, Some(&fw), &crate::cfg::Hints::of_model(&m.model())).unwrap();
    // (a format 1 file as an earlier version left it: known by its "format" only, and kept beside the new one)
    let format1 = json!({"format": 1, "name": name, "model": "generic-cb1", "boards": [], "parts": []});
    std::fs::write(m.dir.join(crate::hw::FILE), serde_json::to_vec_pretty(&format1).unwrap()).unwrap();
    m.describe_rest_from(&mut d, &mut guesses, &now);
    std::fs::write(m.dir.join("printer.json"), serde_json::to_vec_pretty(&d).unwrap()).unwrap();
    m
}

#[test]
fn a_generic_printer_on_a_format_1_file_moves_to_format_3_at_its_next_start() {
    let mut m = generic_printer("moves");
    let has = std::fs::read(m.dir.join("printer.json")).unwrap();
    assert!(!super::adopted(&m.dir));
    let said = super::adopt::at_start(&mut m);
    assert_eq!(said.len(), 1, "{said:#?}");
    assert!(
        said[0].contains("was given its own hardware file")
            && said[0].contains("drafted from its printer.cfg")
            && said[0].contains("byte for byte")
            && said[0].contains(super::BEFORE),
        "{said:?}"
    );
    // the format 3 file is the printer's now, the format 1 file kept beside it, the printer.json it had kept too
    assert!(super::adopted(&m.dir));
    let before: Value = crate::jsonfmt::from_str(&std::fs::read_to_string(m.dir.join(super::BEFORE)).unwrap()).unwrap();
    assert_eq!(before["format"], 1);
    assert_eq!(std::fs::read(m.dir.join(super::LEGACY_JSON)).unwrap(), has);
    assert!(m.dir.join(super::LOCK).is_file());
    // how its chips run is in the file, no longer in its settings; both simulated, the one way a generic board's run
    let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap();
    let file = super::jsonc::parse(&text).unwrap().value;
    assert_eq!(file["boards"]["main"]["chips"]["mcu"]["run"], "simulated");
    assert_eq!(file["boards"]["ebbcan"]["chips"]["mcu"]["run"], "simulated");
    assert!(m.meta["settings"].get("chips").is_none());
    assert!(super::review::is_draft(&file));
    // what its next start makes of the file: the same printer.json, byte for byte
    let now = m.dir.join("cfg-now").join("printer.cfg");
    let c = super::checked(&m, &now).unwrap();
    let (mut d, mut guesses) = (c.out.description, c.out.guesses);
    m.describe_rest_from(&mut d, &mut guesses, &now);
    assert_eq!(String::from_utf8(serde_json::to_vec_pretty(&d).unwrap()).unwrap(), String::from_utf8(has).unwrap());
    // the config check finds both chips where printer.cfg expects them, the one on CAN by its canbus_uuid
    let report = super::lint::of_printer(&m, false).unwrap();
    let found: Vec<String> = report.findings.iter().map(|f| format!("{:?} {} {}", f.class, f.key, f.what)).collect();
    assert!(!found.iter().any(|f| f.contains("mcu") && (f.contains("serial") || f.contains("canbus_uuid"))), "{found:#?}");
    // the move is in its record, and a start has nothing more to do
    let moves = super::adopt::moves_said(&m).join("\n");
    assert!(moves.contains("a hardware file drafted from its printer.cfg") && moves.contains("automatically at its start"), "{moves}");
    assert!(super::adopt::at_start(&mut m).is_empty());
    let _ = std::fs::remove_dir_all(&m.dir);
}

#[test]
fn a_generic_printer_whose_draft_differs_moves_all_the_same_and_says_what_differs() {
    let mut m = generic_printer("differs");
    // (its printer.json has something the draft cannot give)
    let mut has: Value = serde_json::from_slice(&std::fs::read(m.dir.join("printer.json")).unwrap()).unwrap();
    has["bed_size"] = json!([123.0, 456.0]);
    std::fs::write(m.dir.join("printer.json"), serde_json::to_vec_pretty(&has).unwrap()).unwrap();
    let before = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap();
    // by hand, as a dry run: the differences listed, nothing switched
    let o = super::adopt::adopt(&mut m, true);
    // (a dry run by hand describes the printer anew, which this bare folder cannot: the start's own move is what is tested)
    assert!(o.is_err() || !o.unwrap().switched);
    assert_eq!(std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap(), before);
    let said = super::adopt::at_start(&mut m);
    assert_eq!(said.len(), 1, "{said:#?}");
    assert!(
        said[0].contains("drafted from its printer.cfg - the nearest match, marked as a draft")
            && said[0].contains("in 1 place(s)")
            && said[0].contains("bed")
            && said[0].contains("unadopt"),
        "{said:?}"
    );
    // it runs from the drafted file now; the format 1 file and the printer.json it had are kept beside
    assert!(super::adopted(&m.dir) && m.dir.join(super::LOCK).exists());
    assert_eq!(std::fs::read_to_string(m.dir.join(super::BEFORE)).unwrap(), before);
    assert_eq!(serde_json::from_slice::<Value>(&std::fs::read(m.dir.join(super::LEGACY_JSON)).unwrap()).unwrap(), has);
    let record = super::adopt::moves(&m.dir);
    assert_eq!((record[0]["identical"].as_bool(), record[0]["drafted"].as_bool()), (Some(false), Some(true)));
    assert_eq!(record[0]["differences"].as_array().map(Vec::len), Some(1));
    // ... and `unadopt` puts the files back
    super::adopt::unadopt(&mut m).unwrap();
    assert!(!super::adopted(&m.dir));
    assert_eq!(std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap(), before);
    assert_eq!(m.meta["settings"]["chips"], "simulated");
    let _ = std::fs::remove_dir_all(&m.dir);
}

/// Every part type of the library can be a part of a format 3 machine, or says how a format 3 file says it instead.
#[test]
fn every_part_type_has_a_format_3_description_or_says_what_stands_for_it() {
    let mut pointed = 0;
    for (id, ty) in crate::hw::library::list("devices") {
        let has = ty["netlist"]["rule"].is_string();
        let instead = ty["format3"].as_str();
        assert!(has != instead.is_some(), "{id}: a \"netlist\" block or a \"format3\" pointer, one of the two");
        pointed += instead.is_some() as usize;
    }
    assert_eq!(pointed, 11);
    // the reader says the pointer
    let text = r#"{"format": 3, "boards": {"host": {"is": "creality/nebula-pad"}, "main": {"is": "creality/ke-mainboard"}},
        "nets": [{"join": ["host.UART1", "main.HOST"]}],
        "parts": {"wiper": {"is": "toolhead/nozzle-wiper", "on": "main.mcu.PA8"}}, "mechanics": {}}"#;
    let e = read_text(text, &Defs::library())
        .map(|(_, i)| i.iter().map(|i| i.say()).collect::<Vec<_>>().join("\n"))
        .unwrap_or_else(|e| format!("{e:#}"));
    assert!(e.contains("is a format 1 part type") && e.contains("mechanics.wiper"), "{e}");
    // the common probes are parts now; an eddy probe is kept in the file and not built
    for (is, rule) in [
        ("probe/switch", "probe"),
        ("probe/tap", "probe"),
        ("probe/bltouch", "touch"),
        ("probe/crtouch", "touch"),
        ("probe/btt-eddy", "attachment"),
        ("sensor/ldc1612", "attachment"),
    ] {
        assert_eq!(crate::hw::library::device(is).unwrap()["netlist"]["rule"], rule, "{is}");
    }
}
