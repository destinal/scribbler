//! The config check on the KE: its template against a configuration with the stock KE's pins and
//! figures (written here: the maker's file is not in the repository), then one thing changed at
//! a time - in the configuration, or in the hardware file - and the finding that names it.

use super::*;
use crate::hw::netlist::{adopt, read_text, run};

const KE: &str = "creality/ender3-v3-ke";

/// The stock KE's hardware sections (pins, figures, polarities as Creality's F005 has them), in
/// two files, with a macro, comments, a host chip and a SAVE_CONFIG block.
const PRINTER_CFG: &str = "\
[include macros.cfg]
[include more/*.cfg]   # none
[mcu]
serial:/dev/ttyS1
baud:230400
[mcu rpi]
serial: /tmp/klipper_host_mcu
[prtouch_v2]
pres0_clk_pins: PA4   # the clock
pres0_sdo_pins: PC6
step_swap_pin: PA15
pres_swap_pin: PA15
[printer]
kinematics: cartesian
[stepper_x]
step_pin: PC2
dir_pin: !PB9
enable_pin: !PC3
microsteps: 16
rotation_distance: 40
endstop_pin: !PA5
position_endstop: -12
position_min: -12
position_max: 221
[tmc2208 stepper_x]
uart_pin:PB12
[stepper_y]
step_pin: PB8
dir_pin: PB7
enable_pin: !PC3
microsteps: 16
rotation_distance: 60
endstop_pin: !PA6
position_endstop: -20
position_min: -20
position_max: 223
[tmc2208 stepper_y]
uart_pin:PB13
[stepper_z]
step_pin: PB6
dir_pin: !PB5
enable_pin: !PC3
microsteps: 16
rotation_distance:8
endstop_pin:probe:z_virtual_endstop#PA15
position_max: 246
position_min: -5
[tmc2208 stepper_z]
uart_pin: PB14
[bltouch]
sensor_pin:PC14
control_pin: PC13
z_offset: 0
[filament_switch_sensor filament_sensor]
switch_pin: !PC15
[output_pin MainBoardFan]
pin: !PB1
[extruder]
step_pin: PB4
dir_pin: PB3
enable_pin: !PC3
microsteps: 16
rotation_distance: 7.53
heater_pin: PA1
sensor_type: EPCOS 100K B57560G104F
sensor_pin: PC5
[heater_bed]
heater_pin: PB2
sensor_type: EPCOS 100K B57560G104F
sensor_pin: PC4
[output_pin fan0]
pin:PA0
[heater_fan nozzle_fan]
pin: PC1
heater: extruder
[adxl345]
cs_pin: rpi:None
spi_bus: spidev2.0
axes_map: z,y,x

#*# <---------------------- SAVE_CONFIG ---------------------->
#*# DO NOT EDIT THIS BLOCK OR BELOW. The contents are auto-generated.
#*#
#*# [bltouch]
#*# z_offset = 1.696
#*#
#*# [bed_mesh default]
#*# points =
#*# \t  0.1, 0.2
#*# \t  0.0, 0.1
";

const MACROS: &str = "[gcode_macro LOAD]\nvariable_pin: 5\ngcode:\n  SET_PIN PIN=fan0 VALUE=1\n  G1 E10\n";

fn files(printer_cfg: &str) -> IndexMap<String, String> {
    [("printer.cfg", printer_cfg), ("macros.cfg", MACROS), ("factory_printer.cfg", "[stepper_x]\nstep_pin: PA9\n")]
        .into_iter()
        .map(|(n, t)| (n.to_string(), t.to_string()))
        .collect()
}

fn ke() -> String {
    let t = library::get("printers", KE).expect("the KE's template");
    adopt::text_of(&adopt::machine_from(KE, t, Some("KE")), &[])
}

/// The check of a hardware file's text against a configuration.
fn lint(hardware: &str, printer_cfg: &str) -> Report {
    let defs = Defs::library();
    let doc = jsonc::parse(hardware).unwrap();
    let (m, _) = read_text(hardware, &defs).unwrap_or_else(|e| panic!("{e}"));
    check(&m, &doc, &defs, &ghosts(&doc, &defs), &Cfg::read(&files(printer_cfg)), "a test")
}

fn keys(r: &Report) -> Vec<String> {
    r.findings.iter().filter(|f| !f.acked).map(|f| f.key.clone()).collect()
}

fn one(r: &Report) -> &Finding {
    let shown: Vec<&Finding> = r.findings.iter().filter(|f| !f.acked).collect();
    assert_eq!(shown.len(), 1, "{:#?}", keys(r));
    shown[0]
}

#[test]
fn the_configuration_is_read_as_klipper_reads_it() {
    let cfg = Cfg::read(&files(PRINTER_CFG));
    // printer.cfg and what it includes: not the file beside it that it does not include
    assert_eq!(cfg.files, ["printer.cfg", "macros.cfg"]);
    assert_eq!(cfg.get("stepper_x", "step_pin").map(|v| (v.text.as_str(), v.file.as_str(), v.line)), Some(("PC2", "printer.cfg", 16)));
    // a comment after a value is not the value; a key without a space after its colon is a key
    assert_eq!(cfg.get("stepper_z", "endstop_pin").unwrap().text, "probe:z_virtual_endstop");
    assert_eq!(cfg.get("prtouch_v2", "pres0_clk_pins").unwrap().text, "PA4");
    // the SAVE_CONFIG block goes over the rest, and its new sections are sections
    assert_eq!(cfg.get("bltouch", "z_offset").unwrap().text, "1.696");
    assert_eq!(cfg.get("bed_mesh default", "points").unwrap().text, "\n0.1, 0.2\n0.0, 0.1");
    assert_eq!(cfg.get("gcode_macro LOAD", "variable_pin").unwrap().file, "macros.cfg");
}

#[test]
fn the_stock_ke_checks_clean() {
    let r = lint(&ke(), PRINTER_CFG);
    assert!(keys(&r).is_empty(), "{:#?}", r.lines("KE", "ke", true));
    // every pin and figure of the sections above was looked at; the accelerometer's is the host's
    assert_eq!((r.ok, r.host), (50, 1), "{:#?}", r.lines("KE", "ke", true));
    assert_eq!(r.line("ke"), "config check: clean - printer.cfg and the hardware file agree");
    assert!(r.blocking().is_empty());
    let j = r.json("ke");
    assert_eq!((j["clean"].as_bool(), j["problems"].as_u64(), j["agree"].as_u64()), (Some(true), Some(0), Some(50)));
    // what Klipper saves and what a macro says changes nothing
    let saved = PRINTER_CFG
        .replace("z_offset = 1.696", "z_offset = 2.5")
        .replace("#*# [bed_mesh default]", "#*# [input_shaper]\n#*# shaper_freq_x = 40\n#*# [bed_mesh default]");
    assert!(keys(&lint(&ke(), &saved)).is_empty());
}

#[test]
fn a_part_moved_in_the_hardware_file_is_named_with_its_line_and_its_cure() {
    // the X motor plugged into the Y socket, the Y motor into the X socket
    let swapped = ke()
        .replace("\"on\": \"main.X_MOTOR\"", "\"on\": \"main.T_MOTOR\"")
        .replace("\"on\": \"main.Y_MOTOR\"", "\"on\": \"main.X_MOTOR\"")
        .replace("\"on\": \"main.T_MOTOR\"", "\"on\": \"main.Y_MOTOR\"");
    let r = lint(&swapped, PRINTER_CFG);
    let k = keys(&r);
    assert!(
        k.contains(&"wrong:stepper_x.step_pin:mcu.PC2".to_string()) && k.contains(&"wrong:tmc2208/stepper_y.uart_pin:mcu.PB13".to_string()),
        "{k:#?}"
    );
    let f = r.findings.iter().find(|f| f.key == "wrong:stepper_x.step_pin:mcu.PC2").unwrap();
    assert_eq!(f.says, "[stepper_x] step_pin PC2");
    assert_eq!(f.at, Some(("printer.cfg".to_string(), 16)));
    assert_eq!(f.what, "PC2 is stepper_y's step ([stepper_y]'s part); [stepper_x]'s own is stepper_x, on PB8 (main.Y_MOTOR)");
    assert!(
        f.part_form.as_deref().unwrap().starts_with("stepper_x = motor/stepper on main.Y_MOTOR drives=x sense=-1   (hardware.json:"),
        "{:?}",
        f.part_form
    );
    assert_eq!(r.blocking().len(), k.len());
    // the bed's thermistor moved to a raw pin: the section's pin has nothing, and the cure is to move it back
    let moved = ke().replace("\"on\": \"main.TH_BED\"", "\"on\": \"main.mcu.PC0\"");
    let r = lint(&moved, PRINTER_CFG);
    let f = one(&r);
    assert_eq!((f.class, f.key.as_str()), (Class::Wrong, "wrong:heater_bed.sensor_pin:mcu.PC4"));
    assert_eq!(f.what, "expects bed_temp's signal line on PC4; the hardware file has it on PC0 (main.mcu.PC0), and nothing on PC4");
    let fix = f.fix.as_ref().unwrap();
    assert_eq!(
        (fix.say.as_str(), &fix.edits),
        ("moves bed_temp to main.TH_BED", &vec![("parts.bed_temp.on".to_string(), json!("main.TH_BED"))])
    );
    assert_eq!(r.line("ke"), "config check: 1 problem: `scribbler hw ke lint`");
    // the two thermistors swapped: each section's pin has the other's
    let crossed = ke()
        .replace("\"on\": \"main.TH_BED\"", "\"on\": \"main.TH9\"")
        .replace("\"on\": \"main.TH0\"", "\"on\": \"main.TH_BED\"")
        .replace("\"on\": \"main.TH9\"", "\"on\": \"main.TH0\"");
    let r = lint(&crossed, PRINTER_CFG);
    assert_eq!(keys(&r), ["wrong:extruder.sensor_pin:mcu.PC5", "wrong:heater_bed.sensor_pin:mcu.PC4"]);
    assert_eq!(r.findings[0].what, "PC5 is bed_temp's signal ([heater_bed]'s part); [extruder]'s own is hotend_temp, on PC4 (main.TH_BED)");
}

#[test]
fn what_the_configuration_changed_is_named() {
    // a fan's pin moved in printer.cfg to a pin with nothing on it
    let r = lint(&ke(), &PRINTER_CFG.replace("pin: PC1\n", "pin: PA9\n"));
    let f = one(&r);
    assert_eq!(f.key, "wrong:heater_fan/nozzle_fan.pin:mcu.PA9");
    assert_eq!(f.fix.as_ref().unwrap().edits, [("parts.nozzle_fan.on".to_string(), json!("main.mcu.PA9"))]);
    // a pin that has another part: the hot end's thermistor read on the bed's pin
    let r = lint(&ke(), &PRINTER_CFG.replace("sensor_pin: PC5", "sensor_pin: PC4"));
    let f = &r.findings[0];
    assert_eq!(f.what, "PC4 is bed_temp's signal ([heater_bed]'s part); [extruder]'s own is hotend_temp, on PC5 (main.TH0)");
    // ... and on a fan's
    let r = lint(&ke(), &PRINTER_CFG.replace("sensor_pin: PC5", "sensor_pin: PA0"));
    assert_eq!(r.findings[0].what, "expects a thermistor's signal line; PA0 is model_fan's gate (PA0 (main.FAN_MODEL))");
    assert_eq!(r.findings[0].hints, ["[extruder]'s own part, hotend_temp, is on PC5"]);
    // a pin the chip does not have, a chip on another line, a chip the machine does not have
    let r = lint(&ke(), &PRINTER_CFG.replace("step_pin: PC2", "step_pin: PK2"));
    assert_eq!((r.findings[0].class, r.findings[0].key.as_str()), (Class::NoStart, "nostart:stepper_x.step_pin:mcu.PK2"));
    let r = lint(&ke(), &PRINTER_CFG.replace("serial:/dev/ttyS1", "serial:/dev/ttyS3"));
    assert_eq!(one(&r).key, "nostart:mcu.serial=/dev/ttyS3");
    let r = lint(&ke(), &format!("{PRINTER_CFG}\n[mcu nozzle_mcu]\nserial: /dev/ttyS7\n[fan]\npin: nozzle_mcu:PB8\n"));
    assert_eq!(one(&r).key, "nostart:mcu/nozzle_mcu.serial=/dev/ttyS7");
    // polarity: a direction pin without its "!", an end switch without it
    let r = lint(&ke(), &PRINTER_CFG.replace("dir_pin: !PB9", "dir_pin: PB9"));
    let f = one(&r);
    assert_eq!(f.key, "wrong:stepper_x.dir_pin:mcu.PB9:polarity");
    assert!(
        f.what.contains("does not invert (no \"!\")")
            && f.what.contains("stepper_x has sense -1")
            && f.what.ends_with("the motor would turn the other way than the firmware thinks"),
        "{}",
        f.what
    );
    assert_eq!(f.fix.as_ref().unwrap().edits, [("parts.stepper_x.set.sense".to_string(), json!(1))]);
    let r = lint(&ke(), &PRINTER_CFG.replace("endstop_pin: !PA6", "endstop_pin: ^PA6"));
    assert_eq!(one(&r).key, "wrong:stepper_y.endstop_pin:mcu.PA6:polarity");
    let r = lint(&ke(), &PRINTER_CFG.replace("pin: !PB1", "pin: PB1"));
    assert!(one(&r).fix.is_none(), "a board's connector is not a value to set");
    // figures: steps per mm, the switch's place, travel beyond the joint, the thermistor's type, the driver's kind
    let r = lint(&ke(), &PRINTER_CFG.replace("rotation_distance: 60", "rotation_distance: 40"));
    let f = one(&r);
    assert_eq!(f.key, "wrong:stepper_y.rotation_distance=40");
    assert!(
        f.what.starts_with(
            "gives 80.00 steps/mm (at 16 microsteps); the hardware file's y joint moves 60 mm a turn of stepper_y (53.33 steps/mm)"
        ),
        "{}",
        f.what
    );
    assert_eq!(f.fix.as_ref().unwrap().edits, [("mechanics.joints.y.mm_per_rev".to_string(), json!(40.0))]);
    assert!(
        keys(&lint(&ke(), &PRINTER_CFG.replace("rotation_distance: 60", "rotation_distance: 120\ngear_ratio: 2:1"))).is_empty(),
        "a gear that gives the same steps"
    );
    assert_eq!(
        one(&lint(&ke(), &PRINTER_CFG.replace("position_endstop: -12", "position_endstop: -10"))).key,
        "wrong:stepper_x.position_endstop=-10"
    );
    assert_eq!(one(&lint(&ke(), &PRINTER_CFG.replace("position_max: 246", "position_max: 260"))).key, "wrong:stepper_z.position_max=260");
    assert!(
        keys(&lint(&ke(), &PRINTER_CFG.replace("position_max: 246", "position_max: 200"))).is_empty(),
        "less travel than the machine has harms nothing"
    );
    let r = lint(
        &ke(),
        &PRINTER_CFG
            .replace("sensor_pin: PC4", "sensor_pin: PC4\nsensor_type: Generic 3950")
            .replace("sensor_type: EPCOS 100K B57560G104F\nsensor_pin: PC4", "sensor_pin: PC4"),
    );
    assert_eq!(one(&r).key, "wrong:heater_bed.sensor_type=Generic/3950");
    // a Semitec 104GT-2 in printer.cfg, the library's EPCOS in the file: named, and the fix makes it the library's 104GT-2
    let r = lint(&ke(), &PRINTER_CFG.replacen("sensor_type: EPCOS 100K B57560G104F", "sensor_type: ATC Semitec 104GT-2", 1));
    let f = one(&r);
    assert!(f.key.starts_with("wrong:") && f.key.ends_with(".sensor_type=ATC/Semitec/104GT-2"), "{}", f.key);
    assert!(f.fix.as_ref().is_some_and(|x| x.edits[0].1 == json!("thermistor/semitec-104gt2")), "{:?}", f.fix);
    let r = lint(&ke(), &format!("{PRINTER_CFG}\n[tmc2209 extruder]\nuart_pin: PB15\n"));
    assert_eq!(keys(&r), ["nostart:tmc2209/extruder:driver", "nothing:tmc2209/extruder.uart_pin:mcu.PB15"]);
    // microsteps are the firmware's to say (the declared exception): not a finding
    assert!(keys(&lint(&ke(), &PRINTER_CFG.replace("microsteps: 16\nrotation_distance: 40", "microsteps: 32\nrotation_distance: 40")))
        .is_empty());
    // a section the check has no table for: its pins are looked at all the same, and it is a note
    let r = lint(&ke(), &format!("{PRINTER_CFG}\n[neopixel light]\npin: PA0\n[static_digital_output x]\npins: PA10, !PA11\n"));
    assert_eq!(
        keys(&r),
        ["nothing:static_digital_output/x.pins:mcu.PA10", "nothing:static_digital_output/x.pins:mcu.PA11", "note:neopixel/light"]
    );
    assert_eq!(r.summary(), "2 with nothing there");
    // a section removed: its part is fitted and nothing mentions it
    let r = lint(&ke(), &PRINTER_CFG.replace("[heater_fan nozzle_fan]\npin: PC1\n", "[heater_fan nozzle_fan]\n"));
    let f = one(&r);
    assert_eq!((f.class, f.key.as_str(), f.says.as_str()), (Class::Unused, "unused:nozzle_fan", ""));
    assert!(r.blocking().is_empty());
}

#[test]
fn a_disabled_part_is_absent_and_the_sections_that_need_it_are_reported() {
    let off = ke().replace("\"is\": \"filament/switch\",", "\"is\": \"filament/switch\", \"enabled\": false,");
    let r = lint(&off, PRINTER_CFG);
    let f = one(&r);
    assert_eq!((f.class, f.key.as_str()), (Class::Disabled, "disabled:filament_switch_sensor/filament_sensor.switch_pin:mcu.PC15"));
    assert!(f.what.starts_with("needs filament_sensor's signal line on PC15, and filament_sensor is disabled in the hardware file (\"enabled\": false, hardware.json:"), "{}", f.what);
    assert!(f.what.ends_with("the firmware will read a constant level there"));
    assert!(f.part_form.as_deref().unwrap().contains("filament_sensor = filament/switch on main.FILAMENT DISABLED"));
    assert_eq!(f.fix.as_ref().unwrap().edits, [("parts.filament_sensor.enabled".to_string(), json!(true))]);
    // reported, and never what a strict start refuses for
    assert_eq!(r.line("ke"), "config check: 1 disabled: `scribbler hw ke lint`");
    assert!(r.blocking().is_empty());
    // a motor disabled: each of its lines that a section uses
    let off = ke().replace("\"on\": \"main.Y_MOTOR\",", "\"on\": \"main.Y_MOTOR\", \"enabled\": false,");
    let r = lint(&off, PRINTER_CFG);
    assert_eq!(
        keys(&r),
        ["disabled:stepper_y.step_pin:mcu.PB8", "disabled:stepper_y.dir_pin:mcu.PB7", "disabled:tmc2208/stepper_y.uart_pin:mcu.PB13"]
    );
}

#[test]
fn an_acknowledged_finding_is_counted_and_not_reported() {
    let moved = ke().replace("\"on\": \"main.TH_BED\"", "\"on\": \"main.mcu.PC0\"");
    let acked = jsonc::append(&moved, "ack", &json!("wrong:heater_bed.sensor_pin:mcu.PC4")).unwrap();
    let r = lint(&acked, PRINTER_CFG);
    assert!(keys(&r).is_empty() && r.blocking().is_empty());
    assert_eq!(
        (r.acknowledged(), r.line("ke")),
        (1, "config check: clean (1 acknowledged) - printer.cfg and the hardware file agree".to_string())
    );
    let shown = r.lines("KE", "ke", false).join("\n");
    assert!(!shown.contains("WRONG") && shown.contains("1 acknowledged and not shown"), "{shown}");
    assert!(r.lines("KE", "ke", true).join("\n").contains("[acknowledged]"));
    // a key whose finding is gone is said, so that the list does not rot
    let r = lint(&jsonc::append(&ke(), "ack", &json!("wrong:heater_bed.sensor_pin:mcu.PC4")).unwrap(), PRINTER_CFG);
    assert_eq!(r.stale, ["wrong:heater_bed.sensor_pin:mcu.PC4"]);
    // a list that is not one: a warning with its line, and the machine reads
    let (_, issues) = read_text(&ke().replace("\"format\": 3,", "\"format\": 3, \"ack\": \"all\","), &Defs::library()).unwrap();
    assert!(issues.len() == 1 && issues[0].say().contains("ack: \"ack\" is a list"), "{issues:?}");
}

#[test]
fn the_writer_adds_to_a_list_and_takes_from_it_in_place() {
    let text = "// mine\n{\n  \"format\": 3,   // keep\n  \"notes\": [\"a\"]   // the notes\n}\n";
    // a list that is not there: a member on a line of its own, the comment staying with what it was written beside
    let one = jsonc::append(text, "ack", &json!("k1")).unwrap();
    assert_eq!(one, "// mine\n{\n  \"format\": 3,   // keep\n  \"notes\": [\"a\"],   // the notes\n  \"ack\": [\"k1\"]\n}\n");
    // a further item: after the last, on its line
    let two = jsonc::append(&one, "ack", &json!("k 2")).unwrap();
    assert_eq!(two, one.replace("[\"k1\"]", "[\"k1\", \"k 2\"]"));
    // a list written one item a line keeps that
    let tall = "{\n  \"ack\": [\n    \"k1\",   // why\n    \"k2\"   // because\n  ]\n}\n";
    let three = jsonc::append(tall, "ack", &json!("k3")).unwrap();
    assert_eq!(three, "{\n  \"ack\": [\n    \"k1\",   // why\n    \"k2\",   // because\n    \"k3\"\n  ]\n}\n");
    assert_eq!(jsonc::append("{\"ack\": []}", "ack", &json!(1)).unwrap(), "{\"ack\": [1]}");
    assert_eq!(jsonc::append("{}", "ack", &json!(1)).unwrap(), "{\"ack\": [1]}");
    assert!(jsonc::append(text, "format", &json!(1)).unwrap_err().contains("not a list"));
    // taking one out: it goes with its comma, the others stay where they are
    assert_eq!(jsonc::remove_item(&two, "ack[0]").unwrap(), one.replace("\"k1\"", "\"k 2\""));
    assert_eq!(jsonc::remove_item(&two, "ack[1]").unwrap(), one);
    assert_eq!(jsonc::remove_item(&one, "ack[0]").unwrap(), one.replace("[\"k1\"]", "[]"));
    assert_eq!(jsonc::remove_item(&three, "ack[1]").unwrap(), "{\n  \"ack\": [\n    \"k1\",   // why\n    \"k3\"\n  ]\n}\n");
    assert_eq!(jsonc::remove_item(&three, "ack[2]").unwrap(), tall);
    assert!(jsonc::remove_item(&one, "ack[3]").is_err());
}

/// A printer's folder with the template's file and the configuration above as its last start read it.
fn printer(name: &str, settings: Value) -> crate::machine::Machine {
    let dir = std::env::temp_dir().join(format!("scribbler-lint-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("fw")).unwrap();
    std::fs::create_dir_all(dir.join("cfg-now")).unwrap();
    std::fs::write(dir.join("fw/mcu0_001_G32-mcu0_005_000.bin"), b"").unwrap();
    for (n, t) in files(PRINTER_CFG) {
        std::fs::write(dir.join("cfg-now").join(n), t).unwrap();
    }
    std::fs::write(dir.join(crate::hw::FILE), ke().replace("{\n", "// my KE\n{\n")).unwrap();
    let m = crate::machine::Machine {
        id: format!("lint-test-{name}"),
        dir,
        meta: json!({"name": name, "model": "ender3-v3-ke", "settings": settings}),
    };
    m.save().unwrap();
    m
}

fn hardware(m: &crate::machine::Machine) -> String {
    std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap()
}

#[test]
fn a_start_reports_and_only_a_strict_one_refuses() {
    let m = printer("start", json!({}));
    assert!(at_start(&m).is_ok());
    // a problem: said, and the start goes on
    std::fs::write(m.dir.join(crate::hw::FILE), hardware(&m).replace("\"on\": \"main.TH_BED\"", "\"on\": \"main.mcu.PC0\"")).unwrap();
    assert!(at_start(&m).is_ok());
    assert_eq!(of_printer(&m, false).unwrap().line(&m.id), "config check: 1 problem: `scribbler hw lint-test-start lint`");
    // strict (the setting): refused, with the finding
    let mut strict_m = crate::machine::Machine { id: m.id.clone(), dir: m.dir.clone(), meta: m.meta.clone() };
    strict_m.meta["settings"]["lint"] = json!("strict");
    let e = at_start(&strict_m).unwrap_err().to_string();
    assert!(
        e.starts_with("not started (strict config check)")
            && e.contains("WRONG [heater_bed] sensor_pin PC4: expects bed_temp's signal line on PC4"),
        "{e}"
    );
    // acknowledged: a strict start goes on
    let text = jsonc::append(&hardware(&m), "ack", &json!("wrong:heater_bed.sensor_pin:mcu.PC4")).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), text).unwrap();
    assert!(at_start(&strict_m).is_ok());
    // a disabled part does not stop a strict start either
    std::fs::write(
        m.dir.join(crate::hw::FILE),
        hardware(&m).replace("\"is\": \"filament/switch\",", "\"is\": \"filament/switch\", \"enabled\": false,"),
    )
    .unwrap();
    assert!(at_start(&strict_m).is_ok());
    assert_eq!(
        of_printer(&m, false).unwrap().line(&m.id),
        "config check: 1 disabled (1 acknowledged): `scribbler hw lint-test-start lint`"
    );
    // no printer.cfg: nothing to check, and no error
    std::fs::remove_file(m.dir.join("cfg-now/printer.cfg")).unwrap();
    assert!(at_start(&strict_m).is_ok());
    assert!(of_printer(&m, false).unwrap().no_config.is_some());
    // a printer that follows its printer.cfg has nothing to check against
    std::fs::remove_file(m.dir.join(crate::hw::FILE)).unwrap();
    assert!(of_printer(&m, false).unwrap_err().to_string().contains("has no hardware file"));
}

#[test]
fn status_and_hw_id_carry_the_count() {
    let m = printer("status", json!({}));
    std::fs::write(m.dir.join(crate::hw::FILE), hardware(&m).replace("\"on\": \"main.TH_BED\"", "\"on\": \"main.mcu.PC0\"")).unwrap();
    let s = crate::hw::netlist::status(&m).unwrap();
    let c = &s["config_check"];
    assert_eq!(
        (c["problems"].as_u64(), c["will_misbehave"].as_u64(), c["clean"].as_bool(), c["strict"].as_bool()),
        (Some(1), Some(1), Some(false), Some(false))
    );
    assert_eq!(c["findings"][0]["key"], "wrong:heater_bed.sensor_pin:mcu.PC4");
    assert_eq!((c["findings"][0]["file"].as_str(), c["findings"][0]["part"].as_str()), (Some("printer.cfg"), Some("bed_temp")));
    assert_eq!(crate::hw::netlist::show(&m).unwrap()[1], "config check: 1 problem: `scribbler hw lint-test-status lint`");
    // what the window's Hardware page needs of a part
    let p = s["parts"].as_array().unwrap().iter().find(|p| p["id"] == "hotend").unwrap();
    assert_eq!(
        (p["name"].as_str().is_some(), p["kind"].as_str(), p["cfg"].as_str(), p["enabled"].as_bool()),
        (true, Some("heater"), Some("extruder"), Some(true))
    );
    assert_eq!(p["params"]["watts"]["unit"], "W");
    let _ = run::enable(&m, "filament_sensor", false).unwrap();
    let s = crate::hw::netlist::status(&m).unwrap();
    assert_eq!(s["disabled"][0]["pins"], json!(["signal PC15"]));
    assert_eq!(s["config_check"]["disabled"], 1);
}

/// The check of the KE's template against a real configuration folder (the maker's or another
/// firmware's files are not in the repository): SCRIBBLER_LINT_CFG names a folder with a
/// printer.cfg and what it includes (a printer's cfg-now); the report is printed.
/// `cargo test -- --ignored --nocapture a_real_configuration`.
#[test]
#[ignore]
fn the_ke_template_against_a_real_configuration() {
    let Some(dir) = std::env::var_os("SCRIBBLER_LINT_CFG").map(std::path::PathBuf::from) else {
        eprintln!("SCRIBBLER_LINT_CFG is not set: nothing to check");
        return;
    };
    let files: IndexMap<String, String> = crate::cfg::matching(&dir, "*.cfg")
        .into_iter()
        .map(|p| (p.file_name().unwrap().to_string_lossy().to_string(), std::fs::read_to_string(&p).unwrap_or_default()))
        .collect();
    // (SCRIBBLER_LINT_TEMPLATE: another template than the KE's, such as creality/k1c)
    let id = std::env::var("SCRIBBLER_LINT_TEMPLATE").unwrap_or_else(|_| KE.to_string());
    let t = crate::hw::library::get("printers", &id).expect("the template");
    let (defs, text) = (Defs::library(), adopt::text_of(&adopt::machine_from(&id, t, None), &[]));
    let doc = jsonc::parse(&text).unwrap();
    let (m, _) = read_text(&text, &defs).unwrap();
    let r = check(&m, &doc, &defs, &ghosts(&doc, &defs), &Cfg::read(&files), "a folder");
    println!("{}", r.lines(&format!("the template {id}"), "ID", true).join("\n"));
    println!("ok: {}, host pins: {}", r.ok, r.host);
}

// ---- phase 5: the K1C

const K1C: &str = "creality/k1c";

/// The stock K1C's hardware sections (pins, figures, polarities as Creality's K1C_CR4CU220812S12 has them, with
/// its ways of writing: "nozzle_mcu: PB8", a multi_pin, two sections on one pin), written here: the maker's file
/// is not in the repository.
const K1C_CFG: &str = "\
[include macros.cfg]
[mcu]
serial: /dev/ttyS7
[mcu nozzle_mcu]
serial: /dev/ttyS1
[mcu leveling_mcu]
serial: /dev/ttyS9
[mcu rpi]
serial: /tmp/klipper_host_mcu
[temperature_sensor mcu_temp]
sensor_type: temperature_mcu
[temperature_sensor chamber_temp]
sensor_type: EPCOS 100K B57560G104F
sensor_pin: PC5
[duplicate_pin_override]
pins: PC0, PC5
[temperature_fan chamber_fan]
pin: PC0
sensor_type: EPCOS 100K B57560G104F
sensor_pin: PC5
[stepper_x]
step_pin: PC2
dir_pin: !PB9
enable_pin: !PC3
microsteps: 32
rotation_distance: 40
endstop_pin: tmc2209_stepper_x:virtual_endstop
position_endstop: 229
position_min: -5
position_max: 229
[tmc2209 stepper_x]
uart_pin:PA9
uart_address: 3
diag_pin: ^PB12
[stepper_y]
step_pin: PB8
dir_pin: !PB7
enable_pin: !PC3
microsteps: 32
rotation_distance: 40
endstop_pin: tmc2209_stepper_y:virtual_endstop
position_endstop: -0.5
position_min: -0.5
position_max: 227
[tmc2209 stepper_y]
uart_pin:PA10
uart_address: 3
diag_pin: ^PB13
[stepper_z]
step_pin: PB6
dir_pin: !PB5
enable_pin: !PC3
microsteps: 16
rotation_distance:8
gear_ratio: 64:20
endstop_pin: tmc2209_stepper_z:virtual_endstop# PA15   #probe:z_virtual_endstop
position_endstop: 0
position_max: 255
position_min: -5
[tmc2209 stepper_z]
uart_pin: PA11
uart_address: 3
diag_pin: ^PB14
[extruder]
step_pin: nozzle_mcu:PB1
dir_pin: nozzle_mcu:PB0
enable_pin: !nozzle_mcu:PB2
microsteps: 16
rotation_distance: 6.9
heater_pin: nozzle_mcu:PB7
sensor_type: EPCOS 100K B57560G104F
sensor_pin: nozzle_mcu:PA0
[tmc2209 extruder]
uart_pin: nozzle_mcu:PB11
uart_address: 3
tx_pin: nozzle_mcu:PB10
[heater_bed]
heater_pin: PB10
sensor_type: EPCOS 100K B57560G104F
sensor_pin: PC4
[filament_switch_sensor filament_sensor]
switch_pin: !PC15
[filament_switch_sensor filament_sensor_2]
switch_pin: !nozzle_mcu:PA10
[multi_pin heater_fans]
pins:nozzle_mcu:PB5,PB2
[heater_fan hotend_fan]
pin: multi_pin:heater_fans
[static_digital_output my_fan_output_pins]
pins: nozzle_mcu: PB6
[output_pin fan0]
pin: !nozzle_mcu: PB8
[output_pin fan1]
pin: PC0
[output_pin fan2]
pin: PB1
[output_pin LED]
pin:PB0
[adxl345]
cs_pin: nozzle_mcu:PA4
axes_map: x,-z,y
spi_software_sclk_pin: nozzle_mcu:PA5
spi_software_mosi_pin: nozzle_mcu:PA7
spi_software_miso_pin: nozzle_mcu:PA6
[prtouch_v2]  # K1
pres_cnt: 4
pres0_clk_pins: leveling_mcu:PA5
pres0_sdo_pins: leveling_mcu:PA1
pres1_clk_pins: leveling_mcu:PA2
pres1_sdo_pins: leveling_mcu:PA0
pres2_clk_pins: leveling_mcu:PA6
pres2_sdo_pins: leveling_mcu:PA3
pres3_clk_pins: leveling_mcu:PA7
pres3_sdo_pins: leveling_mcu:PA4
step_swap_pin: PC10
pres_swap_pin: leveling_mcu:PB1
[fan_feedback]
# fan0_pin: nozzle_mcu:PB3 # model fan
fan0_pin: nozzle_mcu:PB4 # throat fan
fan1_pin: PC6 # backplane fan
[printer]
kinematics: corexy
";

fn k1c() -> String {
    let t = library::get("printers", K1C).expect("the K1C's template");
    adopt::text_of(&adopt::machine_from(K1C, t, Some("K1C")), &[])
}

#[test]
fn the_stock_k1c_checks_clean() {
    let r = lint(&k1c(), K1C_CFG);
    assert!(keys(&r).is_empty(), "{:#?}", r.lines("K1C", "k1c", true));
    // the three chips' lines, every pin of the sections above (the case light's and the line held high: known to
    // the boards, not modelled), the figures, both sensorless axes, the accelerometer's axes, the drivers' addresses
    assert_eq!((r.ok, r.host, r.count(Class::Note)), (79, 0, 0), "{:#?}", r.lines("K1C", "k1c", true));
    assert!(r.lines("K1C", "k1c", true).last().unwrap().starts_with("not compared: pull-ups"));
}

#[test]
fn what_differs_on_a_k1c_is_named() {
    let hw = k1c();
    // "nozzle_mcu: PB8" is the tool head's PB8, not the mainboard's
    let r = lint(&hw, &K1C_CFG.replace("pin: !nozzle_mcu: PB8", "pin: nozzle_mcu: PB8"));
    let f = one(&r);
    assert_eq!((f.class, f.key.as_str()), (Class::Wrong, "wrong:output_pin/fan0.pin:nozzle.PB8:polarity"));
    // a speed signal expected on another pin: the fan's own is named
    let r = lint(&hw, &K1C_CFG.replace("fan1_pin: PC6", "fan1_pin: PC7"));
    assert_eq!(keys(&r), ["nothing:fan_feedback.fan1_pin:mcu.PC7"]);
    // the accelerometer turned in the configuration: one step takes it
    let r = lint(&hw, &K1C_CFG.replace("axes_map: x,-z,y", "axes_map: x, y, z"));
    let f = one(&r);
    assert_eq!(
        (f.class, f.key.as_str(), f.fix.as_ref().map(|x| x.edits.clone())),
        (Class::Wrong, "wrong:adxl345.axes_map=x,y,z", Some(vec![("parts.accel.set.axes_map".to_string(), json!("x,y,z"))]))
    );
    // a joint without a frame to meet, under a firmware that homes against it
    let r = lint(&hw.replace("\"range\": [-5.5, 229.2], \"hard_stops\": true", "\"range\": [-5.5, 229.2]"), K1C_CFG);
    let f = one(&r);
    assert_eq!((f.class, f.key.as_str()), (Class::Wrong, "wrong:stepper_x.endstop_pin=tmc2209_stepper_x:virtual_endstop"));
    assert_eq!(f.fix.as_ref().map(|x| x.edits.clone()), Some(vec![("mechanics.joints.x.hard_stops".to_string(), json!(true))]));
    // the firmware allowed further than the frame
    let r = lint(&hw, &K1C_CFG.replace("position_max: 229\n", "position_max: 235\n"));
    assert_eq!(keys(&r), ["wrong:stepper_x.position_max=235"]);
    // the line to the bed board: taken out of the file, or expected to end elsewhere
    let r = lint(&hw.replace(", {\"join\": [\"main.PROBE_SYNC\", \"bed.PROBE_SYNC\"]}", ""), K1C_CFG);
    assert_eq!(keys(&r), ["nothing:prtouch_v2.step_swap_pin:mcu.PC10", "nothing:prtouch_v2.pres_swap_pin:bed.PB1"]);
    let r = lint(&hw, &K1C_CFG.replace("pres_swap_pin: leveling_mcu:PB1", "pres_swap_pin: leveling_mcu:PB0"));
    assert_eq!(keys(&r), ["wrong:prtouch_v2.step_swap_pin:mcu.PC10", "nothing:prtouch_v2.pres_swap_pin:bed.PB0"]);
    // the chamber's thermistor disabled: both sections that read it say so; a fan with a speed signal disabled: three
    let line = |id: &str| hw.lines().find(|l| l.trim_start().starts_with(&format!("\"{id}\":"))).unwrap().to_string();
    let off = |id: &str| hw.replace(&line(id), &line(id).replacen('{', "{\"enabled\": false, ", 1));
    let r = lint(&off("chamber_temp"), K1C_CFG);
    assert_eq!(
        keys(&r),
        ["disabled:temperature_sensor/chamber_temp.sensor_pin:mcu.PC5", "disabled:temperature_fan/chamber_fan.sensor_pin:mcu.PC5"]
    );
    let r = lint(&off("board_fan"), K1C_CFG);
    assert_eq!(keys(&r), ["disabled:multi_pin/heater_fans.pins:mcu.PB2", "disabled:fan_feedback.fan1_pin:mcu.PC6"]);
    // the bed board disabled: its chip is what the configuration misses (the pins on it are not gone over one by one)
    let r = lint(
        &hw.replace("\"bed\": {\"is\": \"creality/k1-bed-board\"", "\"bed\": {\"enabled\": false, \"is\": \"creality/k1-bed-board\""),
        K1C_CFG,
    );
    assert_eq!(keys(&r), ["disabled:mcu/leveling_mcu.serial=/dev/ttyS9", "nothing:prtouch_v2.step_swap_pin:mcu.PC10"]);
}

/// A driver strapped to an address answers only at that address (the K1C's four TMC2209s, each alone on its line, at
/// 3): the section's uart_address, or Klipper's 0 where it has none, against the board's.
#[test]
fn a_driver_at_another_address_than_the_configuration_s_is_named() {
    let hw = k1c();
    // no uart_address: Klipper talks to address 0
    let r = lint(&hw, &K1C_CFG.replacen("uart_pin:PA10\nuart_address: 3\n", "uart_pin:PA10\n", 1));
    let f = one(&r);
    assert_eq!(
        (f.class, f.key.as_str(), f.says.as_str()),
        (Class::NoStart, "nostart:tmc2209/stepper_y.uart_address=0", "[tmc2209 stepper_y]")
    );
    assert_eq!(
        f.what,
        "the firmware talks to stepper_y's driver at address 0 (the section has no uart_address); on the board (drv_y) it has \
         address 3: no driver answers at 0, and Klipper stops"
    );
    let fix = f.fix.as_ref().unwrap();
    assert_eq!(fix.edits, [("parts.stepper_y.driver.set.address".to_string(), json!(0))]);
    // the fix taken: the printer's own word on its driver, and the check is clean
    let fixed = jsonc::set(&hw, &fix.edits[0].0, &fix.edits[0].1).unwrap();
    assert!(keys(&lint(&fixed, &K1C_CFG.replacen("uart_pin:PA10\nuart_address: 3\n", "uart_pin:PA10\n", 1))).is_empty());
    // another number: named at its line
    let cfg = K1C_CFG.replacen("uart_pin: nozzle_mcu:PB11\nuart_address: 3", "uart_pin: nozzle_mcu:PB11\nuart_address: 1", 1);
    let r = lint(&hw, &cfg);
    let f = one(&r);
    assert_eq!(
        (f.class, f.key.as_str(), f.says.as_str()),
        (Class::NoStart, "nostart:tmc2209/extruder.uart_address=1", "[tmc2209 extruder] uart_address 1")
    );
    let line = cfg.lines().position(|l| l == "uart_address: 1").unwrap() + 1;
    assert_eq!(f.at, Some(("printer.cfg".to_string(), line)));
    // not a number: Klipper's own error, not the machine's
    assert!(keys(&lint(&hw, &K1C_CFG.replacen("uart_address: 3", "uart_address: three", 1))).is_empty());
}

/// A joint's mm a turn that the machine reads from the configuration at each start ("calibration") is the
/// configuration's, as the bridge takes it: listed, not compared (the K1 Max's CFS-C firmware changes its own
/// configuration between 40 and 72 mm a turn; a start of the golden printer found 72).
#[test]
fn a_figure_read_from_the_configuration_at_each_start_is_not_compared() {
    let cfg = K1C_CFG.replacen("rotation_distance: 40", "rotation_distance: 72", 2);
    let r = lint(&k1c(), &cfg);
    assert_eq!(keys(&r), ["wrong:stepper_x.rotation_distance=72", "wrong:stepper_y.rotation_distance=72"]);
    let read = k1c().replacen("\"format\": 3,", "\"format\": 3,\n  \"calibration\": {\"mechanics.joints.x.mm_per_rev\": {\"section\": \"stepper_x\", \"key\": \"rotation_distance\"}, \"mechanics.joints.y.mm_per_rev\": {\"section\": \"stepper_y\", \"key\": \"rotation_distance\"}},", 1);
    for c in [K1C_CFG, cfg.as_str()] {
        let r = lint(&read, c);
        assert!(keys(&r).is_empty(), "{:#?}", r.lines("K1C", "k1c", true));
        assert_eq!((r.ok, r.calibration.len()), (77, 2), "{:?}", r.calibration);
    }
}

// ---- phase 5: the Creator 5

/// The Creator 5's X switch: [stepper_x] and [hd_home X] share its pin with opposite polarities, and Kalico reads it
/// with hd_home's ([duplicate_pin_override]) - that is the one compared. A name of [board_pins] is the pin it stands for.
#[test]
fn a_shared_pin_is_read_as_its_first_user_reads_it_and_an_alias_is_its_pin() {
    let id = "flashforge/creator5-pro";
    let hardware = adopt::text_of(&adopt::machine_from(id, library::get("printers", id).expect("the template"), Some("C5")), &[]);
    let cfg =
        "[mcu]\nserial: /dev/ttyS2\n[mcu eboard]\nserial: /dev/ttyS5\n[board_pins main]\naliases: X_STEP=PJ4, X_DIR=PJ5,\n  X_EN=PJ6\n\
               [stepper_x]\nstep_pin: X_STEP\ndir_pin: X_DIR\nenable_pin: !X_EN\nendstop_pin: PA15\n[hd_home X]\npin: !PA15\n";
    let wrong = |r: &Report| {
        keys(r)
            .into_iter()
            .filter(|k| k.starts_with("wrong:") || k.starts_with("nothing:") || k.starts_with("nostart:"))
            .collect::<Vec<_>>()
    };
    assert_eq!(wrong(&lint(&hardware, &format!("{cfg}[duplicate_pin_override]\npins: PA15\n"))), Vec::<String>::new());
    // without the override the axis's own key is the firmware's
    assert_eq!(wrong(&lint(&hardware, cfg)), ["wrong:stepper_x.endstop_pin:mcu.PA15:polarity"]);
    // the switch the other way round in the file: hd_home's key says so
    let r = lint(
        &hardware.replace("\"x_stop\": {", "\"x_stop\": {\"set\": {\"pressed\": \"high\"}, "),
        &format!("{cfg}[duplicate_pin_override]\npins: PA15\n"),
    );
    assert_eq!(wrong(&r), ["wrong:hd_home/X.pin:mcu.PA15:polarity"]);
}

/// A Creator 5's tool holders are hardware (the template's rev 3): where its firmware believes one is
/// ([creator5_toolchanger] tN_dock_x/y) is only said, as a note with the configuration's line, where it differs.
#[test]
fn a_holder_the_firmware_believes_elsewhere_is_a_note() {
    let id = "flashforge/creator5-pro";
    let hardware = adopt::text_of(&adopt::machine_from(id, library::get("printers", id).expect("the template"), Some("C5")), &[]);
    let factory = "[creator5_toolchanger]\nt0_dock_x: 298.219\nt0_dock_y: 56.472\nt1_dock_x: 298.605\nt1_dock_y: 107.100\n";
    let holders = |r: &Report| r.findings.iter().filter(|f| f.key.starts_with("note:holder.")).cloned().collect::<Vec<_>>();
    assert!(holders(&lint(&hardware, factory)).is_empty());
    let r = lint(&hardware, &factory.replace("t1_dock_x: 298.605", "t1_dock_x: 297.9"));
    let h = holders(&r);
    assert_eq!(h.len(), 1);
    assert_eq!((h[0].class, h[0].key.as_str(), h[0].at.clone()), (Class::Note, "note:holder.t1", Some(("printer.cfg".to_string(), 4))));
    assert_eq!(h[0].what, "the firmware thinks T1's holder is at X 297.9 Y 107.1, but it is at X 298.605 Y 107.1 (mechanics.changer.docks[1].at): off by -0.705 mm in X and 0 mm in Y. Picking up or returning T1 will be that far off, as on a real printer; the firmware's holder calibration fixes it");
}

// ---- phase 7: the lines a part wants (`export`), and edits whose lines put in by hand make the check clean

/// The lines put into the configuration by hand, as a user does: each key over the key of the same name in
/// its section, or added at the section's end; a section printer.cfg does not have, at its end.
fn applied(printer_cfg: &str, sections: &[super::super::export::Section]) -> String {
    let mut lines: Vec<String> = printer_cfg.lines().map(str::to_string).collect();
    for s in sections {
        let head = format!("[{}]", s.name);
        let Some(start) = lines.iter().position(|l| l.trim() == head) else {
            let at = lines.iter().position(|l| l.starts_with("#*#")).unwrap_or(lines.len());
            lines.splice(at..at, s.text().lines().map(str::to_string));
            continue;
        };
        let end = lines[start + 1..]
            .iter()
            .position(|l| l.starts_with('[') || l.starts_with("#*#"))
            .map(|e| start + 1 + e)
            .unwrap_or(lines.len());
        for (k, v) in &s.keys {
            let key_at = (start + 1..end).find(|&i| lines[i].split([':', '=']).next().map(str::trim) == Some(k.as_str()));
            match key_at {
                Some(i) => lines[i] = format!("{k}: {v}"),
                None => lines.insert(start + 1, format!("{k}: {v}")),
            }
        }
    }
    lines.join("\n") + "\n"
}

fn exported(hardware: &str, printer_cfg: &str, only: Option<&[String]>) -> Vec<super::super::export::Section> {
    let (m, _) = read_text(hardware, &Defs::library()).unwrap();
    super::super::export::sections(&m, Some(&Cfg::read(&files(printer_cfg))), only).unwrap()
}

#[test]
fn the_ke_s_lines_are_those_of_its_configuration() {
    // every pin key the export makes for the stock KE is the value its printer.cfg has (pull-ups aside)
    let cfg = Cfg::read(&files(PRINTER_CFG));
    let all = exported(&ke(), PRINTER_CFG, None);
    let mut n = 0;
    for s in &all {
        for (k, v) in &s.keys {
            let has = cfg.get(&s.name, k).unwrap_or_else(|| panic!("[{}] {k}: {v} - the configuration has no such key", s.name));
            assert_eq!(has.text.replace(['^', ' '], ""), v.replace(' ', ""), "[{}] {k}", s.name);
            n += 1;
        }
    }
    assert!(n >= 25, "{n} keys: {all:#?}");
    // and put into the configuration as they are, nothing changes
    assert!(keys(&lint(&ke(), &applied(PRINTER_CFG, &all))).is_empty());
}

#[test]
fn a_thermistor_replaced_and_its_lines_put_in_by_hand_check_clean() {
    let (t, said) = super::super::edit::replaced(&ke(), &Defs::library(), "hotend_temp", "thermistor/generic-3950", &[]).unwrap();
    assert_eq!(said[0], "hotend_temp: thermistor/ntc-100k -> thermistor/generic-3950");
    // (where it is, what it senses and its section stay)
    let doc = jsonc::parse(&t).unwrap();
    assert_eq!(doc.value["parts"]["hotend_temp"]["on"], "main.TH0");
    let before = lint(&t, PRINTER_CFG);
    assert!(matches!(&keys(&before)[..], [k] if k.contains("extruder.sensor_type")), "{:#?}", before.lines("KE", "ke", true));
    let lines = exported(&t, PRINTER_CFG, Some(&["hotend_temp".to_string()]));
    assert_eq!(lines.len(), 1);
    assert_eq!(lines[0].text(), "[extruder]\nsensor_pin: PC5\nsensor_type: Generic 3950\n");
    assert!(keys(&lint(&t, &applied(PRINTER_CFG, &lines))).is_empty());
    // a type that does not fit the place: refused, nothing written
    let e = super::super::edit::replaced(&ke(), &Defs::library(), "hotend_temp", "fan/fan", &[]).unwrap_err().to_string();
    assert!(e.contains("NOT replaced"), "{e}");
}

#[test]
fn parts_moved_to_other_connectors_and_their_lines_put_in_by_hand_check_clean() {
    // the model fan and the board fan change sockets
    let t = ke()
        .replace("\"on\": \"main.FAN_MODEL\"", "\"on\": \"main.FAN_X\"")
        .replace("\"on\": \"main.FAN_BOARD\"", "\"on\": \"main.FAN_MODEL\"")
        .replace("\"on\": \"main.FAN_X\"", "\"on\": \"main.FAN_BOARD\"");
    let before = lint(&t, PRINTER_CFG);
    assert!(!keys(&before).is_empty());
    let lines = exported(&t, PRINTER_CFG, Some(&["model_fan".to_string(), "board_fan".to_string()]));
    assert_eq!(lines.len(), 2, "{lines:#?}");
    assert!(
        keys(&lint(&t, &applied(PRINTER_CFG, &lines))).is_empty(),
        "{:#?}",
        lint(&t, &applied(PRINTER_CFG, &lines)).lines("KE", "ke", true)
    );
}

#[test]
fn a_board_swapped_for_one_with_the_same_connectors_checks_clean() {
    let (t, said) = super::super::edit::board_swapped(&ke(), &Defs::library(), "main", "creality/e3v3se-mainboard").unwrap();
    assert!(said[0].starts_with("board main: creality/ke-mainboard -> creality/e3v3se-mainboard;"), "{said:?}");
    assert!(said.iter().any(|l| l.contains("parts.hotend_temp: main.TH0")), "{said:?}");
    let all = exported(&t, PRINTER_CFG, None);
    assert!(
        keys(&lint(&t, &applied(PRINTER_CFG, &all))).is_empty(),
        "{:#?}",
        lint(&t, &applied(PRINTER_CFG, &all)).lines("KE", "ke", true)
    );
    // one whose connectors differ: refused with what has no place
    let e = super::super::edit::board_swapped(&ke(), &Defs::library(), "main", "creality/k1-nozzle-board").unwrap_err().to_string();
    assert!(e.starts_with("NOT swapped") && e.contains("has no connector"), "{e}");
}
