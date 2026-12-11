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
    // what its next start makes of the file: the same printer.json, byte for byte (a generic printer's description was
    // titled by its model's name already, as the file is)
    let now = m.dir.join("cfg-now").join("printer.cfg");
    let c = super::checked(&m, &now).unwrap();
    let (mut d, mut guesses) = (c.out.description, c.out.guesses);
    m.describe_rest_from(&mut d, &mut guesses, &now);
    assert_eq!(String::from_utf8(serde_json::to_vec_pretty(&d).unwrap()).unwrap(), String::from_utf8(has).unwrap());
    assert_eq!(file["title"], m.model()["name"]);
    assert!(!said[0].contains("title"), "{said:?}");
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

/// `create ... run=`: a generic printer's file is drafted while it is made, before run= is read - the run is set on
/// it afterwards, as `hw ID run all KIND` sets it; simulated on this model (not proven) takes --unproven.
#[test]
fn a_new_generic_printer_takes_the_run_it_was_made_with() {
    let mut m = generic_printer("runs");
    // (a program with a dictionary, which a simulated chip speaks by)
    let d = crate::simdict::tests::made_up("stm32f446xx", json!({}), &[], &[]);
    std::fs::write(m.dir.join("fw").join("mcu.bin"), crate::simdict::tests::program(&d)).unwrap();
    let d = crate::simdict::tests::made_up("stm32g0b1xx", json!({"CANBUS_FREQUENCY": 1000000}), &[], &[]);
    std::fs::write(m.dir.join("fw").join("EBBCan.bin"), crate::simdict::tests::program(&d)).unwrap();
    let _ = super::adopt::at_start(&mut m);
    assert!(super::adopted(&m.dir) && super::own::is_own(&m));
    let run_of = |m: &crate::machine::Machine, board: &str| {
        let text = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap();
        let file = super::jsonc::parse(&text).unwrap().value;
        (file["boards"][board]["chips"]["mcu"]["run"].clone(), file["boards"][board]["chips"]["mcu"]["unproven"].clone())
    };
    let said = std::cell::RefCell::new(Vec::new());
    super::adopt::at_create_with(&mut m, Some("emulated"), false, &|l| said.borrow_mut().push(l.to_string())).unwrap();
    // the Octopus emulated; the EBB36's G0B1 has no emulated model and stays simulated
    assert_eq!(run_of(&m, "main").0, "emulated");
    assert_eq!(run_of(&m, "ebbcan").0, "simulated");
    assert_eq!(m.meta["settings"]["preset_hardware"], "emulated");
    assert!(said.borrow().iter().any(|l| l.starts_with("chip mcu: emulated (it was simulated)")), "{:?}", said.borrow());
    assert!(!said.borrow().iter().any(|l| l.contains("erased")), "{:?}", said.borrow());
    // simulated: not without --unproven, and the error says how
    let e = super::adopt::at_create_with(&mut m, Some("simulated"), false, &|_| {}).unwrap_err().to_string();
    assert!(e.contains("--unproven") && e.contains("The printer was made"), "{e}");
    assert_eq!(run_of(&m, "main").0, "emulated");
    super::adopt::at_create_with(&mut m, Some("simulated"), true, &|_| {}).unwrap();
    assert_eq!(run_of(&m, "main"), (json!("simulated"), json!(true)));
    assert_eq!(m.meta["settings"]["preset_hardware"], "simulated");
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
            && !said[0].contains("unadopt"),
        "{said:?}"
    );
    // it runs from the drafted file now; the format 1 file and the printer.json it had are kept beside
    assert!(super::adopted(&m.dir) && m.dir.join(super::LOCK).exists());
    assert_eq!(std::fs::read_to_string(m.dir.join(super::BEFORE)).unwrap(), before);
    assert_eq!(serde_json::from_slice::<Value>(&std::fs::read(m.dir.join(super::LEGACY_JSON)).unwrap()).unwrap(), has);
    let record = super::adopt::moves(&m.dir);
    assert_eq!((record[0]["identical"].as_bool(), record[0]["drafted"].as_bool()), (Some(false), Some(true)));
    assert_eq!(record[0]["differences"].as_array().map(Vec::len), Some(1));
    let _ = std::fs::remove_dir_all(&m.dir);
}

/// Every part type of the library can be a part of a machine: it has a "netlist" block with a rule.
#[test]
fn every_part_type_has_a_netlist_description() {
    for (id, ty) in crate::hw::library::list("devices") {
        assert!(ty["netlist"]["rule"].is_string(), "{id}: no \"netlist\" block with a rule");
    }
    // a type the library does not have (one of the retired format 1 types): said, with the nearest names
    let text = r#"{"format": 3, "boards": {"host": {"is": "creality/nebula-pad"}, "main": {"is": "creality/ke-mainboard"}},
        "nets": [{"join": ["host.UART1", "main.HOST"]}],
        "parts": {"wiper": {"is": "toolhead/nozzle-wiper", "on": "main.mcu.PA8"}}, "mechanics": {}}"#;
    let e = read_text(text, &Defs::library())
        .map(|(_, i)| i.iter().map(|i| i.say()).collect::<Vec<_>>().join("\n"))
        .unwrap_or_else(|e| format!("{e:#}"));
    assert!(e.contains("no part type \"toolhead/nozzle-wiper\" in the library"), "{e}");
    // the common probes are parts, and so is an eddy probe that is a chip of its own on USB; an LDC1612 on one of
    // the printer's chips is kept in the file and not built
    for (is, rule) in [
        ("probe/switch", "probe"),
        ("probe/tap", "probe"),
        ("probe/bltouch", "touch"),
        ("probe/crtouch", "touch"),
        ("probe/btt-eddy", "eddy-probe"),
        ("sensor/ldc1612", "attachment"),
    ] {
        assert_eq!(crate::hw::library::device(is).unwrap()["netlist"]["rule"], rule, "{is}");
    }
}

const SKR: &str = include_str!("../../generic/skr-mini-e3-v3.cfg");

/// Four drivers on one serial line, each at its address (a BTT SKR Mini E3 V3.0): the import finds the board, every
/// part is on one of its connectors, each driver's address reaches printer.json, and the whole is what cfg.rs reads.
#[test]
fn drivers_that_share_a_serial_line_are_told_apart_by_their_addresses() {
    let dir = std::env::temp_dir().join(format!("scribbler-identity-skr-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    let fw = dir.join("fw");
    std::fs::create_dir_all(&fw).unwrap();
    let cfg = dir.join("printer.cfg");
    std::fs::write(&cfg, SKR).unwrap();
    std::fs::write(fw.join("mcu.bin"), dict_only(json!({"MCU": "stm32g0b1xx"}))).unwrap();
    let options = Options { fw: Some(fw.clone()), title: Some("x".into()), ..Options::default() };
    let d = draft(&cfg, &options).unwrap();
    let f = &d.file;
    assert_eq!(f["boards"]["main"]["is"], "bigtreetech/skr-mini-e3-v3", "{}", d.said.join("\n"));
    assert!(f["draft"]["chips"][0]["fit"].as_str().unwrap().starts_with("25 of 25 lines"), "{}", f["draft"]["chips"][0]);
    // every part on a connector of the board, none on a raw pin; the motors say nothing of their drivers (the
    // board's own lines and addresses are the configuration's)
    for (id, p) in f["parts"].as_object().unwrap() {
        let on = p["on"].as_str().unwrap_or_else(|| panic!("{id} is on raw pins: {p}"));
        assert_eq!(on.matches('.').count(), 1, "{id} is on a raw pin: {on}");
        assert!(p["driver"].is_null(), "{id}: {p}");
    }
    let on = |id: &str| f["parts"][id]["on"].as_str().unwrap_or_default().to_string();
    assert_eq!([on("stepper_x"), on("stepper_y"), on("stepper_z"), on("extruder")], ["main.XM", "main.YM", "main.ZAM", "main.EM"]);
    assert_eq!([on("hotend"), on("hotend_temp"), on("bed_heater"), on("bed_temp")], ["main.E0", "main.TH0", "main.HB", "main.THB"]);
    assert_eq!([on("x_stop"), on("y_stop"), on("z_stop")], ["main.X_STOP", "main.Y_STOP", "main.Z_STOP"]);
    assert_eq!(f["draft"]["not_carried"], json!([]), "{}", d.said.join("\n"));
    // lowered: one entry for each driver, on the same two pins, with its address; each axis has its own
    let ours = lowered(&d.text, Some(&fw), &cfg);
    let drivers: Vec<(String, i64)> =
        ours["drivers"].as_array().unwrap().iter().map(|dr| (format!("{} {}", dr["tx"], dr["rx"]), dr["addr"].as_i64().unwrap())).collect();
    let line = "\"0:PC10\" \"0:PC11\"".to_string();
    assert_eq!(drivers, vec![(line.clone(), 0), (line.clone(), 2), (line.clone(), 1), (line, 3)]);
    let of_axis: Vec<i64> = ours["axes"].as_array().unwrap().iter().map(|a| a["driver"].as_i64().unwrap()).collect();
    assert_eq!(of_axis, vec![0, 1, 2, 3]);
    // ... byte for byte what cfg.rs reads of the same printer.cfg
    let (mut theirs, _) = crate::cfg::describe_with(&cfg, Some(&fw), &crate::cfg::Hints::default()).unwrap();
    theirs["name"] = json!("x");
    assert_eq!(serde_json::to_string_pretty(&ours).unwrap(), serde_json::to_string_pretty(&theirs).unwrap());

    // the config check: each section's uart_address against its driver's; on a shared line, a wrong address is
    // another motor's driver
    let addresses = |text: &str| {
        let defs = Defs::library();
        let doc = super::jsonc::parse(&d.text).unwrap();
        let (m, _) = read_text(&d.text, &defs).unwrap();
        let files = [("printer.cfg".to_string(), text.to_string())].into_iter().collect();
        let r = super::lint::check(&m, &doc, &defs, &super::lint::ghosts(&doc, &defs), &super::lint::Cfg::read(&files), "a test");
        r.findings
            .into_iter()
            .filter(|f| f.key.contains("uart_address"))
            .map(|f| (f.class, f.key, f.what, f.fix.map(|x| x.edits)))
            .collect::<Vec<_>>()
    };
    assert!(addresses(SKR).is_empty());
    let found = addresses(&SKR.replace("uart_address: 2", "uart_address: 1"));
    assert_eq!(
        found,
        [(
            super::lint::Class::Wrong,
            "wrong:tmc2209/stepper_y.uart_address=1".to_string(),
            "the firmware talks to stepper_y's driver at address 1; on the board (drv_y) it has address 2, and 1 is stepper_z's driver: \
             the firmware will set up stepper_z's driver as stepper_y's"
                .to_string(),
            Some(vec![("parts.stepper_y.driver.set.address".to_string(), json!(1))])
        )]
    );
    // X has address 0: Klipper's default without the line
    assert!(addresses(&SKR.replace("uart_address: 0\n", "")).is_empty());

    // a printer whose configuration has a driver at another address than the board's says so on the motor
    let moved = SKR
        .replace("uart_address: 3", "uart_address: 1")
        .replace("uart_address: 1\nrun_current: 0.580", "uart_address: 3\nrun_current: 0.580");
    std::fs::write(&cfg, &moved).unwrap();
    let d2 = draft(&cfg, &options).unwrap();
    assert_eq!(d2.file["parts"]["stepper_z"]["driver"], json!({"set": {"address": 3}}), "{}", d2.text);
    assert_eq!(d2.file["parts"]["extruder"]["driver"], json!({"set": {"address": 1}}));
    assert_eq!(lowered(&d2.text, Some(&fw), &cfg)["drivers"][2]["addr"], 3);

    // what is wrong is said: two drivers at one address on the line; an address no TMC2209 has; a parameter it has not
    let says = |change: &dyn Fn(&mut Value), what: &str| {
        let mut file = d.file.clone();
        change(&mut file);
        let said = match read_text(&crate::jsonfmt::to_string(&file), &Defs::library()) {
            Ok((_, issues)) => issues.iter().map(|i| format!("{}: {}", i.path, i.what)).collect::<Vec<_>>().join("\n"),
            Err(e) => e.to_string(),
        };
        assert!(said.contains(what), "wanted \"{what}\" in:\n{said}");
    };
    says(&|f| f["parts"]["stepper_y"]["driver"] = json!({"set": {"address": 0}}), "already has address 0");
    says(&|f| f["parts"]["stepper_y"]["driver"] = json!({"set": {"address": 7}}), "7 is not one of");
    says(&|f| f["parts"]["stepper_y"]["driver"] = json!({"set": {"speed": 1}}), "has no parameter \"speed\"");
    // on raw pins the motor names its driver with the address
    std::fs::write(&cfg, SKR).unwrap();
    let board = [("mcu".to_string(), "generic/chip-stm32g0b1".to_string())].into_iter().collect();
    let raw = draft(&cfg, &Options { fw: Some(fw.clone()), title: Some("x".into()), board, ..Options::default() }).unwrap();
    assert_eq!(raw.file["parts"]["stepper_y"]["driver"], json!({"is": "driver/tmc2209", "set": {"address": 2}}));
    assert_eq!(serde_json::to_string_pretty(&lowered(&raw.text, Some(&fw), &cfg)).unwrap(), serde_json::to_string_pretty(&theirs).unwrap());
    let _ = std::fs::remove_dir_all(&dir);
}

/// An eddy probe that is a Klipper chip of its own on USB (a BTT Eddy): the import raises [probe_eddy_current] and
/// its [mcu] into one part, and a start fits that part exactly as it fits an attached probe - one description.
#[test]
fn an_eddy_probe_of_the_file_is_fitted_as_an_attached_one_is() {
    let dir = std::env::temp_dir().join(format!("scribbler-identity-eddy-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    let fw = dir.join("fw");
    std::fs::create_dir_all(&fw).unwrap();
    let cfg = dir.join("printer.cfg");
    let eddy = "\n[mcu eddy]\nserial: /dev/serial/by-id/usb-Klipper_rp2040_0123456789ABCDEF-if00\n\n\
        [probe_eddy_current btt_eddy]\nsensor_type: ldc1612\ni2c_mcu: eddy\ni2c_bus: i2c0f\nx_offset: -20\ny_offset: 5.5\nz_offset: 2.5\n\n\
        [temperature_probe btt_eddy]\nsensor_type: Generic 3950\nsensor_pin: eddy:gpio26\n\n\
        [temperature_sensor btt_eddy_mcu]\nsensor_type: temperature_mcu\nsensor_mcu: eddy\n";
    std::fs::write(&cfg, format!("{SKR}{eddy}")).unwrap();
    std::fs::write(fw.join("mcu.bin"), dict_only(json!({"MCU": "stm32g0b1xx"}))).unwrap();
    let options = Options { fw: Some(fw.clone()), title: Some("x".into()), ..Options::default() };
    let d = draft(&cfg, &options).unwrap();
    let f = &d.file;
    // one part for the probe and its chip, in the host board's USB socket; the chip is no board of the machine
    assert_eq!(
        f["parts"]["btt_eddy"],
        json!({"is": "probe/btt-eddy", "on": "host.USB", "cfg": "probe_eddy_current btt_eddy", "set": {"x_offset": -20, "y_offset": 5.5}}),
        "{}",
        d.said.join("\n")
    );
    assert_eq!(f["boards"].as_object().unwrap().len(), 2, "{}", f["boards"]);
    assert_eq!((&f["draft"]["not_carried"], &f["draft"]["unread"]), (&json!([]), &json!([])), "{}", d.said.join("\n"));
    assert!(d.said.iter().all(|l| !l.contains("chip eddy")), "{}", d.said.join("\n"));
    // lowered: the record `attach` would keep, under the description's own key ...
    let ours = lowered(&d.text, Some(&fw), &cfg);
    let record = json!({"name": "btt_eddy", "type": "btt-eddy", "on": "usb", "pins": [], "x_offset": -20.0, "y_offset": 5.5, "z": 2.5, "seed": 1, "chip": "eddy"});
    assert_eq!(ours[crate::probes::FITTED], json!([record]));
    // ... and nothing else differs from the same printer without the probe
    std::fs::write(&cfg, SKR).unwrap();
    let plain = lowered(&draft(&cfg, &options).unwrap().text, Some(&fw), &cfg);
    let mut without = ours.clone();
    without.as_object_mut().unwrap().remove(crate::probes::FITTED);
    assert_eq!(without, plain);
    // a start fits it: the same chip and the same probe as from an attached probe of the same figures
    let firmware = dir.join("eddy.uf2");
    std::fs::write(&firmware, b"x").unwrap();
    let said = std::cell::RefCell::new(Vec::new());
    let say = |l: &str| said.borrow_mut().push(l.to_string());
    let (mut from_part, mut from_attached) = (ours.clone(), plain.clone());
    // (what a start adds after the bridge's keys stays where it is: the two are the same text)
    from_part["heat"] = json!({"fast": 20.0});
    from_attached["heat"] = json!({"fast": 20.0});
    crate::probes::fit_these(&mut from_part, &[], &say, &|_| firmware.clone());
    crate::probes::fit_these(&mut from_attached, std::slice::from_ref(&record), &say, &|_| firmware.clone());
    assert_eq!(serde_json::to_string_pretty(&from_part).unwrap(), serde_json::to_string_pretty(&from_attached).unwrap());
    assert!(from_part.get(crate::probes::FITTED).is_none() && said.borrow().is_empty(), "{:?}", said.borrow());
    let chip = from_part["mcus"].as_array().unwrap().last().unwrap().clone();
    assert_eq!((&chip["name"], &chip["family"], &chip["attached"]), (&json!("eddy"), &json!("rp2040"), &json!("btt_eddy")));
    assert_eq!(from_part["probes"], json!([{"name": "btt_eddy", "kind": "eddy", "chip": 1, "off": [-20.0, 5.5], "z": 2.5, "seed": 1}]));
    // an attached eddy probe beside the file's own: the file's is fitted, the attached one is not, and that is said
    let mut both = ours.clone();
    let mut other = record.clone();
    other["name"] = json!("btt-eddy");
    both["heat"] = json!({"fast": 20.0});
    crate::probes::fit_these(&mut both, &[other], &say, &|_| firmware.clone());
    assert_eq!(both, from_part);
    assert!(
        said.borrow().len() == 1 && said.borrow()[0].contains("has an eddy probe of its own (the part \"btt_eddy\")"),
        "{:?}",
        said.borrow()
    );
    // how its chip runs, and its figures, are the part's to say; a second such probe is refused
    let text = d.text.replace("\"x_offset\": -20", "\"z\": 3, \"seed\": 7, \"x_offset\": -20");
    let mut file: Value = super::jsonc::parse(&text).unwrap().value;
    file["parts"]["btt_eddy"]["run"] = json!("simulated");
    let again = lowered(&file.to_string(), Some(&fw), &cfg);
    let r = &again[crate::probes::FITTED][0];
    assert_eq!((&r["z"], &r["seed"], &r["kind"]), (&json!(3.0), &json!(7), &json!("simulated")));
    file["parts"]["second"] = json!({"is": "probe/btt-eddy", "on": "host.USB", "shared": true});
    let defs = Defs::library();
    let refused = match read_text(&file.to_string(), &defs) {
        Ok((m, issues)) if issues.iter().all(|i| i.level != Level::Error) => {
            bridge::lower(&m, &defs, Some(&fw), Some(&crate::cfg::read(&cfg))).err().unwrap_or_default().join("\n")
        }
        Ok((_, issues)) => issues.iter().map(|i| i.say()).collect::<Vec<_>>().join("\n"),
        Err(e) => format!("{e:#}"),
    };
    // (the reader refuses it for the socket it is in; on a board with two sockets the bridge refuses the second probe)
    assert!(refused.contains("has part \"btt_eddy\" in it already") || refused.contains("one at a time"), "{refused}");
    // an LDC1612 on one of the printer's own chips: no part, and the reason is said
    let on_board = eddy.replace("i2c_mcu: eddy", "i2c_mcu: mcu").replace("i2c_bus: i2c0f", "i2c_bus: i2c3_PB3_PB4\nintb_pin: PA3");
    std::fs::write(&cfg, format!("{SKR}{on_board}")).unwrap();
    let d = draft(&cfg, &options).unwrap();
    let _ = std::fs::remove_dir_all(&dir);
    assert!(d.file["parts"]["btt_eddy"].is_null());
    let unread = d.file["draft"]["unread"].to_string();
    assert!(unread.contains("probe_eddy_current btt_eddy") && unread.contains("sensor/ldc1612"), "{unread}");
}
