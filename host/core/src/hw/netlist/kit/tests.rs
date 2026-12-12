//! Phase 6's gates: the K1 CFS kit as parts gives the printer.json the setting gave (cfs_kit=on, the
//! golden k1c-simpleaf-cfs-afc's: src/testdata/hw/full-k1c-simpleaf-cfs-afc.json) byte for byte; the same parts
//! added one by one make the same machine; the cutter's place and a pin alternative changed reach the
//! simulated machine; what cannot be added is said with the way out.

use super::super::{adopt, bridge, Issue};
use super::*;

const K1C: &str = "creality/k1c";
const KIT: &str = "creality/k1-cfs-kit";

fn data(folder: &str, name: &str) -> String {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src/testdata").join(folder).join(name);
    std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

/// The K1 family's chip firmware by name, as a printer's fw/ (contents not read).
fn k1_fw(dir: &std::path::Path) {
    std::fs::create_dir_all(dir).unwrap();
    for name in ["bed0_110_G21-bed0_004_000.bin", "mcu0_120_G32-mcu0_004_000.bin", "noz0_120_G30-noz0_003_000.bin"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
}

const K1C_CFG: &str = "[stepper_x]\nmicrosteps: 32\n[stepper_y]\nmicrosteps: 32\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n";

fn text_of(template: &str, title: &str) -> String {
    let t = library::get("printers", template).expect("template");
    adopt::text_of(&adopt::machine_from(template, t, Some(title)), &[])
}

fn args(words: &[&str]) -> Vec<(String, String)> {
    words.iter().filter_map(|w| w.split_once('=')).map(|(k, v)| (k.to_string(), v.to_string())).collect()
}

/// printer.json as `prepare` makes it for a machine: the bridge's description, then the kit, the boxes' coupling
/// (one box), the guesses.
fn printer_json(text: &str) -> String {
    let defs = Defs::library();
    let (m, issues) = read_text(text, &defs).unwrap_or_else(|e| panic!("{e:#}"));
    assert!(issues.is_empty(), "{:?}", issues.iter().map(Issue::say).collect::<Vec<_>>());
    let dir = std::env::temp_dir().join(format!("scribbler-kit-fw-{}", std::process::id()));
    k1_fw(&dir);
    let cfg = crate::cfg::parse(K1C_CFG, std::path::Path::new("."));
    let out = bridge::lower(&m, &defs, Some(&dir), Some(&cfg)).unwrap_or_else(|r| panic!("refused: {r:?}"));
    let mut d = out.description.clone();
    let mut guesses = out.guesses.clone();
    let f = fitted_in(&m);
    if let Some(k) = &f.kit {
        guesses.extend(crate::hardware_mods::describe_kit(&mut d, k));
        if f.boxes > 0 {
            if let Some(b) = crate::hardware_mods::box_coupling_kit(&d, k) {
                d["box"] = b;
            }
        }
    }
    d["guesses"] = json!(guesses);
    String::from_utf8(serde_json::to_vec_pretty(&d).unwrap()).unwrap()
}

#[test]
fn the_kit_as_parts_gives_the_kit_printers_printer_json_byte_for_byte() {
    let text = text_of(K1C, "Creality printer, from cfg-hw/printer.cfg");
    let (with, said) = apply(&text, KIT, &Defs::library(), &[]).unwrap();
    // the head's own filament sensor (filament_sensor_2, on the same socket) is the kit's: not a second one
    assert!(said.iter().any(|l| l.contains("filament_sensor_2") && l.contains("is the kit's")), "{said:?}");
    assert!(!with.contains("\"cfs_head_sensor\""), "{with}");
    assert!(said.iter().any(|l| l.starts_with("added: cfs1 = unit/creality-cfs on cfs_cable.RS485")), "{said:?}");
    assert_eq!(printer_json(&with), data("hw", "full-k1c-simpleaf-cfs-afc.json").trim_end());
    // what the settings had: the kit, one box, the model
    let (m, _) = read_text(&with, &Defs::library()).unwrap();
    let f = fitted_in(&m);
    assert_eq!((f.boxes, f.emulation), (1, "model"));
    let model = crate::hardware_mods::model_with_kit(crate::machine::model("k1c").unwrap(), f.kit.as_ref());
    assert_eq!(model["cfs"]["version"], "cfs0_050_G30-cfs0_000_152");
    assert_eq!(crate::hardware_mods::machine_options_kit(f.kit.as_ref().unwrap()), ",cfs-usb=ch341");
    // the legacy setting's kit says the same
    let legacy = crate::hardware_mods::cfs_kit(&crate::machine::model("k1c").unwrap(), &json!({"cfs_kit": "on"})).unwrap();
    assert_eq!(legacy["said"], f.kit.as_ref().unwrap()["said"]);
}

#[test]
fn the_same_parts_added_one_by_one_make_the_same_machine() {
    let text = text_of(K1C, "Creality printer, from cfg-hw/printer.cfg");
    let (kit_text, _) = apply(&text, KIT, &Defs::library(), &[]).unwrap();
    // by hand, as `hw ID set` and `hw ID add` write them
    let mut t = jsonc::set(&text, "parts.filament_sensor_2.feeds_from", &json!("cfs_cable")).unwrap();
    for (name, part) in [
        (
            "cutter_lever",
            json!({"is": "filament/struck-lever", "mount": {"body": "head"}, "note": "ASSUMED: the K1's values (same 220 mm frame); not measured anywhere",
                                "set": {"struck_along": "+y", "x": [36, 48], "touch": 218.5, "home": 224.0, "end": 225.6}}),
        ),
        ("cutter_switch", json!({"is": "filament/cutter-switch", "on": "nozzle.nozzle.PA8", "set": {"rest": "low"}})),
        (
            "cutter_pin",
            json!({"is": "frame/region", "mount": {"body": "frame"}, "set": {"name": "cutter pin", "x": [36, 48], "y_from": 218.5, "enter": "y"}}),
        ),
        (
            "purge_chute",
            json!({"is": "frame/region", "mount": {"body": "frame"}, "set": {"name": "chute", "x": [142, 153], "y_from": 221, "min_z": 30, "enter": "y"}}),
        ),
        ("wiper", json!({"is": "frame/region", "mount": {"body": "frame"}, "set": {"name": "wiper", "x": [153.5, 178], "y_from": 224}})),
        ("cfs_cable", json!({"is": "adapter/usb-rs485", "on": "host.USB"})),
        ("cfs1", json!({"is": "unit/creality-cfs", "on": "cfs_cable.RS485", "run": "model"})),
    ] {
        t = jsonc::add_member(&t, &format!("parts.{name}"), &part).unwrap();
    }
    assert_eq!(printer_json(&t), printer_json(&kit_text));
}

#[test]
fn the_cutters_place_and_a_pin_alternative_reach_the_machine() {
    let text = text_of(K1C, "K1C");
    let (with, said) = apply(
        &text,
        KIT,
        &Defs::library(),
        &args(&["cutter_lever.x=30,42", "cutter_lever.touch=216", "cutter_switch.on=nozzle.nozzle.PA9", "boxes=2"]),
    )
    .unwrap();
    assert!(said.iter().any(|l| l.contains("cutter_switch = filament/cutter-switch on nozzle.nozzle.PA9")), "{said:?}");
    let d: Value = serde_json::from_str(&printer_json(&with)).unwrap();
    assert_eq!(d["kit"]["lever"]["x0"], 30);
    assert_eq!(d["kit"]["lever"]["touch"], 216);
    assert_eq!(d["cut_switch"], "1:PA9");
    assert_eq!(d["box"]["cut_switch"], "1:PA9");
    let (m, _) = read_text(&with, &Defs::library()).unwrap();
    assert_eq!(fitted_in(&m).boxes, 2);
    assert!(m.part("cfs2").is_some());
    // a pin that is not among the kit's choices: taken, and said
    let (_, said) = apply(&text, KIT, &Defs::library(), &args(&["cutter_switch.on=nozzle.nozzle.PA11"])).unwrap();
    assert!(said.iter().any(|l| l.contains("not one of the kit's choices")), "{said:?}");
}

#[test]
fn the_k1_max_gets_its_own_figures_and_a_k1c_is_told_they_are_assumed() {
    let text = text_of("creality/k1-max", "K1 Max");
    let (with, _) = apply(&text, KIT, &Defs::library(), &[]).unwrap();
    let d: Value = serde_json::from_str(&printer_json(&with)).unwrap();
    assert_eq!(d["kit"]["lever"]["home"], 306);
    assert_eq!(d["kit"]["regions"][1]["x0"], 179);
    let k1c = text_of(K1C, "K1C");
    let (with, _) = apply(&k1c, KIT, &Defs::library(), &[]).unwrap();
    assert!(with.contains("\"guessed\""), "{with}");
}

#[test]
fn what_cannot_be_added_is_said_with_the_way_out() {
    let defs = Defs::library();
    // a KE: the kit is not for it
    let ke = text_of("creality/ender3-v3-ke", "KE");
    let e = apply(&ke, KIT, &defs, &[]).unwrap_err().to_string();
    assert!(e.contains("fits") && e.contains("K1C"), "{e}");
    // twice
    let text = text_of(K1C, "K1C");
    let (with, _) = apply(&text, KIT, &defs, &[]).unwrap();
    let e = apply(&with, KIT, &defs, &[]).unwrap_err().to_string();
    assert!(e.contains("already") && e.contains("remove-kit"), "{e}");
    // the cutter's pin taken by another part: the alternative is offered
    let taken = jsonc::add_member(&text, "parts.my_switch", &json!({"is": "filament/switch", "on": "nozzle.nozzle.PA8"})).unwrap();
    let e = apply(&taken, KIT, &defs, &[]).unwrap_err().to_string();
    assert!(e.contains("my_switch") && e.contains("cutter_switch.on=nozzle.nozzle.PA9"), "{e}");
    assert!(apply(&taken, KIT, &defs, &args(&["cutter_switch.on=nozzle.nozzle.PA9"])).is_ok());
    // a word it does not take
    let e = apply(&text, KIT, &defs, &args(&["cutter.x=1"])).unwrap_err().to_string();
    assert!(e.contains("not a word"), "{e}");
    // boxes out of range
    assert!(apply(&text, KIT, &defs, &args(&["boxes=5"])).is_err());
}

#[test]
fn boxes_and_cable_disabled_or_none() {
    let defs = Defs::library();
    let text = text_of(K1C, "K1C");
    let (with, _) = apply(&text, KIT, &defs, &args(&["boxes=0"])).unwrap();
    let (m, _) = read_text(&with, &defs).unwrap();
    let f = fitted_in(&m);
    assert_eq!(f.boxes, 0);
    assert!(f.kit.is_some());
    let d: Value = serde_json::from_str(&printer_json(&with)).unwrap();
    assert!(d["box"].is_null() && d["kit"].is_object());
    // the cable disabled: the boxes on it go with it
    let (with, _) = apply(&text, KIT, &defs, &[]).unwrap();
    let off = jsonc::set(&with, "parts.cfs_cable.enabled", &json!(false)).unwrap();
    let (m, _) = read_text(&off, &defs).unwrap();
    assert!(m.part("cfs1").is_none() && m.disabled.contains_key("cfs1"));
    assert_eq!(fitted_in(&m).boxes, 0);
    // two cables in one socket: refused
    let two = jsonc::add_member(&with, "parts.other_cable", &json!({"is": "adapter/usb-rs485", "on": "host.USB"})).unwrap();
    let e = format!("{:#}", read_text(&two, &defs).unwrap_err());
    assert!(e.contains("host.USB has part \"cfs_cable\" in it already"), "{e}");
    // a box on something that is not a box's line
    let wrong = jsonc::set(&with, "parts.cfs1.on", &json!("cfs_cable.USB")).unwrap();
    assert!(read_text(&wrong, &defs).is_err());
    // a lever written with "on"
    let wrong = jsonc::set(&with, "parts.cutter_lever.on", &json!("nozzle.nozzle.PA3")).unwrap();
    let e = format!("{:#}", read_text(&wrong, &defs).unwrap_err());
    assert!(e.contains("not plugged into anything"), "{e}");
}

use crate::machine::Machine as Printer;

/// A K1C on its hardware file, as far as these tests read a printer: its chips' firmware by name, its configuration
/// (the microsteps), the printer.json of a start with the kit as a setting (the golden k1c-simpleaf-cfs-afc's).
fn k1c_printer(name: &str, settings: Value) -> Printer {
    let dir = std::env::temp_dir().join(format!("scribbler-kit-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    k1_fw(&dir.join("fw"));
    std::fs::create_dir_all(dir.join("cfg-now")).unwrap();
    std::fs::write(dir.join("cfg-now/printer.cfg"), K1C_CFG).unwrap();
    std::fs::write(dir.join(crate::hw::FILE), text_of(K1C, "Creality printer, from cfg-hw/printer.cfg")).unwrap();
    std::fs::write(dir.join("printer.json"), data("hw", "full-k1c-simpleaf-cfs-afc.json").trim_end()).unwrap();
    let m = Printer { id: format!("kit-test-{name}"), dir, meta: json!({"name": name, "model": "k1c", "settings": settings}) };
    m.save().unwrap();
    m
}

fn file(m: &Printer) -> String {
    std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap()
}

#[test]
fn a_printer_on_its_file_with_the_kit_as_a_setting_takes_it_as_parts_byte_for_byte() {
    let mut m = k1c_printer("move-in", json!({"cfs_kit": "on", "cfs": 1}));
    // before: the setting's kit (cfs_kit=on in machine.json, nothing of it in the file)
    assert!(crate::hardware_mods::kit_of(&m).is_some());
    let said = adopt::at_start(&mut m);
    assert!(said.iter().any(|l| l.contains("is now parts of") && l.contains("byte for byte")), "{said:?}");
    let t = file(&m);
    assert!(t.contains("\"cutter_lever\"") && t.contains("\"cfs1\"") && t.contains("\"feeds_from\": \"cfs_cable\""), "{t}");
    let stored: Value = serde_json::from_slice(&std::fs::read(m.dir.join("machine.json")).unwrap()).unwrap();
    assert!(stored["settings"].get("cfs_kit").is_none() && stored["settings"].get("cfs").is_none(), "{stored}");
    // what everything reads: the same
    let meta: Value = serde_json::from_slice(&std::fs::read(m.dir.join("machine.json")).unwrap()).unwrap();
    let m = Printer { id: m.id.clone(), dir: m.dir.clone(), meta };
    assert_eq!(m.hw_settings()["cfs_kit"], "on");
    assert_eq!(m.hw_settings()["cfs"], 1);
    assert_eq!(m.model()["cfs"]["fitted"], "k1-cfs-kit");
    // the next start: nothing more to do
    let mut m = m;
    assert!(adopt::at_start(&mut m).is_empty());
}

#[test]
fn a_printer_whose_printer_json_differs_keeps_the_setting() {
    let mut m = k1c_printer("keeps", json!({"cfs_kit": "on", "cfs": 1}));
    std::fs::write(m.dir.join("printer.json"), data("hw", "full-k1c-stock.json")).unwrap();
    let before = file(&m);
    let said = adopt::at_start(&mut m);
    assert!(said.iter().any(|l| l.contains("stays a setting")), "{said:?}");
    assert_eq!(file(&m), before);
}

#[test]
fn the_settings_change_the_file_on_a_printer_on_its_file() {
    let mut m = k1c_printer("settings", json!({}));
    m.set_settings(&json!({"cfs_kit": "on"})).unwrap();
    assert!(file(&m).contains("\"cfs1\""));
    m.set_settings(&json!({"cfs": 3})).unwrap();
    let t = file(&m);
    assert!(t.contains("\"cfs3\"") && !t.contains("\"cfs4\""), "{t}");
    m.set_settings(&json!({"cfs_emulation": "firmware"})).unwrap();
    assert_eq!(m.hw_settings()["cfs_emulation"], "firmware");
    assert!(file(&m).contains("\"run\": \"emulated\""));
    m.set_settings(&json!({"cfs": 1})).unwrap();
    assert_eq!(m.hw_settings()["cfs"], 1);
    assert!(m.meta["settings"].get("cfs").is_none() && m.meta["settings"].get("cfs_kit").is_none());
    m.set_settings(&json!({"cfs_kit": "off"})).unwrap();
    let t = file(&m);
    assert!(!t.contains("cutter_lever") && !t.contains("feeds_from"), "{t}");
    assert!(m.hw_settings().get("cfs_kit").is_none());
    // the file is what it was (the head's own sensor kept)
    assert_eq!(t, text_of(K1C, "Creality printer, from cfg-hw/printer.cfg"));
}

#[test]
fn a_disabled_wifi_module_or_no_ethernet_adapter_is_no_such_network() {
    let m = k1c_printer("net", json!({}));
    let file = m.dir.join(crate::hw::FILE);
    let t = std::fs::read_to_string(&file).unwrap();
    assert!(t.contains("\"net/wifi\""), "the K1C template has its Wi-Fi module as a part");
    let adapter = |_: &str| false;
    assert!(super::super::net::check(&m.dir, "wifi", adapter).is_ok());
    assert!(super::super::net::check(&m.dir, "both", adapter).is_ok());
    let off = jsonc::set(&t, "parts.wifi.enabled", &json!(false)).unwrap();
    std::fs::write(&file, &off).unwrap();
    let e = super::super::net::check(&m.dir, "wifi", adapter).unwrap_err();
    assert!(e.contains("\"wifi\" is disabled") && e.contains("enable wifi"), "{e}");
    assert!(super::super::net::check(&m.dir, "none", adapter).is_ok());
    // the board's own Ethernet (no adapter): no part needed
    assert!(super::super::net::check(&m.dir, "ethernet", adapter).is_ok());
    // a board whose Ethernet is an adapter on its USB (the Creator 5): only with an enabled adapter part
    let e = super::super::net::check(&m.dir, "ethernet", |_| true).unwrap_err();
    assert!(e.contains("no Ethernet adapter") && e.contains("net/usb-ethernet on host.USB"), "{e}");
    // a file without network parts (adopted before they were parts): as before
    std::fs::write(&file, jsonc::remove_member(&t, "parts.wifi").unwrap()).unwrap();
    assert!(super::super::net::check(&m.dir, "ethernet", |_| true).is_ok());
    assert!(super::super::net::check(&m.dir, "wifi", adapter).is_ok());
}

#[test]
fn the_add_sheet_sees_the_kits_parts_before_they_are_written() {
    let m = k1c_printer("preview", json!({}));
    let before = file(&m);
    let kits = offered(&m);
    assert!(kits.iter().any(|k| k["id"] == "creality/k1-cfs-kit" && k["fits"] == true && k["fitted"] == false), "{kits:?}");
    let p = preview(&m, "creality/k1-cfs-kit", &[("boxes".to_string(), "2".to_string())]).unwrap();
    let parts = p["parts"].as_array().unwrap();
    let named = |n: &str| parts.iter().find(|x| x["name"] == n).unwrap_or_else(|| panic!("{n}: {p}"));
    assert_eq!(named("cutter_switch")["choices"], json!(["nozzle.nozzle.PA8", "nozzle.nozzle.PA9"]));
    assert_eq!(named("cutter_lever")["guessed"], json!(["x", "touch", "home", "end"]));
    assert_eq!(named("filament_sensor_2")["takes"], true);
    assert!(parts.iter().any(|x| x["name"] == "cfs2") && named("cfs1")["run"] == "model");
    assert!(p["note"].as_str().unwrap().starts_with("ASSUMED"));
    // nothing written
    assert_eq!(file(&m), before);
}

#[test]
fn a_printer_adopted_before_the_network_devices_were_parts_is_offered_them_and_its_history_says_so() {
    let m = k1c_printer("net-correction", json!({}));
    // its file and its lock as the K1C template was before (no Wi-Fi module part)
    let lib = library::get("printers", K1C).unwrap().clone();
    let mut old = lib.clone();
    old["rev"] = json!(lib["rev"].as_u64().unwrap() - 1);
    old["machine"]["parts"].as_object_mut().unwrap().remove("wifi");
    let text = adopt::text_of(&adopt::machine_from(K1C, &old, Some("Creality printer, from cfg-hw/printer.cfg")), &[]);
    assert!(!text.contains("net/wifi"));
    let (read, _) = super::super::read_text(&text, &Defs::library()).unwrap();
    let mut lock = Defs::library().lock(&read.uses);
    lock["definitions"][format!("printers/{K1C}")] = json!({"rev": old["rev"], "definition": old});
    std::fs::write(m.dir.join(super::super::LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
    // offered, with the template's words for it; nothing taken until asked
    let p = super::super::update::plan(&m.dir);
    assert!(p.plain().iter().any(|l| l.starts_with("Wi-Fi: the Wi-Fi module is now a part")), "{:?}", p.plain());
    assert!(!file(&m).contains("\"net/wifi\""));
    super::super::update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert!(file(&m).contains("\"net/wifi\""));
    let h = super::super::update::history_lines(&m.dir);
    assert!(
        h.iter().any(|l| l.contains("template change taken by the hardware update (creality/k1c") && l.contains("parts.wifi")),
        "{h:?}"
    );
}

#[test]
fn the_hardware_page_sees_a_kits_tags_a_hand_edit_and_a_board_correction_to_take() {
    let m = k1c_printer("page", json!({}));
    add_kit(&m, KIT, &args(&["boxes=1"]), false).unwrap();
    let s = super::super::status(&m).unwrap();
    let part = |id: &str| s["parts"].as_array().unwrap().iter().find(|p| p["id"] == id).cloned().unwrap_or_else(|| panic!("{id}"));
    assert_eq!((part("cutter_lever")["kit"].as_str(), part("cutter_lever")["marks"]["x"].as_str()), (Some(KIT), Some("guessed")));
    assert_eq!((part("cfs1")["run"].as_str(), part("cutter_lever")["mount"].as_str()), (Some("model"), Some("head")));
    assert_eq!(part("filament_sensor_2")["feeds_from"], "cfs_cable");
    // (keys said only where the file has them)
    assert!(part("stepper_x").get("kit").is_none() && part("stepper_x").get("marks").is_none());
    let tp = s["template_parts"].as_array().unwrap();
    assert!(tp.contains(&json!("stepper_x")) && !tp.contains(&json!("cutter_lever")));
    assert!(s["corrections"].as_array().unwrap().is_empty(), "{}", s["corrections"]);
    assert!(s["edited_by_hand"].is_null());
    assert!(s["nets"].as_array().is_some_and(|n| !n.is_empty()) && s["mechanics"]["kinematics"].is_object());
    // the file changed by hand since its last save: said, with what changed
    std::fs::write(m.dir.join(crate::hw::FILE), file(&m).replacen("\"set\": {\"watts\": 60}", "\"set\": {\"watts\": 70}", 1)).unwrap();
    let hand = super::super::status(&m).unwrap()["edited_by_hand"].as_str().unwrap_or("").to_string();
    assert!(hand.contains("+") && hand.contains("\"watts\": 70"), "{hand}");

    // a printer whose lock has an earlier revision of the K1 host board (no USB socket): offered, with what it changes
    let m = k1c_printer("page-board", json!({}));
    let (read, _) = super::super::read_text(&file(&m), &Defs::library()).unwrap();
    let mut lock = Defs::library().lock(&read.uses);
    let mut old = library::get("boards", "creality/k1-x2000").unwrap().clone();
    old["rev"] = json!(1);
    old["connectors"].as_object_mut().unwrap().remove("USB");
    lock["definitions"]["boards/creality/k1-x2000"] = json!({"rev": 1, "hash": super::super::hash(&old), "definition": old});
    std::fs::write(m.dir.join(super::super::LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    let u = super::super::status(&m).unwrap()["update"].clone();
    let b = u["items"].as_array().unwrap().iter().find(|x| x["key"] == "boards.host").unwrap_or_else(|| panic!("{u}"));
    assert_eq!(
        (b["kind"].as_str(), b["from"].as_u64(), b["to"].as_u64(), b["blocked"].is_null()),
        (Some("board"), Some(1), Some(3), true),
        "{b}"
    );
    assert!(b["details"].as_array().unwrap().iter().any(|d| d["path"] == "connectors.USB"), "{b}");
    assert_eq!(u["available"], true);
    assert!(u["plain"].as_array().unwrap().iter().any(|l| l.as_str().unwrap().starts_with("USB and Wi-Fi:")), "{u}");
}

/// A generic Raspberry Pi 3 printer's file with an Octopus, drafted from its printer.cfg (no template: its model is the
/// draft's).
fn pi3b() -> String {
    data("hw", "generic-pi3b-octopus.json")
}

#[test]
fn openams_kit_chains_the_ams_units_it_is_given() {
    let defs = Defs::library();
    let (t, said) = apply(&pi3b(), crate::openams::KIT, &defs, &args(&["ams=ams-2-pro,ams-ht,ams-1"])).unwrap();
    let doc = jsonc::parse(&t).unwrap().value;
    assert_eq!(doc["parts"]["cortex_bridge"]["on"], "host.USB", "{t}");
    assert_eq!(doc["parts"]["ams_buffer"]["on"], "cortex_bridge.BUFFER");
    assert_eq!(doc["parts"]["ams1"]["on"], "ams_buffer.AMS");
    assert_eq!((&doc["parts"]["ams2"]["is"], &doc["parts"]["ams2"]["on"]), (&json!("unit/bambu-ams-ht"), &json!("ams1.OUT")));
    assert_eq!((&doc["parts"]["ams3"]["is"], &doc["parts"]["ams3"]["on"]), (&json!("unit/bambu-ams-1"), &json!("ams2.OUT")));
    assert!(said.iter().any(|l| l.starts_with("added: ams3 = unit/bambu-ams-1 on ams2.OUT")), "{said:?}");
    let f = crate::openams::fitted_in(doc["parts"].as_object().unwrap(), &defs, "pi").unwrap();
    assert_eq!(f.units.iter().map(|u| u.family).collect::<Vec<_>>(), ["ams2", "ams_ht", "ams1"]);
    // the serials written: each unit its own uid
    let t = crate::openams::with_serials("pi", &t, &defs).unwrap();
    let doc = jsonc::parse(&t).unwrap().value;
    assert!(doc["parts"]["ams2"]["set"]["serial"].as_str().unwrap().starts_with("19C06A"));
    // the default: one AMS 2 Pro; none: the bridge alone
    let (t, _) = apply(&pi3b(), crate::openams::KIT, &defs, &[]).unwrap();
    assert!(t.contains("unit/bambu-ams-2-pro") && !t.contains("\"ams2\""));
    let (t, _) = apply(&pi3b(), crate::openams::KIT, &defs, &args(&["ams=none"])).unwrap();
    assert!(!t.contains("unit/bambu-ams") && t.contains("adapter/cortex-bridge"));
    // refused: five, a model there is none of, another printer
    let e = apply(&pi3b(), crate::openams::KIT, &defs, &args(&["ams=ams-1,ams-1,ams-1,ams-1,ams-1"])).unwrap_err();
    assert!(format!("{e:#}").contains("up to 4 (5 were asked for)"), "{e:#}");
    let e = apply(&pi3b(), crate::openams::KIT, &defs, &args(&["ams=ams-3"])).unwrap_err();
    assert!(format!("{e:#}").contains("one of ams-1, ams-2-pro, ams-ht"), "{e:#}");
    assert!(apply(&text_of(K1C, "k1c"), crate::openams::KIT, &defs, &[]).is_err());
}

#[test]
fn a_chain_of_more_than_four_or_two_on_one_port_is_refused_when_read() {
    let defs = Defs::library();
    let (mut t, _) = apply(&pi3b(), crate::openams::KIT, &defs, &args(&["ams=ams-1,ams-1,ams-1,ams-1"])).unwrap();
    t = jsonc::add_member(&t, "parts.ams5", &json!({"is": "unit/bambu-ams-1", "on": "ams4.OUT"})).unwrap();
    let (m, _) = read_text(&t, &defs).unwrap_or_else(|e| panic!("{e:#}"));
    let issues = crate::openams::chain_issues(&m);
    assert!(issues.iter().any(|i| i.contains("parts.ams5: a fifth AMS behind cortex_bridge")), "{issues:?}");
    t = jsonc::set(&t, "parts.ams5.on", &json!("ams3.OUT")).unwrap();
    let (m, _) = read_text(&t, &defs).unwrap();
    let issues = crate::openams::chain_issues(&m);
    assert!(issues.iter().any(|i| i.contains("ams3.OUT has ams4 plugged in already")), "{issues:?}");
    // an AMS's name is its words' beginning
    let (t, _) = apply(&pi3b(), crate::openams::KIT, &defs, &[]).unwrap();
    let t = t.replace("\"ams1\"", "\"left\"").replace("ams1.", "left.");
    let (m, _) = read_text(&t, &defs).unwrap();
    assert!(crate::openams::chain_issues(&m).iter().any(|i| i.contains("an AMS's name is ams and a number")));
}

#[test]
fn a_lever_of_another_kit_or_alone_is_not_the_k1_kit() {
    let defs = Defs::library();
    let (t, _) = apply(&pi3b(), crate::openams::KIT, &defs, &[]).unwrap();
    let (m, _) = read_text(&t, &defs).unwrap();
    let k = description(&m).unwrap();
    assert_eq!((&k["id"], &k["name"]), (&json!("cortex-bridge"), &json!("OpenAMS with a Cortex Bridge")));
    let mut s = json!({});
    settings_of(&Fitted { kit: Some(k), boxes: 0, emulation: "model" }, &mut s);
    assert!(s.get("cfs_kit").is_none(), "{s}");
    let alone =
        jsonc::add_member(&pi3b(), "parts.cutter_lever", &json!({"is": "filament/struck-lever", "set": {"struck_along": "-x"}})).unwrap();
    let (m, _) = read_text(&alone, &defs).unwrap();
    assert_eq!(description(&m).unwrap()["id"], "cutter-lever");
}
