//! The file's `"boxes"`: read and checked, lowered to the description's "box" as the configuration's [box] gave
//! it, written by the import, carried to a printer made before the key, and compared by the config check.

use super::tests::{errors, printer, template_text};
use super::*;
use crate::hw::library;
use indexmap::IndexMap;

const HI: &str = "creality/hi";

/// What a Hi's configuration says of its chips, its filament switch and the boxes (as its box.cfg has it).
const HI_BOX: &str = "[mcu]\nserial: /dev/ttyS2\n[mcu nozzle_mcu]\nserial: /dev/ttyS3\n\
                      [filament_switch_sensor filament_sensor]\nswitch_pin: !nozzle_mcu:PB15\n\
                      [box]\nfilament_sensor: filament_sensor\nswitch_pin: !nozzle_mcu:PB1\n";

fn hi() -> String {
    template_text(HI, "A Hi")
}

fn machine(text: &str) -> Machine {
    read_text(text, &Defs::library()).unwrap_or_else(|e| panic!("{e}")).0
}

fn found(text: &str) -> Vec<String> {
    let doc = jsonc::parse(text).unwrap_or_else(|e| panic!("line {}: {}", e.line, e.what));
    read(&doc, &Defs::library()).1.iter().map(|i| format!("{}: {}", i.path, i.what)).collect()
}

fn config(text: &str) -> (std::path::PathBuf, crate::cfg::Config) {
    static N: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
    let dir = std::env::temp_dir().join(format!(
        "scribbler-boxes-cfg-{}-{}",
        std::process::id(),
        N.fetch_add(1, std::sync::atomic::Ordering::SeqCst)
    ));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("printer.cfg");
    std::fs::write(&path, text).unwrap();
    let cfg = crate::cfg::read(&path);
    (path, cfg)
}

#[test]
fn the_key_names_the_switch_the_boxes_feed_and_the_cutter_s_switch() {
    let text = hi();
    assert!(text.contains("\"boxes\": {\"feeds\": \"filament_sensor\", \"cutter_switch\": \"head.nozzle.PB1\"}"), "{text}");
    let m = machine(&text);
    let nozzle = m.chips.iter().position(|c| c.id == "nozzle").unwrap();
    assert_eq!(
        m.boxes,
        Some(boxes::Boxes { feeds: Some("filament_sensor".into()), cutter_switch: Some(Pin { chip: nozzle, pin: "PB1".into() }) })
    );
    // one signal of a connector, and the machine's own cutter switch part by its name (the Ender-3 V4)
    let v4 = template_text("creality/ender3-v4", "A V4");
    assert!(v4.contains("\"cutter_switch\": \"cut_switch\""));
    let by_part = machine(&v4);
    let pin = by_part.part("cut_switch").unwrap().signals["signal"].clone();
    assert_eq!(by_part.boxes.as_ref().unwrap().cutter_switch, Some(pin.clone()));
    let by_signal = machine(&v4.replace("\"cutter_switch\": \"cut_switch\"", "\"cutter_switch\": \"head.CUT_SWITCH.signal\""));
    assert_eq!(by_signal.boxes.unwrap().cutter_switch, Some(pin));
    // a file without the key has none; a board that is not fitted takes the switch's pin along
    assert_eq!(machine(&template_text("creality/k1c", "A K1C")).boxes, None);
    let off = machine(&text.replacen("\"head\": {", "\"head\": {\"enabled\": false, ", 1));
    assert_eq!(off.boxes.unwrap().cutter_switch, None);
}

#[test]
fn a_key_that_names_nothing_of_the_machine_is_an_error_with_its_line() {
    let text = hi();
    let t = text.replace("\"feeds\": \"filament_sensor\"", "\"feeds\": \"hotend\"");
    assert!(
        errors(&t)[0].contains("boxes.feeds: \"hotend\" is not a filament switch of this machine")
            && errors(&t)[0].contains("(filament_sensor)"),
        "{:?}",
        errors(&t)
    );
    let t = text.replace("\"head.nozzle.PB1\"", "\"head.nozzle.PZ1\"");
    assert!(errors(&t)[0].contains("boxes.cutter_switch: head.nozzle.PZ1: a gd32f303 has no pin PZ1"), "{:?}", errors(&t));
    let t = text.replace("\"head.nozzle.PB1\"", "\"tail.nozzle.PB1\"");
    assert!(errors(&t)[0].contains("boxes.cutter_switch: the machine has no board \"tail\""), "{:?}", errors(&t));
    let t = text.replace("\"head.nozzle.PB1\"", "\"cutter\"");
    assert!(errors(&t)[0].contains("boxes.cutter_switch: \"cutter\" is not a cutter switch of this machine"), "{:?}", errors(&t));
    // a pin a part has already, and a key the block does not have: the strict check's
    let t = text.replace("\"head.nozzle.PB1\"", "\"head.nozzle.PB15\"");
    assert!(
        found(&t).iter().any(|f| f.starts_with("boxes.cutter_switch: head.nozzle.PB15 is already used by part \"filament_sensor\"")),
        "{:?}",
        found(&t)
    );
    let t = text.replace("\"feeds\": \"filament_sensor\"", "\"feed\": \"filament_sensor\"");
    assert!(found(&t).iter().any(|f| f.starts_with("boxes.feed: \"feed\" is not a key of")), "{:?}", found(&t));
}

#[test]
fn the_file_gives_the_coupling_the_configuration_gave() {
    // the Hi: the first inverted filament switch, the cutter's switch on the tool head's PB1
    let m = machine(&hi());
    let d = bridge::lower(&m, &Defs::library(), None, None).unwrap().description;
    let (path, cfg) = config(HI_BOX);
    assert_eq!(boxes::coupling(&m, &d), json!({"filament": 0, "cut_switch": "1:PB1"}));
    assert_eq!(
        serde_json::to_string(&boxes::coupling(&m, &d)).unwrap(),
        serde_json::to_string(&crate::cfg::box_coupling(&path, &d)).unwrap()
    );
    // what the import reads of that configuration is the template's key
    assert_eq!(boxes::key_from_config(&m, &cfg), library::get("printers", HI).unwrap()["machine"].get("boxes").cloned());
    // a machine with two such switches, the boxes feeding the second (a K1C's tool head switch)
    let k1c = template_text("creality/k1c", "A K1C").replacen(
        "\"mechanics\":",
        "\"boxes\": {\"feeds\": \"filament_sensor_2\"},\n  \"mechanics\":",
        1,
    );
    let m = machine(&k1c);
    let d = bridge::lower(&m, &Defs::library(), None, None).unwrap().description;
    assert_eq!(d["held_low"], json!({"0": "0:PC15", "1": "1:PA10"}));
    assert_eq!(boxes::coupling(&m, &d), json!({"filament": 1, "cut_switch": null}));
    // no key: the first switch and no cutter switch, as a configuration without [box] gave
    let m = machine(&template_text("creality/k1c", "A K1C"));
    assert_eq!(boxes::coupling(&m, &d), json!({"filament": 0, "cut_switch": null}));
    // a K3 has the cutter's switch in a section [cut]
    let m = machine(&template_text("creality/k3", "A K3"));
    let (_, cfg) = config(
        "[mcu]\nserial: /dev/ttyS2\n[mcu nozzle_mcu]\nserial: /dev/ttyS3\n[filament_switch_sensor filament_sensor]\n\
         switch_pin: ^!nozzle_mcu:PA11\n[cut]\nswitch_pin:!nozzle_mcu:PB9\n[box]\nfilament_sensor:filament_sensor\n",
    );
    assert_eq!(boxes::key_from_config(&m, &cfg), Some(json!({"feeds": "filament_sensor", "cutter_switch": "head.nozzle.PB9"})));
    assert_eq!(
        boxes::said(&json!({"feeds": "filament_sensor", "cutter_switch": "head.nozzle.PB9"})),
        "the boxes feed filament_sensor; the cutter's switch is on head.nozzle.PB9"
    );
}

/// A Hi made on its template before the template had the key: the start takes it as a correction of the template,
/// and the description's "box" is then the file's - printer.cfg, which says another pin here, is not asked.
#[test]
fn a_printer_made_before_the_key_takes_it_at_its_start_and_printer_cfg_is_not_asked() {
    let lib = library::get("printers", HI).unwrap();
    let mut old = lib.clone();
    old["rev"] = json!(lib["rev"].as_u64().unwrap() - 1);
    old["machine"].as_object_mut().unwrap().shift_remove("boxes");
    let m = printer("boxes-corr", "hi", json!({"cfs": 1}));
    // (a Hi's fw/: the mainboard's and the tool head's firmware, none for the chip under the bed)
    for name in ["mcu0_110_G32-mcu0_020_000.bin", "noz0_110_G30-noz0_019_000.bin"] {
        std::fs::write(m.dir.join("fw").join(name), b"").unwrap();
    }
    std::fs::write(m.dir.join("cfg-now/printer.cfg"), HI_BOX.replace("nozzle_mcu:PB1\n", "nozzle_mcu:PB7\n")).unwrap();
    let text = adopt::text_of(&adopt::machine_from(HI, &old, Some("Hi")), &[]);
    assert!(!text.contains("\"boxes\""));
    let (read, _) = read_text(&text, &Defs::library()).unwrap();
    let mut lock = Defs::library().lock(&read.uses);
    lock["definitions"][format!("printers/{HI}")] = json!({"rev": old["rev"], "definition": old});
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
    let d = bridge::lower(&read, &Defs::library(), None, None).unwrap().description;
    // before the start's correction: no key, so the first switch and no cutter switch
    assert_eq!(m.box_member_in(&d), Some(json!({"filament": 0, "cut_switch": null})));
    let said = update::at_start(&m.dir, &m.dir.join("cfg-now"));
    assert!(
        said.iter().any(|l| l.contains("template correction taken (creality/hi")
            && l.contains("boxes nothing -> {\"feeds\": \"filament_sensor\", \"cutter_switch\"")),
        "{said:?}"
    );
    let now = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap();
    assert!(now.contains("\"boxes\": {\"feeds\": \"filament_sensor\", \"cutter_switch\": \"head.nozzle.PB1\"}"), "{now}");
    assert_eq!(m.box_member_in(&d), Some(json!({"filament": 0, "cut_switch": "1:PB1"})));
    // (and nothing is taken from printer.cfg for a file that is a template's)
    assert_eq!(boxes::at_start(&m.dir, &m.dir.join("cfg-now")), None);
    // without boxes fitted the machine has no "box" at all
    let none = printer("boxes-none", "hi", json!({}));
    std::fs::copy(m.dir.join(crate::hw::FILE), none.dir.join(crate::hw::FILE)).unwrap();
    std::fs::copy(m.dir.join(LOCK), none.dir.join(LOCK)).unwrap();
    assert_eq!(none.box_member_in(&d), None);
}

/// A file that came from the printer's own printer.cfg before the key existed (no template to correct it): the
/// start takes the key from printer.cfg, once, and keeps the file it had in the history.
#[test]
fn a_file_drafted_before_the_key_takes_it_from_printer_cfg_once() {
    let m = printer("boxes-draft", "hi", json!({"cfs": 1}));
    std::fs::write(m.dir.join("cfg-now/printer.cfg"), HI_BOX).unwrap();
    let lib = library::get("printers", HI).unwrap();
    let mut t = lib.clone();
    t["machine"].as_object_mut().unwrap().shift_remove("boxes");
    // (as a draft is: a file of its own, from no template)
    let text = adopt::text_of(&adopt::machine_from(HI, &t, Some("Hi")), &[]).replacen("\"from\": \"creality/hi\",", "", 1);
    assert!(!text.contains("\"from\"") && !text.contains("\"boxes\""), "{text}");
    let (read, _) = read_text(&text, &Defs::library()).unwrap();
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&Defs::library().lock(&read.uses))).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
    let said = boxes::at_start(&m.dir, &m.dir.join("cfg-now")).expect("the key is taken");
    assert!(
        said.contains("was taken from printer.cfg, once")
            && said.contains("the boxes feed filament_sensor; the cutter's switch is on head.nozzle.PB1"),
        "{said}"
    );
    let now = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap();
    assert_eq!(jsonc::parse(&now).unwrap().value["boxes"], json!({"feeds": "filament_sensor", "cutter_switch": "head.nozzle.PB1"}));
    assert_eq!(boxes::at_start(&m.dir, &m.dir.join("cfg-now")), None, "once");
    assert!(run::history_files(&m.dir).iter().any(|f| std::fs::read_to_string(f).unwrap() == text), "the file it had is in the history");
    // a configuration without [box] gives nothing to take
    let plain = printer("boxes-draft-plain", "hi", json!({}));
    std::fs::write(plain.dir.join(LOCK), crate::jsonfmt::to_string(&Defs::library().lock(&read.uses))).unwrap();
    std::fs::write(plain.dir.join(crate::hw::FILE), &text).unwrap();
    assert_eq!(boxes::at_start(&plain.dir, &plain.dir.join("cfg-now")), None);
}

/// A finding of the config check: its key, what it says, and its cure's edits.
type Said = (String, String, Option<Vec<(String, Value)>>);

#[test]
fn the_config_check_reports_a_printer_cfg_that_disagrees() {
    let defs = Defs::library();
    let check = |hardware: &str, printer_cfg: &str| {
        let doc = jsonc::parse(hardware).unwrap();
        let (m, _) = read_text(hardware, &defs).unwrap();
        let files: IndexMap<String, String> = [("printer.cfg".to_string(), printer_cfg.to_string())].into_iter().collect();
        lint::check(&m, &doc, &defs, &lint::ghosts(&doc, &defs), &lint::Cfg::read(&files), "a test")
    };
    let of_boxes = |r: &lint::Report| -> Vec<Said> {
        r.findings
            .iter()
            .filter(|f| f.key.contains(":box.") || f.key.contains(":cut."))
            .map(|f| (f.key.clone(), f.what.clone(), f.fix.as_ref().map(|x| x.edits.clone())))
            .collect()
    };
    // the stock configuration agrees with the template
    assert_eq!(of_boxes(&check(&hi(), HI_BOX)), []);
    // the cutter's switch on another pin, and the boxes feeding another switch
    let other = HI_BOX.replace("nozzle_mcu:PB1\n", "nozzle_mcu:PB7\n");
    let r = check(&hi(), &other);
    let f = of_boxes(&r);
    assert_eq!(f.len(), 1, "{f:?}");
    assert_eq!(f[0].0, "wrong:box.switch_pin=nozzle_mcu:PB7");
    assert!(f[0].1.starts_with("the hardware file has the cutter's switch on head.nozzle.PB1 (\"boxes\": \"cutter_switch\"), and the configuration reads it on nozzle_mcu:PB7"), "{}", f[0].1);
    assert_eq!(f[0].2, Some(vec![("boxes.cutter_switch".to_string(), json!("head.nozzle.PB7"))]));
    // a file without the key against a configuration that has [box]: the cutter's switch is said, with its cure (the
    // switch the boxes feed is the machine's first one either way: nothing to say)
    let bare = hi().replacen("  \"boxes\": {\"feeds\": \"filament_sensor\", \"cutter_switch\": \"head.nozzle.PB1\"},\n", "", 1);
    assert!(!bare.contains("\"boxes\""));
    let f = of_boxes(&check(&bare, HI_BOX));
    assert_eq!(
        f.iter().map(|x| (x.0.as_str(), x.2.clone())).collect::<Vec<_>>(),
        [("wrong:box.switch_pin=nozzle_mcu:PB1", Some(vec![("boxes.cutter_switch".to_string(), json!("head.nozzle.PB1"))]))]
    );
    // the cure written into the file gives the template's coupling
    let mut fixed = bare.clone();
    for (path, value) in f.iter().flat_map(|x| x.2.clone().unwrap()) {
        fixed = jsonc::set(&fixed, &path, &value).unwrap();
    }
    assert_eq!(machine(&fixed).boxes.unwrap().cutter_switch, machine(&hi()).boxes.unwrap().cutter_switch);
    // a machine with two such switches whose file names none, the configuration the second: said, with its cure
    let k1c = template_text("creality/k1c", "A K1C");
    let f = of_boxes(&check(
        &k1c,
        "[mcu]\nserial: /dev/ttyS7\n[mcu nozzle_mcu]\nserial: /dev/ttyS1\n[filament_switch_sensor filament_sensor]\nswitch_pin: !PC15\n\
         [filament_switch_sensor filament_sensor_2]\nswitch_pin: !nozzle_mcu:PA10\n[box]\nfilament_sensor: filament_sensor_2\n",
    ));
    assert_eq!(
        f.iter().map(|x| (x.0.as_str(), x.2.clone())).collect::<Vec<_>>(),
        [("wrong:box.filament_sensor=filament_sensor_2", Some(vec![("boxes.feeds".to_string(), json!("filament_sensor_2"))]))]
    );
    // a configuration without [box] says nothing of a file with the key
    assert_eq!(of_boxes(&check(&hi(), "[mcu]\nserial: /dev/ttyS2\n")), []);
}

/// The import writes the key: a draft of a configuration with [box] has it, and gives the "box" the configuration gave.
#[test]
fn the_import_writes_the_key() {
    let (path, _) = config(
        "[mcu]\nserial: /dev/ttyS1\n[printer]\nkinematics: cartesian\nmax_velocity: 300\nmax_accel: 3000\n\
         [stepper_x]\nstep_pin: PB13\ndir_pin: PB12\nenable_pin: !PB14\nmicrosteps: 16\nrotation_distance: 40\nendstop_pin: ^PC0\nposition_endstop: 0\nposition_max: 235\n\
         [filament_switch_sensor filament_sensor]\nswitch_pin: !PC15\n\
         [box]\nfilament_sensor: filament_sensor\nswitch_pin: !PC14\n",
    );
    let o = draft::Options { chip: [("mcu".to_string(), "stm32f103".to_string())].into_iter().collect(), ..Default::default() };
    let d = draft::draft(&path, &o).unwrap_or_else(|e| panic!("{e:#}"));
    assert_eq!(d.file["boxes"], json!({"feeds": "filament_sensor", "cutter_switch": "main.mcu.PC14"}), "{}", d.text);
    let m = machine(&d.text);
    let lowered = bridge::lower(&m, &Defs::library(), None, None).unwrap().description;
    assert_eq!(boxes::coupling(&m, &lowered), crate::cfg::box_coupling(&path, &lowered));
    assert_eq!(boxes::coupling(&m, &lowered), json!({"filament": 0, "cut_switch": "0:PC14"}));
}
