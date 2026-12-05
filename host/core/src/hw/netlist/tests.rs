//! Phase 1's gates in unit tests: the KE's template through the bridge gives, byte for byte, the
//! description cfg.rs makes of the stock printer.cfg (src/testdata/hw/desc-ke.json) and the
//! printer.json of real KEs (src/testdata/netlist/: three printers of this project's own, copied
//! as they were); a KE whose printer.cfg another firmware replaced is NOT the template and is
//! reproduced only with its differences written down; what is wrong in a file is said with its
//! line; what today's runtime cannot run is refused by name and count.

use super::*;
use crate::hw::library;

const KE: &str = "creality/ender3-v3-ke";
const KE_FIRMWARE: &str = "mcu0_001_G32-mcu0_005_000.bin";

fn data(folder: &str, name: &str) -> String {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src/testdata").join(folder).join(name);
    std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

/// A folder as a printer's fw/: the KE's chip firmware by name (its contents are not read).
fn fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join(KE_FIRMWARE), b"").unwrap();
    // (an older build beside it: the newest is taken)
    std::fs::write(dir.join("mcu0_001_G32-mcu0_004_000.bin"), b"").unwrap();
    dir
}

/// The KE's stock configuration, as far as the bridge reads one: the firmware's microsteps.
fn stock_cfg() -> crate::cfg::Config {
    crate::cfg::parse("[stepper_x]\nmicrosteps: 16\n[stepper_y]\nmicrosteps: 16\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n", std::path::Path::new("."))
}

/// The text of a machine made from the KE's template, as `adopt` writes it.
fn ke_text(title: &str) -> String {
    let t = library::get("printers", KE).expect("the KE's template");
    adopt::text_of(&adopt::machine_from(KE, t, Some(title)), &["a comment line".to_string()])
}

fn lowered(text: &str, cfg: Option<&crate::cfg::Config>) -> bridge::Output {
    let defs = Defs::library();
    let (m, issues) = read_text(text, &defs).unwrap_or_else(|e| panic!("{e}"));
    assert!(issues.is_empty(), "{:?}", issues.iter().map(Issue::say).collect::<Vec<_>>());
    bridge::lower(&m, &defs, Some(&fw()), cfg).unwrap_or_else(|r| panic!("refused: {r:?}"))
}

/// printer.json as `prepare` writes it: the description, then "guesses", then "heat" for fast heating.
fn printer_json(out: &bridge::Output, fast_heat: bool) -> String {
    let mut d = out.description.clone();
    d["guesses"] = json!(out.guesses);
    if let Some(h) = crate::machine::heat_description(&json!({"fast_heat": if fast_heat { "on" } else { "off" }})) {
        d["heat"] = h;
    }
    String::from_utf8(serde_json::to_vec_pretty(&d).unwrap()).unwrap()
}

#[test]
fn the_ke_template_gives_cfg_rs_s_description_byte_for_byte() {
    let out = lowered(&ke_text("Creality printer, from F005/printer.cfg"), Some(&stock_cfg()));
    let made = serde_json::to_string_pretty(&out.description).unwrap();
    assert_eq!(made, data("hw", "desc-ke.json").trim_end());
    assert_eq!(out.guesses, ["heaters: 60 W hotend, 300 W bed"]);
}

#[test]
fn the_ke_template_gives_real_kes_printer_json_byte_for_byte() {
    let out = lowered(&ke_text("Creality printer, from cfg-now/printer.cfg"), Some(&stock_cfg()));
    // two printers with fast heating on (a simulated-chips one and one from the golden ke-stock: the same bytes) ...
    assert_eq!(printer_json(&out, true), data("netlist", "ke-stock.printer.json"));
    // ... and one without
    assert_eq!(printer_json(&out, false), data("netlist", "ke-stock-no-fast-heat.printer.json"));
}

#[test]
fn what_the_bridge_leaves_out_and_takes_from_the_firmware_is_said() {
    let out = lowered(&ke_text("KE"), Some(&stock_cfg()));
    // the three fans of the board: today's runtime carries none of them (no speed signal)
    assert_eq!(out.report.len(), 3, "{:?}", out.report);
    assert!(out.report[0].starts_with("model_fan (fan/fan, [output_pin fan0]): a fan without a speed signal"), "{}", out.report[0]);
    // microsteps of the three UART drivers: from the configuration, said; the extruder's driver has none to set
    assert_eq!(out.from_firmware.len(), 3, "{:?}", out.from_firmware);
    assert_eq!(out.from_firmware[0], "stepper_x: microsteps 16, from printer.cfg's [stepper_x] microsteps (the driver is told at run time)");
}

#[test]
fn microsteps_follow_the_firmware_and_nothing_else_does() {
    // the firmware tells X's driver 32 microsteps, and changes what it believes of everything else
    let cfg = crate::cfg::parse("[stepper_x]\nmicrosteps: 32\nrotation_distance: 20\nstep_pin: PA0\nposition_max: 300\n[extruder]\nmicrosteps: 64\nheater_pin: PB0\n[stepper_z]\nposition_max: 100\n", std::path::Path::new("."));
    let stock = lowered(&ke_text("KE"), Some(&stock_cfg())).description;
    let out = lowered(&ke_text("KE"), Some(&cfg));
    let mut want = stock.clone();
    want["axes"][0]["steps_per_mm"] = json!(160.0);
    assert_eq!(out.description, want);
    assert!(out.from_firmware.iter().any(|f| f == "stepper_y: microsteps 16, the driver's default: printer.cfg's [stepper_y] has no microsteps"), "{:?}", out.from_firmware);
    // without any printer.cfg the machine is still whole (the drivers' default)
    let none = lowered(&ke_text("KE"), None);
    assert_eq!(none.description, stock);
    assert!(none.from_firmware[0].ends_with("there is no printer.cfg to take it from"));
}

/// The KE of this project that had SimpleAF installed while it still followed its printer.cfg:
/// its configuration lost [prtouch_v2] and says position_max 243, so cfg.rs took the strain gauge
/// out of the simulated machine and made it 3 mm lower. The template does not reproduce it (adopt
/// refuses, naming both); the same machine with those two differences WRITTEN DOWN does - a
/// recorded difference of that printer, not a silent change.
#[test]
fn a_ke_whose_config_simpleaf_replaced_is_not_the_template() {
    let has: Value = serde_json::from_str(&data("netlist", "ke-simpleaf.printer.json")).unwrap();
    let out = lowered(&ke_text("Creality printer, from cfg-now/printer.cfg"), Some(&stock_cfg()));
    let made: Value = serde_json::from_str(&printer_json(&out, true)).unwrap();
    let diff = adopt::differences(&has, &made);
    assert_eq!(diff, [
        "height: the printer has 243.0; the hardware file gives 246.0",
        "gauges: the printer has []; the hardware file gives [{\"clock\": \"0:PA4\", \"data\": \"0:PC6\", \"x\": 0.0, \"y\": 0.0}]",
        "gauge_per_mm: the printer has nothing; the hardware file gives 150000",
    ]);
    // the differences as that printer's own edits of its file
    let text = ke_text("Creality printer, from cfg-now/printer.cfg");
    let gauge = text.lines().find(|l| l.contains("\"nozzle_gauge\"")).expect("the gauge's line");
    let edited = text.replace(&format!("{gauge}\n"), "    // nozzle_gauge: not there (as this printer ran with SimpleAF's configuration)\n")
        .replace("\"range\": [-5, 246]", "\"range\": [-5, 243]");
    assert_ne!(edited, text);
    assert_eq!(edited.matches("243").count(), 1);
    let out = lowered(&edited, Some(&stock_cfg()));
    assert_eq!(printer_json(&out, true), data("netlist", "ke-simpleaf.printer.json"));
}

#[test]
fn a_hand_edit_moves_the_hardware_and_comments_are_read_past() {
    let text = ke_text("KE");
    let stock = lowered(&text, None).description;
    assert_eq!(stock["held_low"], json!({"0": "0:PC15"}));
    // the filament switch moved from its socket to a raw pin, with a comment beside it
    let edited = text.replace("\"on\": \"main.FILAMENT\"", "\"on\": \"main.mcu.PA7\" /* not a comment form */");
    assert!(read_text(&edited, &Defs::library()).is_err());
    let edited = text.replace("\"on\": \"main.FILAMENT\",", "\"on\": \"main.mcu.PA7\",   // moved by hand\n     ");
    let moved = lowered(&edited, None).description;
    let mut want = stock.clone();
    want["held_low"]["0"] = json!("0:PA7");
    assert_eq!(moved, want);
    // a signal of a connector, and the signals one by one, are the same wiring as the connector
    let by_signal = text.replace("\"on\": \"main.TH0\"", "\"on\": \"main.TH0.signal\"")
        .replace("\"on\": \"main.PROBE\"", "\"on\": {\"control\": \"main.mcu.PC13\", \"signal\": \"main.PROBE.signal\"}");
    assert_ne!(by_signal, text);
    assert_eq!(lowered(&by_signal, None).description, stock);
}

fn errors(text: &str) -> Vec<String> {
    let doc = jsonc::parse(text).unwrap_or_else(|e| panic!("line {}: {}", e.line, e.what));
    let (m, issues) = read(&doc, &Defs::library());
    assert_eq!(m.is_none(), issues.iter().any(|i| i.level == Level::Error));
    issues.iter().map(Issue::say).collect()
}

/// The line a text is on in the file (from 1).
fn line_of(text: &str, needle: &str) -> usize {
    1 + text.lines().position(|l| l.contains(needle)).unwrap_or_else(|| panic!("no line with {needle}"))
}

#[test]
fn what_is_wrong_is_said_with_its_line() {
    let text = ke_text("KE");
    // a connector's name written wrongly
    let t = text.replace("main.X_MOTOR", "main.X_MOTR");
    assert_eq!(errors(&t), [format!("hardware.json:{}  parts.stepper_x.on: board \"main\" has no connector X_MOTR (did you mean X_MOTOR?)", line_of(&t, "X_MOTR"))]);
    // a thermistor on a pin without an analogue input
    let t = text.replace("\"on\": \"main.TH0\"", "\"on\": {\"signal\": \"main.mcu.PB3\"}");
    let l = line_of(&t, "\"hotend_temp\"");
    assert_eq!(errors(&t), [
        format!("hardware.json:{l}  parts.hotend_temp.on: main.mcu.PB3 has no analogue input (a gd32f303's are PA0-PA7, PB0-PB1, PC0-PC5)"),
    ]);
    // two parts on one pin (PB3 is the extruder's direction line)
    let t = text.replace("\"on\": \"main.FILAMENT\"", "\"on\": \"main.mcu.PB3\"");
    assert_eq!(errors(&t), [format!("hardware.json:{}  parts.filament_sensor.on: main.mcu.PB3 is already used by part \"extruder\" (add \"shared\": true to both if that is meant)",
                                    line_of(&t, "\"filament_sensor\""))]);
    // a pin the chip does not have; a part type the library does not have; a part plugged into the wrong kind of socket
    let t = text.replace("\"on\": \"main.FILAMENT\"", "\"on\": \"main.mcu.PH3\"").replace("\"is\": \"heater/bed\"", "\"is\": \"heater/bedd\"")
        .replace("\"on\": \"main.FAN_MODEL\"", "\"on\": \"main.TH_BED\"");
    assert_eq!(errors(&t), [
        format!("hardware.json:{}  parts.bed_heater.is: no part type \"heater/bedd\" in the library (did you mean heater/bed?)", line_of(&t, "\"bed_heater\"")),
        format!("hardware.json:{}  parts.filament_sensor.on: main.mcu.PH3: a gd32f303 has no pin PH3", line_of(&t, "\"filament_sensor\"")),
        format!("hardware.json:{}  parts.model_fan.on: main.TH_BED is a connector of type \"analog\"; a fan/fan plugs into one of type \"power\"", line_of(&t, "\"model_fan\"")),
    ]);
    // a value outside its range, a parameter the type does not have (kept, warned of), a key nobody knows
    let t = text.replace("\"watts\": 60}", "\"watts\": 600, \"colour\": \"red\"}").replace("\"notes\":", "\"notess\":");
    let l = line_of(&t, "\"hotend\":");
    assert_eq!(errors(&t), [
        format!("hardware.json:{}  notess: \"notess\" is not a key this version knows: kept, not used (did you mean notes?)", line_of(&t, "\"notess\"")),
        format!("hardware.json:{l}  parts.hotend.set.watts: 600 W is outside 10-150"),
        format!("hardware.json:{l}  parts.hotend.set.colour: a heater/hotend has no parameter \"colour\": kept, not used"),
    ]);
    // the mechanics: a motor that is not there, a joint without its figure
    let t = text.replace("\"z\": \"stepper_z\"", "\"z\": \"steper_z\"").replace(", \"mm_per_rev\": 60", "");
    assert_eq!(errors(&t), [
        format!("hardware.json:{}  mechanics.kinematics.motors.z: the machine has no part \"steper_z\" (did you mean stepper_z?)", line_of(&t, "\"kinematics\"")),
        format!("hardware.json:{}  mechanics.joints.y: no \"mm_per_rev\": how far the joint moves for one turn of its motor", line_of(&t, "\"y\": {\"moves\"")),
    ]);
    // a board without its line to the host
    let t = text.replace("\"nets\": [{\"join\": [\"host.UART1\", \"main.HOST\"]}]", "\"nets\": []");
    assert_eq!(errors(&t), [format!("hardware.json:{}  boards.main: chip mcu of board \"main\" has no line to a host board: add a net such as {{\"join\": [\"host.UART1\", \"main.HOST\"]}}",
                                    line_of(&t, "\"main\": {\"is\""))]);
}

#[test]
fn a_file_that_is_not_json_is_refused_with_its_line() {
    let text = ke_text("KE");
    // a comma lost at the end of a part's line: said at the line after, where it is noticed
    let line = text.lines().find(|l| l.contains("\"stepper_y\"")).unwrap();
    let t = text.replace(line, line.trim_end_matches(','));
    let e = read_text(&t, &Defs::library()).err().unwrap().to_string();
    assert_eq!(e, format!("hardware.json:{}  a comma or }} should be here (is a comma missing at the end of the line before?)", line_of(&t, "\"stepper_z\"")));
    let e = jsonc::parse("{\n  \"a\": 1,\n  \"a\": 2\n}").err().unwrap();
    assert_eq!((e.line, e.what.as_str()), (3, "\"a\" is there twice"));
    let e = jsonc::parse("{\n  // a comment\n  \"a\": yes\n}").err().unwrap();
    assert_eq!((e.line, e.what.as_str()), (3, "\"yes\" is not a value (a text needs quotes)"));
    // numbers keep their form, comments are read past, and "//" inside a text is no comment
    let doc = jsonc::parse("{\"a\": [1, 1.0, -2.5e3], // c\n \"u\": \"http://x\"}").unwrap();
    assert_eq!(serde_json::to_string(&doc.value).unwrap(), "{\"a\":[1,1.0,-2500.0],\"u\":\"http://x\"}");
    assert_eq!(doc.line("u"), Some(2));
    assert_eq!(doc.line("a[2]"), Some(1));
    // another format is not this reader's
    let e = read_text("{\"format\": 1}", &Defs::library()).err().unwrap().to_string();
    assert!(e.contains("hardware.json:1  format: this reader takes \"format\": 3; the file says 1"), "{e}");
}

fn refused(text: &str) -> Vec<String> {
    let defs = Defs::library();
    let (m, _) = read_text(text, &defs).unwrap_or_else(|e| panic!("{e}"));
    bridge::lower(&m, &defs, None, None).err().unwrap_or_default()
}

#[test]
fn what_todays_runtime_cannot_run_is_refused_by_name_and_count() {
    let text = ke_text("KE");
    assert_eq!(refused(&text), Vec::<String>::new());
    // five filament switches: the runtime holds four
    let line = text.lines().find(|l| l.contains("\"filament_sensor\"")).unwrap();
    let more: String = (0..4).map(|i| format!("    \"filament_{i}\": {{\"is\": \"filament/switch\", \"on\": \"main.mcu.PD{i}\"}},\n")).collect();
    let t = text.replace(line, &format!("{more}{line}"));
    assert_eq!(refused(&t), ["this machine has 5 filament switches; today's runtime carries 4 (it needs the sized runtime, hw-netlist-design.md section 8)"]);
    // a delta
    let t = text.replace("\"type\": \"cartesian\"", "\"type\": \"delta\"");
    assert_eq!(refused(&t), ["mechanics.kinematics.type: \"delta\" - today's runtime moves cartesian and corexy machines only (it needs the kinematics module)"]);
    // a second hot end, and a thermistor of its own that heats nothing
    let line = text.lines().find(|l| l.contains("\"bed_heater\"")).unwrap();
    let t = text.replace(line, &format!("    \"hotend2\": {{\"is\": \"heater/hotend\", \"on\": {{\"gate\": \"main.mcu.PD0\"}}}},\n    \"room\": {{\"is\": \"thermistor/ntc-100k\", \"on\": \"main.mcu.PA2\"}},\n{line}"));
    assert_eq!(refused(&t), [
        "parts.hotend2: a second hot end - today's runtime has one (further hot ends come with the model that has them)",
        "parts.room: a thermistor that senses no heater - this version's bridge has no rule for it yet",
    ]);
}

#[test]
fn a_printer_runs_from_its_lock_not_from_the_library_of_the_day() {
    let text = ke_text("KE");
    let lib = Defs::library();
    let (m, _) = read_text(&text, &lib).unwrap();
    let lock = lib.lock(&m.uses);
    // every definition the machine uses is in it, whole, with its revision
    let keys: Vec<&String> = lock["definitions"].as_object().unwrap().keys().collect();
    assert_eq!(keys, ["printers/creality/ender3-v3-ke", "boards/creality/nebula-pad", "boards/creality/ke-mainboard", "chips/gd32f303", "devices/motor/stepper",
                      "devices/driver/tmc2208", "devices/driver/standalone", "devices/endstop/switch", "devices/heater/hotend", "devices/thermistor/ntc-100k",
                      "devices/heater/bed", "devices/probe/crtouch-builtin", "devices/load-cell/hx711", "devices/filament/switch", "devices/fan/fan"]);
    assert_eq!(lock["definitions"]["boards/creality/ke-mainboard"]["rev"], 1);
    // the same machine through the lock
    let locked = Defs::from_lock(&lock);
    let a = bridge::lower(&m, &lib, None, None).unwrap().description;
    let (m2, _) = read_text(&text, &locked).unwrap();
    assert_eq!(bridge::lower(&m2, &locked, None, None).unwrap().description, a);
    assert!(locked.newer_in_library().is_empty());
    // a printer that took the board when its FILAMENT socket was drawn on another pin keeps that drawing
    let mut old = lock.clone();
    old["definitions"]["boards/creality/ke-mainboard"]["definition"]["connectors"]["FILAMENT"]["signals"]["signal"] = json!("mcu.PA7");
    old["definitions"]["boards/creality/ke-mainboard"]["rev"] = json!(0);
    old["definitions"]["boards/creality/ke-mainboard"]["definition"]["rev"] = json!(0);
    let older = Defs::from_lock(&old);
    let (m3, _) = read_text(&text, &older).unwrap();
    assert_eq!(bridge::lower(&m3, &older, None, None).unwrap().description["held_low"], json!({"0": "0:PA7"}));
    assert_eq!(older.newer_in_library(), [("boards/creality/ke-mainboard".to_string(), 0, 1)]);
}

#[test]
fn the_machine_file_as_written_reads_as_the_template() {
    let t = library::get("printers", KE).unwrap();
    let machine = adopt::machine_from(KE, t, None);
    let text = adopt::text_of(&machine, &["one".to_string(), "two".to_string()]);
    assert!(text.starts_with("// one\n// two\n{\n  \"format\": 3,\n  \"title\": \"Ender-3 V3 KE\",\n  \"from\": \"creality/ender3-v3-ke\",\n"), "{text}");
    assert!(text.contains("\n    \"stepper_x\": {\"is\": \"motor/stepper\", \"on\": \"main.X_MOTOR\", \"drives\": \"x\", \"set\": {\"sense\": -1}},\n"), "{text}");
    assert_eq!(jsonc::parse(&text).unwrap().value, machine);
    assert_eq!(adopt::template_for("ender3-v3-ke").map(|(id, _)| id).as_deref(), Some(KE));
    assert!(adopt::template_for("k1c").is_none());
}
