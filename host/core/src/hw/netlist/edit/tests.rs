//! The editing commands on a KE's hardware file with comments in it: every change in place,
//! refused where the machine would not read or run, kept in the history, and undone.

use super::*;
use crate::hw::netlist::{read_text, status};

const KE: &str = "creality/ender3-v3-ke";

fn printer(name: &str) -> Machine {
    let dir = std::env::temp_dir().join(format!("scribbler-edit-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("fw")).unwrap();
    std::fs::create_dir_all(dir.join("cfg-now")).unwrap();
    // (a made-up program with a Klipper dictionary in it: simulated takes a chip whose program has one)
    std::fs::write(
        dir.join("fw/mcu0_001_G32-mcu0_005_000.bin"),
        crate::simdict::tests::program(&crate::simdict::tests::made_up("gd32f303xe", json!({}), &[], &[])),
    )
    .unwrap();
    std::fs::write(
        dir.join("cfg-now/printer.cfg"),
        "[mcu]\nserial: /dev/ttyS1\n[heater_bed]\nheater_pin: PB2\nsensor_pin: PC4\n[stepper_x]\nmicrosteps: 16\n",
    )
    .unwrap();
    let t = crate::hw::library::get("printers", KE).unwrap();
    let text = adopt::text_of(&adopt::machine_from(KE, t, Some("KE")), &["my KE".to_string()]);
    // (comments by hand: one on a line of its own, one at the end of a part's line)
    let text = text
        .replace("    \"hotend\":", "    // the hot end\n    \"hotend\":")
        .replace("\"cfg\": \"heater_bed\"},\n    \"bltouch\"", "\"cfg\": \"heater_bed\"},   // under the plate\n    \"bltouch\"");
    assert_eq!(text.matches("//").count(), 3);
    std::fs::write(dir.join(crate::hw::FILE), text).unwrap();
    let m = Machine { id: format!("edit-test-{name}"), dir, meta: json!({"name": name, "model": "ender3-v3-ke", "settings": {}}) };
    m.save().unwrap();
    m
}

fn text(m: &Machine) -> String {
    std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap()
}

fn value(m: &Machine) -> Value {
    jsonc::parse(&text(m)).unwrap().value
}

#[test]
fn members_are_added_removed_and_renamed_in_place() {
    let file = "{\n  \"parts\": {\n    // first\n    \"a\": {\"is\": \"x\"},   // the a\n    \"b\": {\"is\": \"y\", \"set\": {\"k\": 1}}   // the b\n  },\n  \"n\": 1\n}\n";
    // a new member: a line of its own after the last, whose comment stays with it
    let added = jsonc::add_member(file, "parts.c", &json!({"is": "z"})).unwrap();
    assert_eq!(added, file.replace("{\"k\": 1}}   // the b\n", "{\"k\": 1}},   // the b\n    \"c\": {\"is\": \"z\"}\n"));
    assert!(jsonc::add_member(file, "parts.a", &json!(1)).unwrap_err().contains("there already"));
    // into an object written on one line: as `set` adds
    assert_eq!(jsonc::add_member(file, "parts.b.set.j", &json!(2)).unwrap(), file.replace("{\"k\": 1}", "{\"k\": 1, \"j\": 2}"));
    // taken out again: the file as it was
    assert_eq!(jsonc::remove_member(&added, "parts.c").unwrap(), file);
    // a member in the middle goes with its line and its comment; one inside a line with its comma
    assert_eq!(jsonc::remove_member(file, "parts.a").unwrap(), file.replace("    \"a\": {\"is\": \"x\"},   // the a\n", ""));
    assert_eq!(jsonc::remove_member(file, "parts.b.set").unwrap(), file.replace(", \"set\": {\"k\": 1}", ""));
    assert_eq!(jsonc::remove_member(file, "parts.b.is").unwrap(), file.replace("\"is\": \"y\", ", ""));
    assert_eq!(jsonc::remove_member(file, "parts.b.set.k").unwrap(), file.replace("{\"k\": 1}", "{}"));
    assert!(jsonc::remove_member(file, "parts.z").is_err());
    // a name changed: nothing else
    assert_eq!(jsonc::rename_member(file, "parts.a", "first").unwrap(), file.replace("\"a\":", "\"first\":"));
    assert!(jsonc::rename_member(file, "parts.a", "b").unwrap_err().contains("there already"));
}

#[test]
fn a_value_is_set_in_place_and_refused_where_it_cannot_be() {
    let m = printer("set");
    let before = text(&m);
    let said = set(&m, "hotend", &[("watts".into(), "70".into())]).unwrap().join("\n");
    assert!(said.contains("hotend: watts = 70 (it was 60)") && said.contains("undo"), "{said}");
    assert_eq!(text(&m), before.replace("\"watts\": 60}, \"marks\"", "\"watts\": 70}, \"marks\""));
    // a parameter of a part that has no "set" yet; one of its allowed values, as a number
    set(&m, "stepper_y", &[("sense".into(), "-1".into())]).unwrap();
    assert_eq!(value(&m)["parts"]["stepper_y"]["set"], json!({"sense": -1}));
    // taken out: the type's default again, and the file as it was before
    set(&m, "stepper_y", &[("sense".into(), "".into())]).unwrap();
    assert_eq!(value(&m)["parts"]["stepper_y"]["set"], json!({}));
    // Klipper's section, a note, a place - and the comments are all still there
    set(&m, "model_fan", &[("cfg".into(), "fan".into()), ("note".into(), "a quieter one".into())]).unwrap();
    assert_eq!(
        (value(&m)["parts"]["model_fan"]["cfg"].as_str(), value(&m)["parts"]["model_fan"]["note"].as_str()),
        (Some("fan"), Some("a quieter one"))
    );
    set(&m, "x_stop", &[("at".into(), "x:-10".into())]).unwrap();
    assert_eq!(value(&m)["parts"]["x_stop"]["at"], json!({"joint": "x", "pos": -10}));
    assert_eq!(text(&m).matches("//").count(), 3);
    // what cannot be: nothing is written, and the reason is said
    let now = text(&m);
    let e = set(&m, "hotend", &[("wats".into(), "70".into())]).unwrap_err().to_string();
    assert!(e.contains("a heater/hotend has no parameter \"wats\" (did you mean watts?)"), "{e}");
    let e = set(&m, "hotend", &[("watts".into(), "900".into())]).unwrap_err().to_string();
    assert!(e.starts_with("NOT done") && e.contains("parts.hotend.set.watts: 900 W is outside 10-150"), "{e}");
    let e = set(&m, "hotent", &[("watts".into(), "70".into())]).unwrap_err().to_string();
    assert!(e.contains("no part \"hotent\" (did you mean hotend?)"), "{e}");
    assert_eq!(text(&m), now);
}

#[test]
fn a_part_is_plugged_added_removed_and_renamed() {
    let m = printer("parts");
    let before = text(&m);
    // moved to a raw pin: the config check's line says what printer.cfg now thinks of it
    let said = plug(&m, "bed_temp", "main.mcu.PC0").unwrap().join("\n");
    assert!(
        said.contains("bed_temp: on = \"main.mcu.PC0\" (it was \"main.TH_BED\")") && said.contains("config check: 1 problem"),
        "{said}"
    );
    assert_eq!(text(&m), before.replace("\"on\": \"main.TH_BED\"", "\"on\": \"main.mcu.PC0\""));
    let e = plug(&m, "bed_temp", "main.mcu.PB9").unwrap_err().to_string();
    assert!(e.contains("main.mcu.PB9 has no analogue input"), "{e}");
    plug(&m, "bed_temp", "main.TH_BED").unwrap();
    assert_eq!(text(&m), before);
    // added in the one-line form: a line of its own after the last part
    let said =
        add(&m, &["case_fan".into(), "=".into(), "fan/fan".into(), "on".into(), "main.mcu.PA8".into(), "cfg=fan_generic case".into()])
            .unwrap()
            .join("\n");
    assert!(said.starts_with("added: case_fan = fan/fan on main.mcu.PA8   (hardware.json:"), "{said}");
    assert!(text(&m).contains("\"cfg\": \"adxl345\", \"set\": {\"axes_map\": \"z,y,x\"}},\n    \"case_fan\": {\"is\": \"fan/fan\", \"on\": \"main.mcu.PA8\", \"cfg\": \"fan_generic case\"}\n  },"), "{}", text(&m));
    assert!(read_text(&text(&m), &defs_of(&m.dir)).unwrap().0.part("case_fan").is_some());
    // with a parameter, a joint and a place; what is wrong is refused
    add(&m, &["z_top=endstop/switch".into(), "on".into(), "main.mcu.PA7".into(), "at=z:246".into(), "pressed=high".into()]).unwrap();
    assert_eq!(
        value(&m)["parts"]["z_top"],
        json!({"is": "endstop/switch", "on": "main.mcu.PA7", "at": {"joint": "z", "pos": 246}, "set": {"pressed": "high"}})
    );
    assert!(add(&m, &["case_fan".into(), "=".into(), "fan/fan".into(), "on".into(), "main.mcu.PA9".into()])
        .unwrap_err()
        .to_string()
        .contains("already"));
    assert!(add(&m, &["f2".into(), "=".into(), "fan/fann".into(), "on".into(), "main.mcu.PA9".into()])
        .unwrap_err()
        .to_string()
        .contains("did you mean fan/fan?"));
    let e = add(&m, &["f2".into(), "=".into(), "fan/fan".into(), "on".into(), "main.mcu.PA8".into()]).unwrap_err().to_string();
    assert!(e.contains("main.mcu.PA8 is already used by part \"case_fan\""), "{e}");
    assert!(add(&m, &["f2".into(), "fan/fan".into()]).unwrap_err().to_string().starts_with("hw ID add NAME = TYPE on WHERE"));
    // removed: with their lines, and the file is what it was
    remove(&m, "z_top").unwrap();
    let said = remove(&m, "case_fan").unwrap().join("\n");
    assert!(said.starts_with("removed: case_fan = fan/fan on main.mcu.PA8"), "{said}");
    assert_eq!(text(&m), before);
    // a part something refers to stays
    let e = remove(&m, "hotend").unwrap_err().to_string();
    assert!(e.starts_with("NOT done") && e.contains("parts.hotend_temp.senses: the machine has no part \"hotend\""), "{e}");
    assert_eq!(text(&m), before);
    // renamed: what refers to it follows, Klipper's section stays, and the machine is the same machine
    let desc = |m: &Machine| super::super::lowered(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description;
    let d = desc(&m);
    let said = rename(&m, "hotend", "heater0").unwrap().join("\n");
    assert!(said.contains("parts.hotend_temp.senses follows") && said.contains("mechanics.tools[0].heater follows"), "{said}");
    assert_eq!(text(&m), before.replace("\"hotend\"", "\"heater0\""));
    assert_eq!(desc(&m), d);
    rename(&m, "stepper_x", "motor_x").unwrap();
    assert_eq!(
        (value(&m)["parts"]["motor_x"]["cfg"].as_str(), value(&m)["mechanics"]["kinematics"]["motors"]["x"].as_str()),
        (Some("stepper_x"), Some("motor_x"))
    );
    assert_eq!(desc(&m), d);
    assert!(rename(&m, "motor_x", "Motor X").unwrap_err().to_string().contains("lower-case letters"));
    assert_eq!(text(&m).matches("//").count(), 3);
}

#[test]
fn the_history_lists_undoes_and_reverts() {
    let m = printer("history");
    let first = text(&m);
    set(&m, "hotend", &[("watts".into(), "70".into())]).unwrap();
    let second = text(&m);
    plug(&m, "bed_temp", "main.mcu.PC0").unwrap();
    // a change by hand is a save too, noticed when the history is next looked at
    let by_hand = text(&m).replace("\"pos\": -12", "\"pos\": -11");
    std::fs::write(m.dir.join(crate::hw::FILE), &by_hand).unwrap();
    let h = history(&m).unwrap();
    assert!(h[0].starts_with("4 save(s)"), "{h:#?}");
    assert!(
        h[1].ends_with("the first one kept")
            && h[2].ends_with("changed: parts.hotend")
            && h[3].ends_with("changed: parts.bed_temp")
            && h[4].ends_with("changed: parts.x_stop   <- the file now"),
        "{h:#?}"
    );
    assert!(h[1].contains(" UTC  "));
    // undo: one save back each time
    let said = undo(&m).unwrap().join("\n");
    assert!(said.starts_with("undone: parts.x_stop"), "{said}");
    assert_eq!(text(&m), by_hand.replace("\"pos\": -11", "\"pos\": -12"));
    undo(&m).unwrap();
    assert_eq!(text(&m), second);
    undo(&m).unwrap();
    assert_eq!(text(&m), first);
    assert!(undo(&m).unwrap_err().to_string().starts_with("nothing to undo"));
    assert_eq!(std::fs::read_dir(m.dir.join(HISTORY).join("undone")).unwrap().count(), 3);
    // revert to a save, and to the template (the chips go on running as the file had them)
    set(&m, "hotend", &[("watts".into(), "80".into())]).unwrap();
    run::set(&m, None, crate::simchips::SIMULATED, false, None).unwrap();
    let stamp = history(&m).unwrap()[1].split_whitespace().next().unwrap().to_string();
    let said = revert(&m, &stamp).unwrap().join("\n");
    assert!(said.contains("changed: boards.main, parts.hotend"), "{said}");
    assert_eq!(text(&m), first);
    undo(&m).unwrap();
    assert_eq!(value(&m)["parts"]["hotend"]["set"]["watts"], 80);
    let said = revert(&m, "template").unwrap().join("\n");
    assert!(said.starts_with("reverted: the template creality/ender3-v3-ke again"), "{said}");
    assert_eq!(
        (value(&m)["parts"]["hotend"]["set"]["watts"].as_u64(), value(&m)["boards"]["main"]["chips"]["mcu"]["run"].as_str()),
        (Some(60), Some("simulated"))
    );
    assert!(revert(&m, "123").unwrap_err().to_string().contains("no save \"123\""));
}

#[test]
fn a_board_or_a_chip_is_disabled_with_everything_on_it() {
    let m = printer("board");
    let before = text(&m);
    // the printer's own computer cannot be
    let e = run::enable(&m, "host", false).unwrap_err().to_string();
    assert!(e.contains("board host (creality/nebula-pad) is the printer's own computer: it cannot be disabled"), "{e}");
    let by_hand =
        before.replace("\"host\": {\"is\": \"creality/nebula-pad\"}", "\"host\": {\"is\": \"creality/nebula-pad\", \"enabled\": false}");
    let e = read_text(&by_hand, &defs_of(&m.dir)).unwrap_err().to_string();
    assert!(e.contains("hardware.json:7  boards.host.enabled: board \"host\" (creality/nebula-pad) is the printer's own computer"), "{e}");
    // the mainboard: its chip and all sixteen parts go with it, and it is said
    let said = run::enable(&m, "main", false).unwrap().join("\n");
    assert!(
        said.starts_with("board main: disabled")
            && said.contains("with it go: its chip (mcu), and the 16 part(s) on it: stepper_x, ")
            && said.contains("Klipper will look for mcu"),
        "{said}"
    );
    let (machine, _) = read_text(&text(&m), &defs_of(&m.dir)).unwrap();
    // (the accelerometer on the pad's own SPI stays: it is on the host board)
    assert!(machine.chips.is_empty() && machine.parts.len() == 1 && machine.disabled.len() == 16);
    assert_eq!(machine.off[0].name(), "board main");
    let d = super::super::lowered(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description;
    assert_eq!((d["mcus"].clone(), d["axes"][0]["step"].clone(), d.get("hotend")), (json!([]), Value::Null, None));
    let s = status(&m).unwrap();
    assert_eq!(s["off"][0]["name"], "board main");
    assert_eq!(s["boards"]["main"]["enabled"], false);
    assert_eq!(s["boards"]["host"]["host"], true);
    assert!(super::super::show(&m).unwrap().iter().any(|l| l.starts_with("  board main = creality/ke-mainboard (rev 1)   DISABLED")));
    // the config check: the chip the configuration waits for is disabled - reported, never blocking
    let r = lint::of_printer(&m, false).unwrap();
    assert_eq!(r.findings.iter().map(|f| f.key.as_str()).collect::<Vec<_>>(), ["disabled:mcu.serial=/dev/ttyS1"]);
    assert!(r.findings[0].what.starts_with("needs chip mcu, and board main is disabled in the hardware file") && r.blocking().is_empty());
    // back: the file is what it was
    assert!(run::enable(&m, "main", true).unwrap()[0].starts_with("board main: enabled"));
    assert_eq!(text(&m), before);
    // one chip of a board, the same way
    let said = run::enable(&m, "main.mcu", false).unwrap().join("\n");
    assert!(said.starts_with("chip mcu of board main: disabled") && said.contains("the 16 part(s) on it"), "{said}");
    assert_eq!(value(&m)["boards"]["main"]["chips"]["mcu"]["enabled"], false);
    assert!(read_text(&text(&m), &defs_of(&m.dir)).unwrap().0.chips.is_empty());
    run::enable(&m, "main.mcu", true).unwrap();
    assert_eq!(text(&m), before);
    assert!(run::enable(&m, "main.cpu", false).unwrap_err().to_string().contains("has no chip \"cpu\": mcu"));
    // a part's own flag as before, and enabled again leaves no trace
    run::enable(&m, "model_fan", false).unwrap();
    run::enable(&m, "model_fan", true).unwrap();
    assert_eq!(text(&m), before);
}
