//! The strict check of a hand-edited file: a key the format does not have, a pin used twice across
//! parts, nets and on-board parts, a relation that does not hold - each an error with its line; a
//! printer whose file is from before that check still starts, and is told; every shipped template
//! reads without a word.

use super::tests::{errors, line_of, printer, template_text};
use super::*;
use crate::hw::library;

const E5: &str = "creality/ender5-max";

fn e5() -> String {
    template_text(E5, "An Ender-5 Max")
}

/// The findings of a text against the library, each as "path: what" (no line).
fn found(text: &str) -> Vec<String> {
    let doc = jsonc::parse(text).unwrap_or_else(|e| panic!("line {}: {}", e.line, e.what));
    read(&doc, &Defs::library()).1.iter().map(|i| format!("{}: {}", i.path, i.what)).collect()
}

#[test]
fn every_shipped_template_reads_without_a_word() {
    let all = library::list("printers");
    assert!(all.len() >= 22, "{} templates only", all.len());
    for (id, t) in all {
        let text = adopt::text_of(&adopt::machine_from(&id, t, None), &[]);
        let (_, issues) = read_text(&text, &Defs::library()).unwrap_or_else(|e| panic!("{id}: {e}"));
        assert!(issues.is_empty(), "{id}: {:?}", issues.iter().map(Issue::say).collect::<Vec<_>>());
    }
}

#[test]
fn a_key_the_format_does_not_have_is_an_error_with_the_nearest_one() {
    // (the audit's three: a parameter, a key of a part, a key of a body)
    let text = e5();
    let t = text.replace("\"set\": {\"watts\": 60}", "\"set\": {\"wattz\": 60}");
    assert_eq!(
        errors(&t),
        [format!(
            "hardware.json:{}  parts.hotend.set.wattz: a heater/hotend has no parameter \"wattz\" (did you mean watts?)",
            line_of(&t, "\"hotend\":")
        )]
    );
    let t = text.replace("\"on\": \"main.X_MOTOR\", \"drives\": \"x\"", "\"on\": \"main.X_MOTOR\", \"drive\": \"x\"");
    assert_eq!(
        found(&t),
        [
            "parts.stepper_x: a motor that drives no joint: say which with \"drives\" (a joint of mechanics.joints)",
            "mechanics.kinematics.motors.x: \"stepper_x\" does not say that it drives \"x\" (its \"drives\"): the two must agree",
            "mechanics.joints.x: no motor drives this joint: a motor part needs \"drives\": \"x\"",
            "parts.stepper_x.drive: \"drive\" is not a key of a part (did you mean drives?)",
        ]
    );
    let t = text.replace("\"bed\": {\"size\": [400, 400]}", "\"bed\": {\"size\": [400, 400], \"colour\": \"red\"}");
    assert_eq!(
        errors(&t),
        [format!(
            "hardware.json:{}  mechanics.bodies.bed.colour: \"colour\" is not a key of a body (it has: size, plate, marks, note)",
            line_of(&t, "\"colour\"")
        )]
    );
    // everywhere else: the file, a board, a chip, a net, a mount, a place on a joint, a joint, a tool, the kinematics
    let t = text
        .replace("\"format\": 3,", "\"format\": 3, \"tittle\": \"x\",")
        .replace("\"main\": {\"is\": \"creality/e5max-mainboard\",", "\"main\": {\"is\": \"creality/e5max-mainboard\", \"revision\": 2,")
        .replace("{\"mcu\": {\"firmware\": \"stock\"", "{\"mcu\": {\"firmware\": \"stock\", \"runs\": \"simulated\"")
        .replace("{\"join\": [\"host.UART1\", \"main.HOST\"]}", "{\"join\": [\"host.UART1\", \"main.HOST\"], \"baud\": 230400}")
        .replace("\"mount\": {\"body\": \"bed\"}, \"cfg\": \"heater_bed\"", "\"mount\": {\"bodi\": \"bed\"}, \"cfg\": \"heater_bed\"")
        .replace("\"at\": {\"joint\": \"x\", \"pos\": 400.5}", "\"at\": {\"joint\": \"x\", \"pos\": 400.5, \"side\": \"max\"}")
        .replace("\"axis\": \"y\",", "\"axis\": \"y\", \"belt\": \"gt2\",")
        .replace("\"heater\": \"hotend\"}", "\"heater\": \"hotend\", \"fan\": \"model_fan\"}")
        .replace("\"type\": \"corexy\",", "\"type\": \"corexy\", \"motor\": {},");
    assert_eq!(
        found(&t),
        [
            "tittle: \"tittle\" is not a key of the file (did you mean title?)",
            "boards.main.revision: \"revision\" is not a key of a board (it has: is, rev, chips, enabled, note)",
            "boards.main.chips.mcu.runs: \"runs\" is not a key of a chip (did you mean run?)",
            "nets[0].baud: \"baud\" is not a key of a net (it has: join, shared, device, can, note)",
            "parts.x_stop.at.side: \"side\" is not a key of a place along a joint (it has: joint, pos)",
            "parts.bed_heater.mount.bodi: \"bodi\" is not a key of a mount (did you mean body?)",
            "mechanics.kinematics.motor: \"motor\" is not a key of the kinematics (did you mean motors?)",
            "mechanics.joints.y.belt: \"belt\" is not a key of a joint (it has: moves, on, axis, range, mm_per_rev, hard_stops, give, frame_at, marks, note)",
            "mechanics.tools[0].fan: \"fan\" is not a key of a tool (it has: id, body, nozzle, heater, motor)",
        ]
    );
    // "$schema" is the editor's and read past; a mark says where a figure comes from, on a part and on a joint
    let t = text.replace("\"format\": 3,", "\"$schema\": \"https://example.org/hardware.schema.json\", \"format\": 3,");
    assert!(
        t.contains("\"marks\": {\"mm_per_rev\": \"from-config\", \"range\": \"from-config\"}")
            && t.contains("\"marks\": {\"at\": \"from-config\"}")
    );
    assert_eq!(found(&t), Vec::<String>::new());
}

#[test]
fn a_pin_is_used_once_across_parts_nets_and_on_board_parts() {
    // (the audit's: PA8 of the mainboard is the line main.PROBE_SYNC - bed.PROBE_SYNC)
    let text = e5();
    let on_pa8 = text.replace("\"on\": \"main.X_STOP\"", "\"on\": \"main.mcu.PA8\"");
    let said = "main.mcu.PA8 is already used by the net main.PROBE_SYNC - bed.PROBE_SYNC (add \"shared\": true to both if that is meant)";
    assert_eq!(errors(&on_pa8), [format!("hardware.json:{}  parts.x_stop.on: {said}", line_of(&on_pa8, "\"x_stop\""))]);
    // ... a part added there, signal by signal
    let line = "    \"x_stop\":";
    let t = text.replace(line, &format!("    \"case_fan\": {{\"is\": \"fan/fan\", \"on\": {{\"gate\": \"main.mcu.PA8\"}}}},\n{line}"));
    assert_eq!(found(&t), [format!("parts.case_fan.on: {said}")]);
    // ... one side saying "shared" is not enough; both is
    let one = on_pa8.replace("\"on\": \"main.mcu.PA8\"", "\"on\": \"main.mcu.PA8\", \"shared\": true");
    assert_eq!(found(&one), [format!("parts.x_stop.on: {said}")]);
    let both = one.replace(
        "{\"join\": [\"main.PROBE_SYNC\", \"bed.PROBE_SYNC\"]}",
        "{\"join\": [\"main.PROBE_SYNC\", \"bed.PROBE_SYNC\"], \"shared\": true}",
    );
    assert_ne!(both, one);
    assert_eq!(found(&both), Vec::<String>::new());
    // two parts on one pin: as before
    let t = text.replace("\"on\": \"main.X_STOP\"", "\"on\": \"main.Y_STOP\"");
    assert_eq!(found(&t).len(), 1, "{:?}", found(&t));
    assert!(found(&t)[0].contains("is already used by part \"x_stop\" (add \"shared\": true to both if that is meant)"), "{:?}", found(&t));
    // a driver soldered onto the board keeps its pins when no motor is in its socket: PB6 is drv_z's step line
    let t = text
        .replace("    \"stepper_z\": {\"is\": \"motor/stepper\", \"on\": \"main.Z_MOTOR\", \"drives\": \"z\"},\n", "")
        .replace("\"on\": \"main.X_STOP\"", "\"on\": \"main.mcu.PB6\"");
    let said: Vec<String> = found(&t).into_iter().filter(|f| f.starts_with("parts.x_stop")).collect();
    assert_eq!(said, ["parts.x_stop.on: main.mcu.PB6 is the step line of drv_z, a driver/tmc2209 soldered onto board \"main\" (add \"shared\": true if that is meant)"]);
}

#[test]
fn a_heater_has_one_thermistor_and_every_joint_a_motor() {
    let text = e5();
    // (the audit's: the hot end's thermistor said to sense the bed)
    let t = text.replace("\"senses\": \"hotend\"", "\"senses\": \"bed_heater\"");
    assert_eq!(
        errors(&t),
        [
            format!(
                "hardware.json:{}  parts.hotend: no thermistor senses this heater: one thermistor part needs \"senses\": \"hotend\"",
                line_of(&t, "\"hotend\":")
            ),
            format!(
                "hardware.json:{}  parts.bed_heater: 2 thermistors sense this heater (hotend_temp, bed_temp): a heater has one",
                line_of(&t, "\"bed_heater\":")
            ),
        ]
    );
    let t = text.replace("\"senses\": \"hotend\"", "\"senses\": \"model_fan\"");
    assert_eq!(
        found(&t),
        [
            "parts.hotend: no thermistor senses this heater: one thermistor part needs \"senses\": \"hotend\"",
            "parts.hotend_temp.senses: \"model_fan\" is a fan/fan, not a heater (the heaters: hotend, bed_heater)",
        ]
    );
    // "drives" and the kinematics' motors must agree; a joint nobody drives
    let t =
        text.replace("\"motors\": {\"x\": \"stepper_x\", \"y\": \"stepper_y\"", "\"motors\": {\"x\": \"stepper_y\", \"y\": \"stepper_x\"");
    assert_eq!(
        found(&t),
        [
            "mechanics.kinematics.motors.x: \"stepper_y\" drives the joint \"y\" (its \"drives\"), not \"x\": the two must agree",
            "mechanics.kinematics.motors.y: \"stepper_x\" drives the joint \"x\" (its \"drives\"), not \"y\": the two must agree",
        ]
    );
    let t = text
        .replace("\"joints\": {", "\"joints\": {\n      \"w\": {\"moves\": \"head\", \"on\": \"gantry\", \"mm_per_rev\": 8},")
        .replace("\"e\": \"extruder\"}", "\"e\": \"extruder\", \"tilt\": \"extruder\"}");
    assert_eq!(
        found(&t),
        [
            "mechanics.kinematics.motors.tilt: the machine has no joint \"tilt\"",
            "mechanics.joints.w: no motor drives this joint: a motor part needs \"drives\": \"w\"",
        ]
    );
    // a part that is not fitted is still the machine's wiring: a thermistor unplugged for a test is no finding
    let t = text.replace("\"senses\": \"hotend\"", "\"senses\": \"hotend\", \"enabled\": false");
    assert_eq!(found(&t), Vec::<String>::new());
}

#[test]
fn a_file_from_before_the_check_starts_as_it_did_and_is_told() {
    let text = e5();
    let t = text
        .replace("\"set\": {\"watts\": 60}", "\"set\": {\"wattz\": 60}")
        .replace("\"on\": \"main.X_STOP\"", "\"on\": \"main.mcu.PA8\"")
        .replace("\"bed\": {\"size\": [400, 400]}", "\"bed\": {\"size\": [400, 400], \"colour\": \"red\"}");
    // held to the check (a new printer, the library): errors, no machine
    let doc = jsonc::parse(&t).unwrap();
    let (m, issues) = read(&doc, &Defs::library());
    assert!(m.is_none() && issues.len() == 3 && issues.iter().all(|i| i.strict && i.level == Level::Error), "{issues:?}");
    let refused = read_text(&t, &Defs::library()).unwrap_err().to_string();
    assert!(
        refused.starts_with("the hardware file has 3 error(s); nothing was changed:\n")
            && refused.contains("`scribbler hw ID undo`")
            && refused.ends_with("set SCRIBBLER_HW_CHECK=lenient."),
        "{refused}"
    );
    // from before the check: the same findings as warnings that say what they are, and the machine as it was read
    // before - the hot end with its type's watts, x_stop on PA8
    let old = Defs { lenient: true, ..Defs::library() };
    let (m, issues) = read(&doc, &old);
    let m = m.expect("a machine");
    assert!(issues.len() == 3 && issues.iter().all(|i| i.strict && i.level == Level::Warning), "{issues:?}");
    assert_eq!(m.part("x_stop").unwrap().signals["signal"].pin, "PA8");
    assert_eq!(
        m.part("hotend").unwrap().params["watts"],
        library::get("devices", "heater/hotend").unwrap()["netlist"]["params"]["watts"]["default"]
    );
    // an error that is not the strict check's is one for both
    let bad = t.replace("\"on\": \"main.Y_STOP\"", "\"on\": \"main.Y_STOPP\"");
    assert!(read_text(&bad, &old).is_err());

    // a lock says whether its printer is held to the check: one written now does, one from before does not
    let lock = Defs::library().lock(&m.uses);
    assert_eq!(lock["strict"], json!(true));
    assert!(!Defs::from_lock(&lock).lenient);
    let mut before = lock.clone();
    before.as_object_mut().unwrap().shift_remove("strict");
    assert!(Defs::from_lock(&before).lenient);
    assert!(old.lock(&m.uses).get("strict").is_none());

    // a printer: its start says one line and goes on; with lint=strict it refuses; once the file is clean the lock
    // holds it to the check, and then the same finding is an error
    let p = printer("strict-old", "ender5-max", json!({}));
    std::fs::write(p.dir.join(crate::hw::FILE), &t).unwrap();
    std::fs::write(p.dir.join(LOCK), crate::jsonfmt::to_string(&before)).unwrap();
    assert!(defs_of(&p.dir).lenient);
    let (_, issues) = read_text(&t, &defs_of(&p.dir)).unwrap();
    let note = held(&p, &issues).unwrap().expect("a line");
    assert_eq!(note, "3 of these warnings are errors for `scribbler hw netlist-test-strict-old check`. The printer starts all the same, because its hardware.json is from before that check became strict; once they are corrected, a start holds the file to it.");
    assert_eq!(strict_findings(&p.dir).len(), 3);
    assert!(defs_of(&p.dir).lenient, "a file with findings is not held to the check");
    let mut strict = crate::machine::Machine { id: p.id.clone(), dir: p.dir.clone(), meta: p.meta.clone() };
    strict.meta["settings"]["lint"] = json!("strict");
    assert!(held(&strict, &issues).unwrap_err().to_string().starts_with("not started (lint=strict): hardware.json has 3 problem(s)"));
    std::fs::write(p.dir.join(crate::hw::FILE), &text).unwrap();
    let (_, issues) = read_text(&text, &defs_of(&p.dir)).unwrap();
    assert_eq!(held(&p, &issues).unwrap(), None);
    assert!(!defs_of(&p.dir).lenient, "a clean file is held to the check from then on");
    let lock: Value = serde_json::from_str(&std::fs::read_to_string(p.dir.join(LOCK)).unwrap()).unwrap();
    assert_eq!((lock["strict"].clone(), lock["definitions"].clone()), (json!(true), before["definitions"].clone()));
    assert!(read_text(&t, &defs_of(&p.dir)).is_err());
    let _ = std::fs::remove_dir_all(&p.dir);
}

#[test]
fn a_mark_says_where_a_figure_comes_from_and_changes_nothing() {
    // the shipped templates mark the firmware's tuning: the joints' travel a turn and ranges, the end switches' places
    let t = library::get("printers", E5).unwrap();
    let j = &t["machine"]["mechanics"]["joints"]["x"]["marks"];
    assert_eq!((j["mm_per_rev"].as_str(), j["range"].as_str()), (Some("from-config"), Some("from-config")));
    assert_eq!(t["machine"]["parts"]["x_stop"]["marks"]["at"], "from-config");
    for (id, t) in library::list("printers") {
        for (name, j) in t["machine"]["mechanics"]["joints"].as_object().into_iter().flatten() {
            assert_eq!(j["marks"]["mm_per_rev"], "from-config", "{id}: joint {name}");
            assert_eq!(j["marks"]["range"].as_str(), j.get("range").map(|_| "from-config"), "{id}: joint {name}");
        }
        for (name, p) in t["machine"]["parts"].as_object().into_iter().flatten() {
            if !p["at"]["pos"].is_null() {
                assert!(p["marks"]["at"].is_string(), "{id}: part {name}'s \"at\" says where it comes from");
            }
            for (_, m) in p["marks"].as_object().into_iter().flatten() {
                assert!(m.is_string(), "{id}: part {name}");
            }
        }
    }
    // the lowered machine is the same with and without them
    let text = e5();
    let doc = jsonc::parse(&text).unwrap();
    let mut bare = doc.value.clone();
    for (_, j) in bare["mechanics"]["joints"].as_object_mut().unwrap() {
        j.as_object_mut().unwrap().shift_remove("marks");
    }
    for (_, p) in bare["parts"].as_object_mut().unwrap() {
        p.as_object_mut().unwrap().shift_remove("marks");
    }
    assert_ne!(bare, doc.value);
    let defs = Defs::library();
    let lower = |text: &str| {
        let (m, issues) = read_text(text, &defs).unwrap();
        assert!(issues.is_empty());
        bridge::lower(&m, &defs, None, None).unwrap().description
    };
    assert_eq!(lower(&text), lower(&serde_json::to_string(&bare).unwrap()));
}

/// A printer made from a template before the marks were written gets them at its next start, as it gets any
/// correction of its template: where the figure is still the template's. The machine it lowers to is the same.
#[test]
fn the_marks_reach_a_printer_made_before_them() {
    use super::update;
    let lib = library::get("printers", E5).unwrap();
    let mut old = lib.clone();
    for (_, j) in old["machine"]["mechanics"]["joints"].as_object_mut().unwrap() {
        j.as_object_mut().unwrap().shift_remove("marks");
    }
    for (_, p) in old["machine"]["parts"].as_object_mut().unwrap() {
        if let Some(m) = p.get_mut("marks").and_then(Value::as_object_mut) {
            m.shift_remove("at");
        }
        if p.get("marks").and_then(Value::as_object).is_some_and(|m| m.is_empty()) {
            p.as_object_mut().unwrap().shift_remove("marks");
        }
    }
    assert_ne!(old["machine"], lib["machine"]);
    let m = printer("marks-reach", "ender5-max", json!({}));
    for f in std::fs::read_dir(super::tests::e5max_fw()).unwrap().flatten() {
        std::fs::copy(f.path(), m.dir.join("fw").join(f.file_name())).unwrap();
    }
    let text = adopt::text_of(&adopt::machine_from(E5, &old, Some("An Ender-5 Max")), &["a comment that stays".to_string()]);
    let defs = Defs::library();
    let (read, _) = read_text(&text, &defs).unwrap();
    let mut lock = defs.lock(&read.uses);
    lock["definitions"][format!("printers/{E5}")] = json!({"rev": old["rev"], "definition": old});
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
    let before = bridge::lower(&read, &defs_of(&m.dir), None, None).unwrap().description;

    let said = update::at_start(&m.dir, &m.dir.join("cfg-now"));
    let now = std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap();
    let v = jsonc::parse(&now).unwrap().value;
    assert_eq!(v["mechanics"]["joints"]["x"]["marks"], json!({"mm_per_rev": "from-config", "range": "from-config"}), "{said:?}\n{now}");
    assert_eq!(v["parts"]["x_stop"]["marks"]["at"], "from-config");
    assert!(now.contains("a comment that stays"));
    let (read, issues) = read_text(&now, &defs_of(&m.dir)).unwrap();
    assert!(issues.is_empty(), "{issues:?}");
    assert_eq!(bridge::lower(&read, &defs_of(&m.dir), None, None).unwrap().description, before);
    // said in one line at that start; the next start has nothing to take
    assert_eq!(said.len(), 6, "{said:#?}");
    assert_eq!(
        marks_in_one_line(said),
        ["template correction taken (creality/ender5-max rev 2 -> 2): 6 parts and joints now say where their figures come from (\"marks\"); nothing in the machine changes; `scribbler hw ID undo` takes it back"]
    );
    let other =
        vec!["template correction taken (x rev 1 -> 2): parts.bed_heater.set.watts 300 -> 800 - the value was the template's".to_string()];
    assert_eq!(marks_in_one_line(other.clone()), other);
    assert!(update::at_start(&m.dir, &m.dir.join("cfg-now")).is_empty());
    let _ = std::fs::remove_dir_all(&m.dir);
}
