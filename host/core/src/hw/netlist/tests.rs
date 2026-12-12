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
    crate::cfg::parse(
        "[stepper_x]\nmicrosteps: 16\n[stepper_y]\nmicrosteps: 16\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n",
        std::path::Path::new("."),
    )
}

/// The text of a machine made from the KE's template, as `adopt` writes it.
pub(super) fn ke_text(title: &str) -> String {
    let t = library::get("printers", KE).expect("the KE's template");
    adopt::text_of(&adopt::machine_from(KE, t, Some(title)), &["a comment line".to_string()])
}

fn lowered(text: &str, cfg: Option<&crate::cfg::Config>) -> bridge::Output {
    lowered_with(text, cfg, &fw())
}

fn lowered_with(text: &str, cfg: Option<&crate::cfg::Config>, fw: &std::path::Path) -> bridge::Output {
    let defs = Defs::library();
    let (m, issues) = read_text(text, &defs).unwrap_or_else(|e| panic!("{e}"));
    assert!(issues.is_empty(), "{:?}", issues.iter().map(Issue::say).collect::<Vec<_>>());
    let out = bridge::lower(&m, &defs, Some(fw), cfg).unwrap_or_else(|r| panic!("refused: {r:?}"));
    // each part left out said twice: for `hw ID` and, in a few words, for a start
    assert_eq!(out.report.len(), out.left_out.len(), "{:?} / {:?}", out.report, out.left_out);
    out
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
    assert_eq!(out.from_firmware[0], "stepper_x: microsteps 16, from printer.cfg's [stepper_x] microsteps (set in the driver at run time)");
}

#[test]
fn a_start_names_the_parts_left_out_but_not_an_unchanged_templates_own_fans() {
    let (defs, text) = (Defs::library(), ke_text("KE"));
    let file = jsonc::parse(&text).unwrap().value;
    let out = lowered(&text, Some(&stock_cfg()));
    // the KE's template as shipped: its three fans without a speed signal are its own - nothing said at a start
    assert_eq!(changes_from_template(&file, &defs), Some(vec![]));
    assert_eq!(left_out_line(&out.left_out, &file, &defs, "ke"), None);
    // the hardware file changed (by hand, or by the Hardware page), or no template (`hw import`, a generic printer): named
    let said = "not simulated: model_fan, nozzle_fan, board_fan (fans without a speed signal). The firmware still drives their pins. \
                `scribbler hw ke` has details.";
    let mut changed = file.clone();
    changed["notes"] = json!(["mine"]);
    assert_eq!(left_out_line(&out.left_out, &changed, &defs, "ke").as_deref(), Some(said));
    let mut imported = file.clone();
    imported.as_object_mut().unwrap().remove("from");
    assert_eq!(left_out_line(&out.left_out, &imported, &defs, "ke").as_deref(), Some(said));
    // anything else left out is said even of an unchanged template, grouped by why
    let mut more = out.left_out.clone();
    more.push(("z2".into(), "motors and switches beyond X, Y, Z and E"));
    assert_eq!(
        left_out_line(&more, &file, &defs, "ke").as_deref(),
        Some("not simulated: z2 (motors and switches beyond X, Y, Z and E). `scribbler hw ke` has details.")
    );
    assert_eq!(
        left_out_line(&more[2..], &changed, &defs, "ke").as_deref(),
        Some("not simulated: board_fan (fans without a speed signal); z2 (motors and switches beyond X, Y, Z and E). `scribbler hw ke` has details.")
    );
    assert_eq!(
        left_out_line(&out.left_out[..1], &imported, &defs, "ke").as_deref(),
        Some("not simulated: model_fan (fans without a speed signal). The firmware still drives its pin. `scribbler hw ke` has details.")
    );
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
    assert!(
        out.from_firmware
            .iter()
            .any(|f| f == "stepper_y: microsteps 16, the driver's default: printer.cfg's [stepper_y] has no microsteps"),
        "{:?}",
        out.from_firmware
    );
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
    let diff = adopt::differences(&has, &made, ("the printer has", "the hardware file gives"));
    assert_eq!(
        diff,
        [
            "height: 243.0 the printer has, 246.0 the hardware file gives",
            "gauge 1: {\"clock\": \"0:PA4\", \"data\": \"0:PC6\", \"x\": 0.0, \"y\": 0.0} the hardware file gives only",
            "gauge_per_mm: none the printer has, 150000 the hardware file gives",
        ]
    );
    // the differences as that printer's own edits of its file
    let text = ke_text("Creality printer, from cfg-now/printer.cfg");
    let gauge = text.lines().find(|l| l.contains("\"nozzle_gauge\"")).expect("the gauge's line");
    let edited = text
        .replace(&format!("{gauge}\n"), "    // nozzle_gauge: not there (as this printer ran with SimpleAF's configuration)\n")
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
    let by_signal = text
        .replace("\"on\": \"main.TH0\"", "\"on\": \"main.TH0.signal\"")
        .replace("\"on\": \"main.PROBE\"", "\"on\": {\"control\": \"main.mcu.PC13\", \"signal\": \"main.PROBE.signal\"}");
    assert_ne!(by_signal, text);
    assert_eq!(lowered(&by_signal, None).description, stock);
}

/// A part can stay in the file and not be fitted: `"enabled": false`.
#[test]
fn a_disabled_part_stays_in_the_file_and_is_not_built() {
    let text = ke_text("KE");
    let stock = lowered(&text, None).description;
    // said to be fitted: the same machine, byte for byte
    let said = text.replace("\"is\": \"filament/switch\",", "\"is\": \"filament/switch\", \"enabled\": true,");
    assert_ne!(said, text);
    assert_eq!(lowered(&said, None).description, stock);
    // not fitted: the switch's line is gone from the machine, nothing else changes, and the part is still known by name
    let off = text.replace("\"is\": \"filament/switch\",", "\"is\": \"filament/switch\", \"enabled\": false,");
    let (m, issues) = read_text(&off, &Defs::library()).unwrap();
    assert!(issues.is_empty());
    assert!(m.part("filament_sensor").is_none() && m.disabled.contains_key("filament_sensor"));
    let without = lowered(&off, None).description;
    assert_ne!(without["held_low"], stock["held_low"]);
    let mut same = without.clone();
    same["held_low"] = stock["held_low"].clone();
    assert_eq!(same, stock);
    // a word that is neither: an error with its line
    let bad = text.replace("\"is\": \"filament/switch\",", "\"is\": \"filament/switch\", \"enabled\": \"no\",");
    let e = errors(&bad);
    assert!(e.len() == 1 && e[0].contains("parts.filament_sensor.enabled: true (the part is fitted"), "{e:?}");
    // by command: one value written in place, shown, and back; a part the machine cannot be built without is refused
    let mut m = printer("off", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, None, &|_| {}).unwrap();
    let before = file(&m);
    let said = run::enable(&m, "filament_sensor", false).unwrap().join("\n");
    assert!(said.contains("filament_sensor: disabled") && said.contains("enable filament_sensor"), "{said}");
    assert!(show(&m).unwrap().iter().any(|l| l.starts_with("  filament_sensor = filament/switch DISABLED")));
    assert_eq!(status(&m).unwrap()["disabled"][0]["id"], "filament_sensor");
    run::enable(&m, "filament_sensor", true).unwrap();
    assert_eq!(file(&m).replace(", \"enabled\": true", "").replace("\"enabled\": true, ", ""), before);
    assert!(run::enable(&m, "filament_sensor", true).unwrap().join(" ").contains("enabled already"));
    assert!(run::enable(&m, "nothing", false).unwrap_err().to_string().contains("has no part \"nothing\""));
}

pub(super) fn errors(text: &str) -> Vec<String> {
    let doc = jsonc::parse(text).unwrap_or_else(|e| panic!("line {}: {}", e.line, e.what));
    let (m, issues) = read(&doc, &Defs::library());
    assert_eq!(m.is_none(), issues.iter().any(|i| i.level == Level::Error));
    issues.iter().map(Issue::say).collect()
}

/// The line a text is on in the file (from 1).
pub(super) fn line_of(text: &str, needle: &str) -> usize {
    1 + text.lines().position(|l| l.contains(needle)).unwrap_or_else(|| panic!("no line with {needle}"))
}

#[test]
fn what_is_wrong_is_said_with_its_line() {
    let text = ke_text("KE");
    // a connector's name written wrongly
    let t = text.replace("main.X_MOTOR", "main.X_MOTR");
    assert_eq!(
        errors(&t),
        [format!(
            "hardware.json:{}  parts.stepper_x.on: board \"main\" has no connector X_MOTR (did you mean X_MOTOR?)",
            line_of(&t, "X_MOTR")
        )]
    );
    // a thermistor on a pin without an analogue input
    let t = text.replace("\"on\": \"main.TH0\"", "\"on\": {\"signal\": \"main.mcu.PB3\"}");
    let l = line_of(&t, "\"hotend_temp\"");
    assert_eq!(
        errors(&t),
        [format!(
            "hardware.json:{l}  parts.hotend_temp.on: main.mcu.PB3 has no analogue input (a gd32f303's are PA0-PA7, PB0-PB1, PC0-PC5)"
        ),]
    );
    // two parts on one pin (PB3 is the extruder's direction line)
    let t = text.replace("\"on\": \"main.FILAMENT\"", "\"on\": \"main.mcu.PB3\"");
    assert_eq!(errors(&t), [format!("hardware.json:{}  parts.filament_sensor.on: main.mcu.PB3 is already used by part \"extruder\" (add \"shared\": true to both if that is meant)",
                                    line_of(&t, "\"filament_sensor\""))]);
    // a pin the chip does not have; a part type the library does not have; a part plugged into the wrong kind of socket
    let t = text
        .replace("\"on\": \"main.FILAMENT\"", "\"on\": \"main.mcu.PH3\"")
        .replace("\"is\": \"heater/bed\"", "\"is\": \"heater/bedd\"")
        .replace("\"on\": \"main.FAN_MODEL\"", "\"on\": \"main.TH_BED\"");
    assert_eq!(errors(&t), [
        format!("hardware.json:{}  parts.bed_heater.is: no part type \"heater/bedd\" in the library (did you mean heater/bed?)", line_of(&t, "\"bed_heater\"")),
        format!("hardware.json:{}  parts.filament_sensor.on: main.mcu.PH3: a gd32f303 has no pin PH3", line_of(&t, "\"filament_sensor\"")),
        format!("hardware.json:{}  parts.model_fan.on: main.TH_BED is a connector of type \"analog\"; a fan/fan plugs into one of type \"power\"", line_of(&t, "\"model_fan\"")),
    ]);
    // a value outside its range, a parameter the type does not have, a key nobody knows
    let t = text.replace("\"watts\": 60}", "\"watts\": 600, \"colour\": \"red\"}").replace("\"notes\":", "\"notess\":");
    let l = line_of(&t, "\"hotend\":");
    assert_eq!(
        errors(&t),
        [
            format!("hardware.json:{l}  parts.hotend.set.watts: 600 W is outside 10-150"),
            format!("hardware.json:{l}  parts.hotend.set.colour: a heater/hotend has no parameter \"colour\""),
            format!("hardware.json:{}  notess: \"notess\" is not a key of the file (did you mean notes?)", line_of(&t, "\"notess\"")),
        ]
    );
    // the mechanics: a motor that is not there, a joint without its figure
    let t = text.replace("\"z\": \"stepper_z\"", "\"z\": \"steper_z\"").replace(", \"mm_per_rev\": 60", "");
    assert_eq!(
        errors(&t),
        [
            format!(
                "hardware.json:{}  mechanics.kinematics.motors.z: the machine has no part \"steper_z\" (did you mean stepper_z?)",
                line_of(&t, "\"kinematics\"")
            ),
            format!(
                "hardware.json:{}  mechanics.joints.y: no \"mm_per_rev\": how far the joint moves for one turn of its motor",
                line_of(&t, "\"y\": {\"moves\"")
            ),
        ]
    );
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
    assert_eq!(
        e,
        format!(
            "hardware.json:{}  a comma or }} should be here (is a comma missing at the end of the line before?)",
            line_of(&t, "\"stepper_z\"")
        )
    );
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
    let more: String =
        (0..4).map(|i| format!("    \"filament_{i}\": {{\"is\": \"filament/switch\", \"on\": \"main.mcu.PD{i}\"}},\n")).collect();
    let t = text.replace(line, &format!("{more}{line}"));
    assert_eq!(
        refused(&t),
        ["this machine has 5 filament switches; today's runtime carries 4 (it needs the sized runtime, hw-netlist-design.md section 8)"]
    );
    // a delta
    let t = text.replace("\"type\": \"cartesian\"", "\"type\": \"delta\"");
    assert_eq!(refused(&t), ["mechanics.kinematics.type: \"delta\" - today's runtime moves cartesian and corexy machines only (it needs the kinematics module)"]);
    // a second hot end with its thermistor is a further one (a machine with several tools: the Creator 5's rule,
    // below); the runtime holds three of those
    let line = text.lines().find(|l| l.contains("\"bed_heater\"")).unwrap();
    let further = |n: usize| -> String {
        (0..n).map(|i| format!("    \"hotend{i}\": {{\"is\": \"heater/hotend\", \"on\": {{\"gate\": \"main.mcu.PD{i}\"}}}},\n    \"hotend{i}_temp\": {{\"is\": \"thermistor/ntc-100k\", \"on\": \"main.mcu.{}\", \"senses\": \"hotend{i}\"}},\n", ["PA2", "PA3", "PA7", "PC0"][i])).collect()
    };
    let t = text.replace(line, &format!("{}{line}", further(1)));
    assert_eq!(lowered(&t, None).description["hotends"], json!([{"pin": "0:PD0", "adc_mcu": 0, "adc_channel": 2}]));
    let t = text.replace(line, &format!("{}{line}", further(4)));
    assert_eq!(
        refused(&t),
        ["this machine has 4 further hot ends; today's runtime carries 3 (it needs the sized runtime, hw-netlist-design.md section 8)"]
    );
    // (a thermistor that heats nothing feels the room: the K1C's rule, below)
    let t = text.replace(
        line,
        &format!(
            "    \"room\": {{\"is\": \"thermistor/ntc-100k\", \"on\": \"main.mcu.PA2\", \"cfg\": \"temperature_sensor room\"}},\n{line}"
        ),
    );
    assert_eq!(lowered(&t, None).description["thermistors"], json!([{"mcu": 0, "channel": 2, "name": "room"}]));
    // ... and one that senses something which is not a heater is an error of the file (the strict check; a file
    // from before that check is still refused by the bridge)
    let t = text.replace(
        line,
        &format!("    \"room\": {{\"is\": \"thermistor/ntc-100k\", \"on\": \"main.mcu.PA2\", \"senses\": \"bltouch\"}},\n{line}"),
    );
    assert_eq!(
        errors(&t),
        [format!(
            "hardware.json:{}  parts.room.senses: \"bltouch\" is a probe/crtouch-builtin, not a heater (the heaters: hotend, bed_heater)",
            line_of(&t, "\"room\"")
        )]
    );
    let old = Defs { lenient: true, ..Defs::library() };
    let (m, _) = read_text(&t, &old).unwrap();
    let said = bridge::lower(&m, &old, Some(&fw()), None).unwrap_err();
    assert!(
        said[0].starts_with("parts.room: a thermistor that senses \"bltouch\", which is not a heater fitted in this machine"),
        "{said:?}"
    );
}

#[test]
fn a_printer_runs_from_its_lock_not_from_the_library_of_the_day() {
    let text = ke_text("KE");
    let lib = Defs::library();
    let (m, _) = read_text(&text, &lib).unwrap();
    let lock = lib.lock(&m.uses);
    // every definition the machine uses is in it, whole, with its revision
    let keys: Vec<&String> = lock["definitions"].as_object().unwrap().keys().collect();
    assert_eq!(
        keys,
        [
            "printers/creality/ender3-v3-ke",
            "boards/creality/nebula-pad",
            "boards/creality/ke-mainboard",
            "chips/gd32f303",
            "devices/motor/stepper",
            "devices/driver/tmc2208",
            "devices/driver/standalone",
            "devices/endstop/switch",
            "devices/heater/hotend",
            "devices/thermistor/ntc-100k",
            "devices/heater/bed",
            "devices/probe/crtouch-builtin",
            "devices/load-cell/hx711",
            "devices/filament/switch",
            "devices/fan/fan",
            "devices/accel/adxl345-spi"
        ]
    );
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
    assert!(
        text.starts_with("// one\n// two\n{\n  \"format\": 3,\n  \"title\": \"Ender-3 V3 KE\",\n  \"from\": \"creality/ender3-v3-ke\",\n"),
        "{text}"
    );
    assert!(
        text.contains(
            "\n    \"stepper_x\": {\"is\": \"motor/stepper\", \"on\": \"main.X_MOTOR\", \"drives\": \"x\", \"set\": {\"sense\": -1}},\n"
        ),
        "{text}"
    );
    assert_eq!(jsonc::parse(&text).unwrap().value, machine);
    assert_eq!(adopt::template_for("ender3-v3-ke").map(|(id, _)| id).as_deref(), Some(KE));
    assert_eq!(adopt::template_for("k1c").map(|(id, _)| id).as_deref(), Some(K1C));
    for (model, id) in [("k1", "creality/k1"), ("k1-se", "creality/k1-se"), ("k1-max", "creality/k1-max")] {
        assert_eq!(adopt::template_for(model).map(|(id, _)| id).as_deref(), Some(id));
    }
    // (the CFS-C firmware's K1s are other machines to their firmware: templates of their own)
    assert_eq!(adopt::template_for("k1max-cfsc").map(|(id, _)| id).as_deref(), Some("creality/k1max-cfsc"));
}

// ---- phase 2: the file owns each chip's run mode

use crate::machine::Machine as Printer;
use crate::simchips::{EMULATED, SIMULATED};

/// A printer's folder as `create` leaves a KE's, as far as this module reads it: the chip's
/// firmware by name, the configuration as it is now (its microsteps), and the printer.json a
/// start wrote (a real KE's, fast heating on). No image: nothing here starts it.
pub(super) fn printer(name: &str, model: &str, settings: Value) -> Printer {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("fw")).unwrap();
    std::fs::create_dir_all(dir.join("cfg-now")).unwrap();
    // (a made-up program with a Klipper dictionary in it: simulated takes a chip whose program has one)
    std::fs::write(
        dir.join("fw").join(KE_FIRMWARE),
        crate::simdict::tests::program(&crate::simdict::tests::made_up("gd32f303xe", json!({}), &[], &[])),
    )
    .unwrap();
    std::fs::write(
        dir.join("cfg-now/printer.cfg"),
        "[stepper_x]\nmicrosteps: 16\n[stepper_y]\nmicrosteps: 16\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n",
    )
    .unwrap();
    std::fs::write(dir.join("printer.json"), data("netlist", "ke-stock.printer.json")).unwrap();
    let mut s = json!({"fast_heat": "on"});
    for (k, v) in settings.as_object().into_iter().flatten() {
        s[k] = v.clone();
    }
    let m = Printer { id: format!("netlist-test-{name}"), dir, meta: json!({"name": name, "model": model, "settings": s}) };
    m.save().unwrap();
    m
}

fn file(m: &Printer) -> String {
    std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap()
}

fn run_of(m: &Printer) -> String {
    run::chips(&m.dir).unwrap()[0].run.clone()
}

/// machine.json as it is on disk: what a later `Machine::open` would read.
fn stored_settings(m: &Printer) -> Value {
    serde_json::from_slice::<Value>(&std::fs::read(m.dir.join("machine.json")).unwrap()).unwrap()["settings"].clone()
}

#[test]
fn the_writer_changes_one_value_and_keeps_every_other_byte() {
    let text = "// the machine\n{\n  \"format\": 3,   // do not change\n  \"boards\": {\n    \"host\": {\"is\": \"creality/nebula-pad\"},\n    \"main\": {\"is\": \"creality/ke-mainboard\", \"chips\": {\"mcu\": {\"run\": \"emulated\", \"firmware\": \"stock\"}}}   // the chip\n  },\n  \"odd\":   [ 1,2 ,3 ]\n}\n// the end\n";
    // a value that is there: replaced where it stands
    let new = jsonc::set(text, "boards.main.chips.mcu.run", &json!("simulated")).unwrap();
    assert_eq!(new, text.replace("\"run\": \"emulated\"", "\"run\": \"simulated\""));
    assert_eq!(new.len(), text.len() + 1);
    // a value that is not: the last member of its object, before the comment that ends the line
    let new = jsonc::set(text, "boards.main.chips.mcu.unproven", &json!(true)).unwrap();
    assert_eq!(new, text.replace("\"firmware\": \"stock\"}", "\"firmware\": \"stock\", \"unproven\": true}"));
    // objects on the way that are missing are made with it; an empty one is filled
    let new = jsonc::set(text, "boards.host.chips.soc.run", &json!("emulated")).unwrap();
    assert_eq!(
        new,
        text.replace(
            "{\"is\": \"creality/nebula-pad\"}",
            "{\"is\": \"creality/nebula-pad\", \"chips\": {\"soc\": {\"run\": \"emulated\"}}}"
        )
    );
    let empty = "{\"a\": {}, // x\n \"b\": 1}";
    assert_eq!(jsonc::set(empty, "a.k", &json!(2)).unwrap(), "{\"a\": {\"k\": 2}, // x\n \"b\": 1}");
    assert_eq!(jsonc::set(empty, "c", &json!([1, "x"])).unwrap(), "{\"a\": {}, // x\n \"b\": 1, \"c\": [1, \"x\"]}");
    // every line but the one changed is the same line
    let new = jsonc::set(text, "boards.main.chips.mcu.run", &json!("simulated")).unwrap();
    let differing: Vec<usize> = text.lines().zip(new.lines()).enumerate().filter(|(_, (a, b))| a != b).map(|(i, _)| i + 1).collect();
    assert_eq!(differing, [6]);
    // what cannot be done is refused, and nothing comes back
    assert!(jsonc::set(text, "format.x", &json!(1)).unwrap_err().contains("not an object"));
    assert!(jsonc::set(text, "odd[1]", &json!(1)).is_ok(), "an item that is there can be replaced");
    assert!(jsonc::set(text, "odd[7]", &json!(1)).is_err());
    assert!(jsonc::set("{ \"a\": ", "a", &json!(1)).unwrap_err().starts_with("line 1"));
}

#[test]
fn the_file_says_how_each_chip_runs() {
    let defs = Defs::library();
    let text = ke_text("KE");
    // nothing said: emulated, as every printer was
    let (m, issues) = read_text(&text, &defs).unwrap();
    assert!(issues.is_empty());
    assert_eq!((m.chips[0].id.as_str(), m.chips[0].run.as_str(), m.chips[0].path().as_str()), ("mcu", EMULATED, "boards.main.chips.mcu"));
    // said: read, without a word (phase 1 warned that it was not used)
    let sim = jsonc::set(&text, "boards.main.chips.mcu.run", &json!("simulated")).unwrap();
    let (m, issues) = read_text(&sim, &defs).unwrap();
    assert!(issues.is_empty(), "{:?}", issues.iter().map(Issue::say).collect::<Vec<_>>());
    assert_eq!(m.chips[0].run, SIMULATED);
    // the run mode is not in the description: printer.json stays what it is, byte for byte
    let sim = jsonc::set(&ke_text("Creality printer, from cfg-now/printer.cfg"), "boards.main.chips.mcu.run", &json!("simulated")).unwrap();
    assert_eq!(printer_json(&lowered(&sim, Some(&stock_cfg())), true), data("netlist", "ke-stock.printer.json"));
    // something else: an error on its line, with the nearest word
    let bad = jsonc::set(&text, "boards.main.chips.mcu.run", &json!("simulatd")).unwrap();
    let e = errors(&bad);
    assert_eq!(e.len(), 1);
    assert!(
        e[0].starts_with(&format!(
            "hardware.json:{}  boards.main.chips.mcu.run: a controller chip runs \"emulated\"",
            line_of(&bad, "\"main\": {")
        )),
        "{}",
        e[0]
    );
    assert!(e[0].ends_with("not \"simulatd\" (did you mean simulated?)"), "{}", e[0]);
    assert!(errors(&jsonc::set(&text, "boards.main.chips.mcu.run", &json!(true)).unwrap())[0].contains("not true"));
    assert!(
        errors(&jsonc::set(&text, "boards.main.chips.mcu.unproven", &json!("yes")).unwrap())[0].contains("\"unproven\" is true or false")
    );
}

#[test]
fn a_new_printer_of_a_templated_model_is_made_on_the_file_with_its_chips_simulated() {
    // the default: every chip simulated where that is proven (the KE is), said
    let mut m = printer("new-default", "ender3-v3-ke", json!({}));
    let said = std::cell::RefCell::new(Vec::new());
    adopt::at_create(&mut m, None, &|l| said.borrow_mut().push(l.to_string())).unwrap();
    assert!(adopted(&m.dir) && m.dir.join(LOCK).is_file());
    assert_eq!(run_of(&m), SIMULATED);
    assert!(file(&m).contains("\"chips\": {\"mcu\": {\"firmware\": \"stock\", \"run\": \"simulated\"}}"), "{}", file(&m));
    assert!(file(&m).starts_with("// The hardware of this printer") && file(&m).contains("by `scribbler create`"));
    let said = said.into_inner().join("\n");
    assert!(
        said.contains("chips: mcu simulated; the printer's own computer emulated (the default for a new printer")
            && said.contains("run CHIP|all emulated|simulated"),
        "{said}"
    );
    // nothing of it in machine.json; the dial shows it
    assert!(stored_settings(&m).as_object().unwrap().keys().all(|k| !crate::simchips::is_setting(k)), "{}", stored_settings(&m));
    assert_eq!(run::settings(&m)["chips"], SIMULATED);
    assert_eq!(crate::tweaks::dials(&m.model(), &run::settings(&m))["hardware"], "simulated");
    // what its start writes is what it was made with
    let c = checked(&m, &m.dir.join("cfg-now")).unwrap();
    let (mut d, mut g) = (c.out.description.clone(), c.out.guesses.clone());
    m.describe_rest(&mut d, &mut g);
    // (titled by the model's name, not by the configuration's path as the reading of printer.cfg titled it)
    assert_eq!(d["name"], "Ender-3 V3 KE");
    d["name"] = json!("Creality printer, from cfg-now/printer.cfg");
    assert_eq!(String::from_utf8(serde_json::to_vec_pretty(&d).unwrap()).unwrap(), data("netlist", "ke-stock.printer.json"));

    // the choice: run=emulated (and the dial's word for the chips' firmware, mixed)
    for word in ["emulated", "mixed", " Emulated "] {
        let mut m = printer("new-emulated", "ender3-v3-ke", json!({}));
        adopt::at_create(&mut m, Some(word), &|_| {}).unwrap();
        assert!(adopted(&m.dir));
        assert_eq!(run_of(&m), EMULATED, "{word}");
        assert!(file(&m).contains("\"run\": \"emulated\""));
        assert_eq!(crate::tweaks::dials(&m.model(), &run::settings(&m))["hardware"], "emulated");
    }
    let mut m = printer("new-simulated", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, Some("simulated"), &|_| {}).unwrap();
    assert_eq!(run_of(&m), SIMULATED);
    assert!(adopt::at_create(&mut printer("new-bad", "ender3-v3-ke", json!({})), Some("fast"), &|_| {})
        .unwrap_err()
        .to_string()
        .contains("run=fast: emulated or mixed"));

    // a firmware whose configuration the template does not give: the printer is made on the nearest file, a draft, and
    // what differs is said
    let mut m = printer("new-differs", "ender3-v3-ke", json!({}));
    std::fs::write(m.dir.join("printer.json"), data("netlist", "ke-simpleaf.printer.json")).unwrap();
    let said = std::cell::RefCell::new(Vec::new());
    adopt::at_create(&mut m, None, &|l| said.borrow_mut().push(l.to_string())).unwrap();
    assert!(adopted(&m.dir) && m.dir.join(LOCK).exists());
    assert!(review::is_draft(&jsonc::parse(&file(&m)).unwrap().value));
    let said = said.into_inner().join("\n");
    assert!(said.contains("the nearest match, marked as a draft") && said.contains("  height: 243.0 now, 246.0 on the template"), "{said}");

    // a model without a template (the K2 Plus, not supported yet): its file is drafted from its printer.cfg; where
    // that cannot be done (here: a printer.cfg with no chip) it is not made, and how to make a file by hand is said
    let mut m = printer("new-k2plus", "k2-plus", json!({}));
    let e = adopt::at_create(&mut m, None, &|l| panic!("nothing to say: {l}")).unwrap_err().to_string();
    assert!(e.contains("no hardware file could be drafted") && e.contains("scribbler hw import PRINTER.CFG model=k2-plus"), "{e}");
    assert!(!adopted(&m.dir) && !m.dir.join(crate::hw::FILE).exists());
    assert_eq!(stored_settings(&m), json!({"fast_heat": "on"}));
}

#[test]
fn the_settings_and_the_dial_change_the_file_in_place() {
    let mut m = printer("presets", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, None, &|_| {}).unwrap();
    // a file with a hand's marks in it
    let by_hand =
        file(&m).replace("\"main\": {", "\"main\":   {").replace("\"stepper_x\"", "// my X motor\n    \"stepper_x\"") + "// the end\n";
    std::fs::write(m.dir.join(crate::hw::FILE), &by_hand).unwrap();
    let only_run_differs = |m: &Printer, kind: &str| {
        assert_eq!(file(m), by_hand.replace("\"run\": \"simulated\"", &format!("\"run\": \"{kind}\"")));
        assert_eq!(run_of(m), kind);
        assert!(stored_settings(m).as_object().unwrap().keys().all(|k| !crate::simchips::is_setting(k)), "{}", stored_settings(m));
    };
    // chips= and chip.NAME= (by the printer's name for it, or Klipper's)
    m.set_settings(&json!({"chips": "emulated"})).unwrap();
    only_run_differs(&m, EMULATED);
    m.set_settings(&json!({"chip.mcu": "simulated"})).unwrap();
    only_run_differs(&m, SIMULATED);
    // taken away: emulated, what a chip is when nothing is said - the value stays in the file
    m.set_settings(&json!({"chips": null})).unwrap();
    only_run_differs(&m, EMULATED);
    assert!(m.set_settings(&json!({"chip.nozzle": "simulated"})).unwrap_err().to_string().contains("this printer's chips are mcu"));
    assert!(m.set_settings(&json!({"chips": "fast"})).unwrap_err().to_string().contains("simulated (our own translation"));
    only_run_differs(&m, EMULATED);
    // the Hardware dial, and its name at `create`
    m.set_settings(&json!({"hardware": "simulated"})).unwrap();
    only_run_differs(&m, SIMULATED);
    assert_eq!(crate::tweaks::dials(&m.model(), &run::settings(&m))["hardware"], "simulated");
    m.set_settings(&json!({"run": "emulated"})).unwrap();
    only_run_differs(&m, EMULATED);
    assert_eq!(crate::tweaks::dials(&m.model(), &run::settings(&m))["hardware"], "emulated");
    m.set_settings(&json!({"run": "mixed"})).unwrap();
    only_run_differs(&m, EMULATED);
    assert_eq!(crate::tweaks::dials(&m.model(), &run::settings(&m))["hardware"], "mixed");
    assert!(m.set_settings(&json!({"run": "fast"})).is_err());
    // `hw ID run`
    let said = run::set(&m, Some("mcu"), SIMULATED, false, None).unwrap();
    assert!(
        said[0].starts_with("chip mcu: simulated (it was emulated) (hardware.json:") && said[1] == "from the printer's next start",
        "{said:?}"
    );
    only_run_differs(&m, SIMULATED);
    assert_eq!(
        run::set(&m, None, SIMULATED, false, None).unwrap(),
        [format!("chip mcu: simulated already (hardware.json:{})", line_of(&file(&m), "\"main\":   {"))]
    );
    // what machine.json may still say of the chips (written there by an older version, or by hand) is not read
    m.meta["settings"]["chips"] = json!("emulated");
    m.meta["settings"]["chip.mcu"] = json!("emulated");
    m.save().unwrap();
    assert_eq!(run::settings(&m)["chips"], SIMULATED);
    assert!(run::settings(&m)["chip.mcu"].is_null());
    assert!(crate::simchips::simulated(&run::settings(&m), "mcu"));
    // every text the file had is kept, the newest last
    let kept: Vec<String> =
        std::fs::read_dir(m.dir.join(HISTORY)).unwrap().flatten().map(|e| std::fs::read_to_string(e.path()).unwrap()).collect();
    assert!(kept.len() >= 4 && kept.len() <= 20 && kept.contains(&by_hand) && kept.contains(&file(&m)), "{}", kept.len());

    // a printer that follows its printer.cfg: its settings are what they are, and the old way is untouched
    let legacy = printer("presets-legacy", "ender3-v3-ke", json!({"chips": "simulated"}));
    assert_eq!(run::settings(&legacy), legacy.meta["settings"]);
    assert!(run::set(&legacy, None, EMULATED, false, None).unwrap_err().to_string().contains("has no hardware file"));
}

/// `hw ID run CHIP simulated dict=FILE` and its setting: the file checked, a copy in the printer's folder, the
/// hardware file says it beside "run"; emulated (or simulated by its own program) takes it away.
#[test]
fn a_chip_is_simulated_with_a_chosen_files_dictionary() {
    use crate::simdict::tests::{made_up, program};
    let mut m = printer("dict", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, None, &|_| {}).unwrap();
    let files = std::env::temp_dir().join(format!("scribbler-netlist-{}-dict-files", std::process::id()));
    let _ = std::fs::remove_dir_all(&files);
    std::fs::create_dir_all(&files).unwrap();
    let mine = files.join("my klipper.bin");
    std::fs::write(&mine, program(&made_up("gd32f303xe", json!({}), &[], &[]))).unwrap();
    let said = run::set(&m, Some("mcu"), SIMULATED, false, Some(&mine)).unwrap();
    assert!(
        said.iter().any(|l| l.contains("simulated with the dictionary from my klipper.bin") && l.contains("chip's flash are not changed")),
        "{said:?}"
    );
    assert!(file(&m).contains("\"dict\": \"chip-dict/mcu/my klipper.bin\""), "{}", file(&m));
    assert_eq!(crate::simchips::dict_of(&run::settings(&m), "mcu"), Some("chip-dict/mcu/my klipper.bin"));
    assert!(m.dir.join("chip-dict/mcu/my klipper.bin").is_file());
    let status = crate::simchips::status(&m);
    assert_eq!(
        (status[0]["said"].as_str(), status[0]["dictionary_from"].as_str()),
        (Some("simulated with the dictionary from my klipper.bin"), Some("my klipper.bin"))
    );
    assert!(stored_settings(&m).as_object().unwrap().keys().all(|k| !crate::simchips::is_setting(k)));
    // refused, and the file as it was: a dictionary of another family, dict= with emulated or for all chips
    let before = file(&m);
    let bed = files.join("bed.bin");
    std::fs::write(&bed, program(&made_up("gd32e230x8", json!({}), &[], &[]))).unwrap();
    assert!(run::set(&m, Some("mcu"), SIMULATED, false, Some(&bed)).unwrap_err().to_string().contains("same chip family"));
    assert!(run::set(&m, Some("mcu"), EMULATED, false, Some(&mine)).is_err());
    assert!(run::set(&m, None, SIMULATED, false, Some(&mine)).is_err());
    assert_eq!(file(&m), before);
    assert!(m.dir.join("chip-dict/mcu/my klipper.bin").is_file());
    // emulated undoes it: the file says nothing of a dictionary, the copy is gone
    run::set(&m, Some("mcu"), EMULATED, false, None).unwrap();
    assert!(!file(&m).contains("\"dict\"") && !m.dir.join("chip-dict").exists());
    // the setting's ways; simulated without dict= speaks by its own program's again
    m.set_settings(&json!({"chip.mcu": format!("simulated dict={}", mine.display())})).unwrap();
    assert!(file(&m).contains("chip-dict/mcu/my klipper.bin") && run_of(&m) == SIMULATED);
    m.set_settings(&json!({"chip.mcu": "simulated"})).unwrap();
    assert!(!file(&m).contains("\"dict\"") && run_of(&m) == SIMULATED && !m.dir.join("chip-dict").exists());
    m.set_settings(&json!({"chip.mcu.dict": mine.display().to_string()})).unwrap();
    assert!(file(&m).contains("chip-dict/mcu/my klipper.bin"));
    m.set_settings(&json!({"chip.mcu.dict": null})).unwrap();
    assert!(!file(&m).contains("\"dict\"") && run_of(&m) == SIMULATED);
    // the chip's own flash holds a program written only in part: simulated by it is refused up front, dict= is not
    std::fs::create_dir_all(m.dir.join(crate::runner::CHIP_FLASH)).unwrap();
    std::fs::write(m.dir.join(crate::runner::CHIP_FLASH).join("mcu.bin"), &program(&made_up("gd32f303xe", json!({}), &[], &[]))[..800])
        .unwrap();
    run::set(&m, Some("mcu"), EMULATED, false, None).unwrap();
    assert!(run::set(&m, Some("mcu"), SIMULATED, false, None).unwrap_err().to_string().contains("written only in part"));
    assert_eq!(run_of(&m), EMULATED);
    run::set(&m, Some("mcu"), SIMULATED, false, Some(&mine)).unwrap();
    assert_eq!(run_of(&m), SIMULATED);
    let _ = std::fs::remove_dir_all(&files);
}

/// The same on a printer that follows its printer.cfg (Legacy): machine.json's settings say it.
#[test]
fn a_legacy_printers_chip_is_simulated_with_a_chosen_files_dictionary() {
    use crate::simdict::tests::{made_up, program};
    let mut m = printer("dict-legacy", "ender3-v3-ke", json!({}));
    let files = std::env::temp_dir().join(format!("scribbler-netlist-{}-dict-legacy-files", std::process::id()));
    let _ = std::fs::remove_dir_all(&files);
    std::fs::create_dir_all(&files).unwrap();
    let mine = files.join("klipper.hex");
    std::fs::write(&mine, program(&made_up("gd32f303xe", json!({}), &[], &[]))).unwrap();
    m.set_settings(&json!({"chip.mcu": {"run": "simulated", "dict": mine.display().to_string()}})).unwrap();
    assert_eq!(
        (stored_settings(&m)["chip.mcu"].as_str(), stored_settings(&m)["chip.mcu.dict"].as_str()),
        (Some(SIMULATED), Some("chip-dict/mcu/klipper.hex"))
    );
    assert_eq!(crate::simchips::status(&m)[0]["said"], "simulated with the dictionary from klipper.hex");
    assert!(m.dir.join("chip-dict/mcu/klipper.hex").is_file());
    let bed = files.join("bed.bin");
    std::fs::write(&bed, program(&made_up("gd32e230x8", json!({}), &[], &[]))).unwrap();
    assert!(m
        .set_settings(&json!({"chip.mcu": format!("simulated dict={}", bed.display())}))
        .unwrap_err()
        .to_string()
        .contains("same chip family"));
    assert_eq!(stored_settings(&m)["chip.mcu.dict"], "chip-dict/mcu/klipper.hex");
    // emulated undoes it, with the copy; so does chips=...
    m.set_settings(&json!({"chip.mcu": "emulated"})).unwrap();
    assert!(stored_settings(&m)["chip.mcu.dict"].is_null() && !m.dir.join("chip-dict").exists());
    m.set_settings(&json!({"chip.mcu.dict": mine.display().to_string()})).unwrap();
    m.set_settings(&json!({"chips": "simulated"})).unwrap();
    assert!(stored_settings(&m)["chip.mcu.dict"].is_null() && !m.dir.join("chip-dict").exists());
    m.set_settings(&json!({"chip.mcu.dict": mine.display().to_string()})).unwrap();
    m.set_settings(&json!({"chip.mcu": null})).unwrap();
    assert!(stored_settings(&m)["chip.mcu.dict"].is_null() && !m.dir.join("chip-dict").exists());
    let _ = std::fs::remove_dir_all(&files);
}

#[test]
fn a_chip_is_simulated_only_where_it_can_be_and_unproven_only_when_asked() {
    let defs = Defs::library();
    let text = ke_text("KE");
    let (machine, _) = read_text(&text, &defs).unwrap();
    let mcus = lowered(&text, Some(&stock_cfg())).description["mcus"].clone();
    // a model on which simulated chips were not seen through a print: only when asked for, and the file says so
    let e = run::set_in_text(&text, &machine.chips, &mcus, None, SIMULATED, false, false, "scribbler hw x run all simulated --unproven")
        .unwrap_err()
        .to_string();
    assert!(e.contains("not been seen through a print") && e.ends_with("scribbler hw x run all simulated --unproven"), "{e}");
    let (asked, _) = run::set_in_text(&text, &machine.chips, &mcus, None, SIMULATED, false, true, "").unwrap();
    assert!(asked.contains("{\"firmware\": \"stock\", \"run\": \"simulated\", \"unproven\": true}"), "{asked}");
    // ... emulated needs no asking; a proven model writes no mark
    assert!(run::set_in_text(&text, &machine.chips, &mcus, None, EMULATED, false, false, "").is_ok());
    assert!(!run::set_in_text(&text, &machine.chips, &mcus, None, SIMULATED, true, false, "").unwrap().0.contains("unproven"));
    // at a start, a hand-written "simulated" on such a model without the mark is refused with its line
    let mut m = printer("unproven", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, None, &|_| {}).unwrap();
    m.meta["model"] = json!("ender3-v4");
    let e = checked(&m, &m.dir.join("cfg-now")).unwrap_err().to_string();
    assert!(
        e.contains(&format!("hardware.json:{}  boards.main.chips.mcu.run: simulated chips have not", line_of(&file(&m), "\"main\": {")))
            && e.contains("simulated chips have not been seen through a print on the")
            && e.contains("\"unproven\": true"),
        "{e}"
    );
    std::fs::write(m.dir.join(crate::hw::FILE), jsonc::set(&file(&m), "boards.main.chips.mcu.unproven", &json!(true)).unwrap()).unwrap();
    assert!(checked(&m, &m.dir.join("cfg-now")).is_ok());
    assert!(show(&m).unwrap().iter().any(|l| l.contains("run=simulated (unproven on this model, asked for)")));
    // a chip that cannot be simulated at all (no model of its family): refused whoever asks, and it can always be set emulated
    let other = json!([{"name": "mcu", "family": "gd32h737", "serial": "/dev/ttyS1", "firmware": "a.bin"}]);
    assert!(run::set_in_text(&text, &machine.chips, &other, None, SIMULATED, true, true, "")
        .unwrap_err()
        .to_string()
        .contains("no simulated model"));
    assert!(run::set_in_text(&text, &machine.chips, &other, Some("mcu"), EMULATED, true, false, "").is_ok());
    assert!(run::set_in_text(&text, &machine.chips, &mcus, Some("nozzle_mcu"), EMULATED, true, false, "")
        .unwrap_err()
        .to_string()
        .contains("this printer's chips are mcu"));
}

/// The Ender-5 Max and the K3 came off the list of proven models (`simchips::taken_off`): a printer made before, its
/// file saying "simulated" without any mark, starts as it is; by hand simulated is chosen without `--unproven`, with
/// the reason said and no mark. (What a new one starts with: `simchips::default_kind()`.)
#[test]
fn printers_of_a_model_taken_off_the_list_go_on_as_they_are() {
    for model in ["ender5-max", "k3"] {
        let mut m = printer(&format!("taken-off-{model}"), "ender3-v3-ke", json!({}));
        adopt::at_create(&mut m, None, &|_| {}).unwrap();
        assert!(run::chips(&m.dir).unwrap().iter().all(|c| c.run == SIMULATED) && !file(&m).contains("unproven"));
        let before = file(&m);
        m.meta["model"] = json!(model);
        assert!(checked(&m, &m.dir.join("cfg-now")).is_ok(), "{model}: a printer made while it was on the list must start");
        assert_eq!(file(&m), before, "nothing of its file is changed");
        let note = crate::simchips::taken_off_note(&m.model()).unwrap();
        // (the window: the reason beside the choice, as "not recommended", not as never seen to print)
        let w = crate::simchips::window(&m);
        assert!(w[0]["can_simulate"] == true && w[0]["not_recommended"] == true, "{w}");
        assert!(w[0]["unproven"].as_str().is_some_and(|u| u.starts_with(&note)), "{w}");
        let lines = run::set(&m, None, EMULATED, false, None).unwrap();
        assert!(!lines.contains(&note), "{lines:?}");
        let lines = run::set(&m, None, SIMULATED, false, None).unwrap();
        assert!(lines.contains(&note) && !file(&m).contains("unproven"), "{lines:?}");
        m.set_settings(&json!({"chips": "emulated"})).unwrap();
        m.set_settings(&json!({"chips": "simulated"})).unwrap();
        assert!(run::chips(&m.dir).unwrap().iter().all(|c| c.run == SIMULATED) && checked(&m, &m.dir.join("cfg-now")).is_ok());
    }
}

#[test]
fn a_file_titled_by_its_configuration_s_path_takes_the_model_s_name_once() {
    let mut m = printer("retitle", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, None, &|_| {}).unwrap();
    assert!(file(&m).contains("\"title\": \"Ender-3 V3 KE\""), "{}", file(&m));
    // as an earlier version made it
    let old = file(&m).replacen("\"title\": \"Ender-3 V3 KE\"", "\"title\": \"Creality printer, from cfg-now/printer.cfg\"", 1);
    run::save(&m.dir, &old).unwrap();
    let said = adopt::retitle_at_start(&m.dir, &m.model()).unwrap();
    assert_eq!(said, "hardware.json: the title \"Creality printer, from cfg-now/printer.cfg\" is now \"Ender-3 V3 KE\", the model's name, as new printers have it (change it freely in the file)");
    assert_eq!(file(&m), old.replacen("Creality printer, from cfg-now/printer.cfg", "Ender-3 V3 KE", 1));
    assert!(adopt::retitle_at_start(&m.dir, &m.model()).is_none());
    // a title of the printer's own stays
    run::save(&m.dir, &old.replacen("Creality printer, from cfg-now/printer.cfg", "My KE", 1)).unwrap();
    assert!(adopt::retitle_at_start(&m.dir, &m.model()).is_none());
    assert!(file(&m).contains("\"title\": \"My KE\""));
}

#[test]
fn hw_id_and_status_say_the_template_the_boards_the_chips_and_the_lock() {
    let mut m = printer("show", "ender3-v3-ke", json!({}));
    adopt::at_create(&mut m, None, &|_| {}).unwrap();
    let lines = show(&m).unwrap();
    assert_eq!(lines[0], "Ender-3 V3 KE - runs from its hardware.json (format 3); template creality/ender3-v3-ke (rev 2), unchanged");
    // (the second line is the config check's, phase 3: this folder's printer.cfg has four sections)
    assert!(lines[1].starts_with("config check: "), "{}", lines[1]);
    assert_eq!(lines[2], "  board host = creality/nebula-pad (rev 2)   the printer's own computer: always emulated");
    assert_eq!(lines[3], "  board main = creality/ke-mainboard (rev 1)");
    assert_eq!(lines[4], format!("    chip mcu = gd32f303 on /dev/ttyS1 run=simulated firmware={KE_FIRMWARE}"));
    assert!(
        lines[5].starts_with("  stepper_x = motor/stepper on main.X_MOTOR (driver/tmc2208 drv_x) drives=x sense=-1")
            && lines[5].ends_with("[step PC2, dir PB9, uart PB12]"),
        "{}",
        lines[5]
    );
    assert!(
        lines
            .iter()
            .any(|l| l.starts_with("lock (hardware.lock.json): printers/creality/ender3-v3-ke rev 2, boards/creality/nebula-pad rev 2, ")),
        "{lines:?}"
    );
    // a part moved to a raw pin by hand: shown with its pin, and counted as a change from the template
    std::fs::write(m.dir.join(crate::hw::FILE), file(&m).replace("\"on\": \"main.FILAMENT\"", "\"on\": \"main.mcu.PA7\"")).unwrap();
    let lines = show(&m).unwrap();
    assert!(lines[0].ends_with("template creality/ender3-v3-ke (rev 2), 1 change(s): parts.filament_sensor"), "{}", lines[0]);
    assert!(
        lines.iter().any(|l| l.starts_with("  filament_sensor = filament/switch on main.mcu.PA7") && l.ends_with("[signal PA7]")),
        "{lines:?}"
    );
    let s = status(&m).unwrap();
    assert_eq!(
        (s["format"].as_u64(), s["template"].as_str(), s["template_rev"].as_u64()),
        (Some(3), Some("creality/ender3-v3-ke"), Some(2))
    );
    assert_eq!(s["chips"], json!([{"name": "mcu", "board": "main", "family": "gd32f303", "serial": "/dev/ttyS1", "run": "simulated"}]));
    assert_eq!(s["changes"], json!(["parts.filament_sensor"]));
    // (phase 4: with the board's plain name, for a hardware page)
    assert_eq!(s["boards"]["main"], json!({"is": "creality/ke-mainboard", "rev": 1, "name": "Ender-3 V3 KE mainboard (CR4NS200320C13)"}));
    assert_eq!(s["lock"]["boards/creality/ke-mainboard"], 1);
    assert!(s["parts"]
        .as_array()
        .unwrap()
        .iter()
        .any(|p| p["id"] == "filament_sensor" && p["on"] == "main.mcu.PA7" && p["pins"] == json!(["signal PA7"])));
    // a printer that follows its printer.cfg has no such entry
    assert!(status(&printer("show-legacy", "ender3-v3-ke", json!({}))).is_none());
}

/// A printer's files as an earlier version's `hw ID unadopt` (removed since) left them: its hardware file and lock kept
/// beside (KEPT, KEPT_LOCK), its format 1 file and the printer.json it had back in their places, its chips' settings as
/// they were when it moved, and the move back in its record.
fn as_an_earlier_unadopt_left_it(m: &mut Printer) {
    std::fs::rename(m.dir.join(crate::hw::FILE), m.dir.join(KEPT)).unwrap();
    std::fs::rename(m.dir.join(LOCK), m.dir.join(KEPT_LOCK)).unwrap();
    let _ = std::fs::rename(m.dir.join(BEFORE), m.dir.join(crate::hw::FILE));
    std::fs::rename(m.dir.join(LEGACY_JSON), m.dir.join("printer.json")).unwrap();
    let was = moves_of(m).last().and_then(|e| e["settings"].as_object().cloned()).unwrap_or_default();
    m.meta["settings"].as_object_mut().unwrap().extend(was);
    m.save().unwrap();
    adopt::record(&m.dir, json!({"stamp": adopt::ms_now(), "moved": "back", "how": "by hand"})).unwrap();
}

/// Every file of a folder: its path, when it was written, what is in it.
fn folder(dir: &std::path::Path) -> Vec<(String, std::time::SystemTime, Vec<u8>)> {
    let mut out = Vec::new();
    let mut todo = vec![dir.to_path_buf()];
    while let Some(d) = todo.pop() {
        for e in std::fs::read_dir(&d).unwrap().flatten() {
            let p = e.path();
            if p.is_dir() {
                out.push((format!("{}/", p.strip_prefix(dir).unwrap().display()), std::time::UNIX_EPOCH, Vec::new()));
                todo.push(p);
            } else {
                out.push((
                    p.strip_prefix(dir).unwrap().display().to_string(),
                    e.metadata().unwrap().modified().unwrap(),
                    std::fs::read(&p).unwrap(),
                ));
            }
        }
    }
    out.sort();
    out
}

/// `hw ID adopt --dry-run` only looks: no file of the printer's folder is written, made or removed (its storage
/// is written by the same calls a start makes, which the dry run does not make), and what it made beside is gone.
#[test]
fn a_dry_run_writes_nothing_of_the_printer_s() {
    let mut m = printer("dry", "ender3-v3-ke", json!({"hardware": "stock", "fast_heat": "off"}));
    // a printer never started, with its firmware's configuration: a start would write cfg-now, cfg-hw (hardware=stock),
    // printer.json and its first machine file
    std::fs::create_dir_all(m.dir.join("cfg")).unwrap();
    // (its chip's firmware says what chip it is for: a Klipper dictionary, as the real files carry one)
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    std::io::Write::write_all(&mut z, br#"{"config": {"MCU": "gd32f303xe"}}"#).unwrap();
    std::fs::write(m.dir.join("fw").join(KE_FIRMWARE), z.finish().unwrap()).unwrap();
    std::fs::write(m.dir.join("cfg").join("printer.cfg"), "[mcu]\nserial: /dev/ttyS1\n[printer]\nkinematics: cartesian\n[stepper_x]\nstep_pin: PC2\ndir_pin: PB9\nmicrosteps: 16\nrotation_distance: 40\n\
                                                           [stepper_y]\nstep_pin: PB8\ndir_pin: PB7\nmicrosteps: 16\nrotation_distance: 40\n[stepper_z]\nstep_pin: PB6\ndir_pin: PB5\nmicrosteps: 16\nrotation_distance: 8\n\
                                                           [extruder]\nstep_pin: PB4\ndir_pin: PB3\nmicrosteps: 16\nrotation_distance: 7.53\nheater_pin: PA1\nsensor_pin: PC5\n[heater_bed]\nheater_pin: PB2\nsensor_pin: PC4\n").unwrap();
    let temp = |()| {
        std::fs::read_dir(std::env::temp_dir())
            .unwrap()
            .flatten()
            .filter(|e| e.file_name().to_string_lossy().starts_with(&format!("scribbler-dry-{}-", std::process::id())))
            .count()
    };
    let before = folder(&m.dir);
    let done = adopt::adopt(&mut m, true).unwrap();
    assert!(!done.switched && !adopted(&m.dir), "{:?}", done.lines);
    assert!(done.lines[0].ends_with("nothing of the printer was written)"), "{:?}", done.lines);
    // (the comparison was made with the description of the configuration as it is now, not with the printer.json there was)
    // and its own configuration, which is not the KE template's machine, drafts to the same machine
    assert!(done.identical && done.drafted, "{:?}", done.lines);
    assert!(
        done.lines
            .iter()
            .any(|l| l.starts_with("the hardware file drafted from its printer.cfg gives this printer's printer.json byte for byte")),
        "{:?}",
        done.lines
    );
    let after = folder(&m.dir);
    assert!(
        after == before,
        "the dry run changed the printer's folder: {:?}",
        after
            .iter()
            .filter(|f| !before.contains(f))
            .map(|f| &f.0)
            .chain(before.iter().filter(|f| !after.contains(f)).map(|f| &f.0))
            .collect::<Vec<_>>()
    );
    assert_eq!(temp(()), 0, "what the dry run made beside the printer is removed");
    // the description it compared with is the one a start writes
    let dir = std::env::temp_dir().join(format!("scribbler-dry-test-{}", std::process::id()));
    let looked = m.description_now(&dir).unwrap();
    assert!(dir.join("cfg-now/printer.cfg").is_file() && dir.join("cfg-hw/printer.cfg").is_file() && folder(&m.dir) == before);
    let _ = std::fs::remove_dir_all(&dir);
    // without a hardware file a printer is not described from its printer.cfg any more: the error says what to do
    let refused = m.prepare().unwrap_err().to_string();
    assert!(refused.contains("has no hardware file") && refused.contains("adopt") && refused.contains("hw import"), "{refused}");
    m.prepare_new().unwrap();
    assert_eq!(std::fs::read(m.dir.join("printer.json")).unwrap(), looked);
    assert!(m.dir.join("cfg-hw/printer.cfg").is_file() && folder(&m.dir) != before);
}

/// adopt -> an earlier version's unadopt -> adopt on a real configuration, each step compared with what a start
/// writes: needs a KE's stock configuration folder, which is the maker's and not in the
/// repository, and its chip's firmware file (cfg.rs reads the chip's kind out of it).
/// SCRIBBLER_NETLIST_KE names a KE printer's folder (its cfg/ and fw/ are copied; nothing is
/// written there); `cargo test -- --ignored adopt_unadopt`.
#[test]
#[ignore]
fn adopt_unadopt_adopt_on_a_real_configuration() {
    let Some(ke) = std::env::var_os("SCRIBBLER_NETLIST_KE").map(std::path::PathBuf::from) else {
        eprintln!("SCRIBBLER_NETLIST_KE is not set: nothing to adopt");
        return;
    };
    let mut m = printer("real", "ender3-v3-ke", json!({"chips": "simulated"}));
    std::fs::create_dir_all(m.dir.join("cfg")).unwrap();
    std::fs::remove_file(m.dir.join("fw").join(KE_FIRMWARE)).unwrap();
    for (folder, kind) in [("cfg", "cfg"), ("fw", "bin")] {
        for f in std::fs::read_dir(ke.join(folder)).unwrap().flatten().filter(|f| f.path().extension().is_some_and(|e| e == kind)) {
            std::fs::copy(f.path(), m.dir.join(folder).join(f.file_name())).unwrap();
        }
    }
    let json = |m: &Printer| std::fs::read(m.dir.join("printer.json")).unwrap();
    // the old way, as a start writes it; then a setting changed since that "start" (phase 1 refused such a printer)
    m.meta["started"] = json!(1.0);
    m.prepare_new().unwrap();
    let with_fast_heat = json(&m);
    m.set_settings(&json!({"fast_heat": "off"})).unwrap();
    let done = adopt::adopt(&mut m, true).unwrap();
    assert!(done.identical && !done.switched && !adopted(&m.dir), "{:?}", done.lines);
    // (the dry run compared with a description made anew, beside the printer: the printer's own file is as it was)
    assert_eq!(json(&m), with_fast_heat);
    m.prepare_new().unwrap();
    let legacy = json(&m);
    assert_ne!(legacy, with_fast_heat);
    // adopt: byte for byte; the chips go on as they ran, and machine.json says nothing of them any more
    let done = adopt::adopt(&mut m, false).unwrap();
    assert!(done.identical && done.switched && adopted(&m.dir), "{:?}", done.lines);
    assert_eq!(run_of(&m), SIMULATED);
    assert!(stored_settings(&m)["chips"].is_null());
    std::fs::remove_file(m.dir.join("printer.json")).unwrap();
    m.prepare_new().unwrap();
    assert_eq!(json(&m), legacy);
    // a comment by hand, and the chip set emulated in the file
    std::fs::write(m.dir.join(crate::hw::FILE), file(&m).replace("\"stepper_x\"", "// mine\n    \"stepper_x\"")).unwrap();
    m.set_settings(&json!({"chip.mcu": "emulated"})).unwrap();
    let mine = file(&m);
    // as an earlier version's `unadopt` left it: the old way again, byte for byte
    as_an_earlier_unadopt_left_it(&mut m);
    assert!(!adopted(&m.dir));
    assert_eq!(json(&m), legacy);
    assert_eq!(std::fs::read_to_string(m.dir.join(KEPT)).unwrap(), mine);
    m.set_settings(&json!({"chips": "simulated"})).unwrap();
    std::fs::remove_file(m.dir.join("printer.json")).unwrap();
    m.prepare_new().unwrap();
    assert_eq!(json(&m), legacy);
    // adopt again: the kept file is taken up, with the comment; the chips as the settings have them now
    let done = adopt::adopt(&mut m, false).unwrap();
    assert!(done.identical && done.switched, "{:?}", done.lines);
    assert_eq!(file(&m), mine.replace("\"run\": \"emulated\"", "\"run\": \"simulated\""));
    assert!(!m.dir.join(KEPT).exists() && stored_settings(&m)["chips"].is_null());
    m.prepare_new().unwrap();
    assert_eq!(json(&m), legacy);
}

// ---- phase 5: the K1C, the second template

const K1C: &str = "creality/k1c";

/// A folder as a K1C's fw/: the K1 family's chip firmware by name, every build of the 1.3.3.5 package
/// (the newest GigaDevice build of each chip is taken; contents are not read).
fn k1_fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-k1-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in [
        "bed0_100_G21-bed0_004_000.bin",
        "bed0_110_G21-bed0_004_000.bin",
        "mcu0_110_G32-mcu0_004_000.bin",
        "mcu0_120_G32-mcu0_004_000.bin",
        "noz0_110_G30-noz0_002_000.bin",
        "noz0_110_S06-noz0_000_000.bin",
        "noz0_120_G30-noz0_003_000.bin",
    ] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

/// The K1C's stock configuration, as far as the bridge reads one: the microsteps the firmware sets.
fn k1c_cfg() -> crate::cfg::Config {
    crate::cfg::parse(
        "[stepper_x]\nmicrosteps: 32\n[stepper_y]\nmicrosteps: 32\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n",
        std::path::Path::new("."),
    )
}

fn k1c_text(title: &str) -> String {
    let t = library::get("printers", K1C).expect("the K1C's template");
    adopt::text_of(&adopt::machine_from(K1C, t, Some(title)), &["a comment line".to_string()])
}

#[test]
fn the_k1c_template_gives_cfg_rs_s_description_byte_for_byte() {
    let out = lowered_with(&k1c_text("Creality printer, from K1C_CR4CU220812S12/printer.cfg"), Some(&k1c_cfg()), &k1_fw());
    let made = serde_json::to_string_pretty(&out.description).unwrap();
    assert_eq!(made, data("hw", "desc-k1c.json").trim_end());
    // ... and a stock K1C's whole printer.json (the golden printer k1c-stock's, with its guesses in cfg.rs's order)
    let out = lowered_with(&k1c_text("Creality printer, from cfg-now/printer.cfg"), Some(&k1c_cfg()), &k1_fw());
    assert_eq!(printer_json(&out, false), data("hw", "full-k1c-stock.json").trim_end());
    assert_eq!(
        out.guesses,
        [
            "where the frame stops stepper_x: [-5.5, 229.2]",
            "where the frame stops stepper_y: [-0.7, 227.5]",
            "heaters: 60 W hotend, 300 W bed",
            "4 gauges under the bed, at its corners in the order given; how stiff the bed is",
            "speed signal 1:PB4 belongs to the fan switched by 1:PB5",
            "speed signal 0:PC6 belongs to the fan switched by 0:PB2"
        ]
    );
    // what today's runtime does not carry: the three fans without a speed signal
    assert_eq!(out.report.len(), 3, "{:?}", out.report);
    // the firmware's microsteps for all four drivers (each a TMC2209 on a UART)
    assert_eq!(out.from_firmware.len(), 4, "{:?}", out.from_firmware);
    assert!(
        out.from_firmware[0].starts_with("stepper_x: microsteps 32, from printer.cfg's [stepper_x] microsteps"),
        "{}",
        out.from_firmware[0]
    );
}

#[test]
fn an_accelerometer_s_own_resonance_profile_is_checked_and_described() {
    let text = k1c_text("K1C");
    assert!(text.contains("\"axes_map\": \"x,-z,y\""));
    let with = |set: &str| text.replace("\"axes_map\": \"x,-z,y\"", &format!("\"axes_map\": \"x,-z,y\", \"resonance\": {set}"));
    // none: the description as before
    assert!(lowered_with(&text, Some(&k1c_cfg()), &k1_fw()).description["accel"].get("resonance").is_none());
    // a profile: checked (drive and sense to three numbers, the damping's default) and passed on
    let out = lowered_with(
        &with(
            r#"{"modes": [{"hz": 48, "drive": [1, 0], "sense": [1, 0.2]}, {"hz": 120, "damping": 0.05, "drive": [1, 0], "sense": [0.3, 0.2], "base": "head"}], "sources": ["a test"]}"#,
        ),
        Some(&k1c_cfg()),
        &k1_fw(),
    );
    let r = &out.description["accel"]["resonance"];
    assert_eq!(
        (&r["modes"][0]["drive"], &r["modes"][0]["damping"], &r["modes"][1]["base"]),
        (&json!([1.0, 0.0, 0.0]), &json!(0.07), &json!("head"))
    );
    // a wrong one is refused by its path
    let defs = Defs::library();
    let (m, _) = read_text(&with(r#"{"modes": [{"hz": 0, "drive": [1, 0], "sense": [1, 0]}]}"#), &defs).unwrap();
    let r = bridge::lower(&m, &defs, Some(&k1_fw()), Some(&k1c_cfg())).err().unwrap_or_default();
    assert!(r.iter().any(|e| e.starts_with("parts.") && e.contains("resonance")), "{r:?}");
}

#[test]
fn the_k1c_s_parts_drive_the_description() {
    let text = k1c_text("K1C");
    let base = lowered_with(&text, Some(&k1c_cfg()), &k1_fw()).description;
    let with = |from: &str, to: &str| {
        assert!(text.contains(from), "{from}");
        lowered_with(&text.replace(from, to), Some(&k1c_cfg()), &k1_fw())
    };
    let line = |id: &str| text.lines().find(|l| l.trim_start().starts_with(&format!("\"{id}\":"))).unwrap().to_string();
    let off = |id: &str| with(&line(id), &line(id).replacen('{', "{\"enabled\": false, ", 1));
    // the chamber's thermistor disabled: no "chamber"; mounted elsewhere: it feels the room
    assert!(off("chamber_temp").description.get("chamber").is_none());
    let d = with("\"mount\": {\"body\": \"chamber\"}, ", "").description;
    assert_eq!((d.get("chamber"), &d["thermistors"]), (None, &json!([{"mcu": 0, "channel": 15, "name": "chamber_temp"}])));
    // a fan with a speed signal disabled: one "fans" entry less, and its guess
    let o = off("board_fan");
    assert_eq!(o.description["fans"], json!([{"drive0": "1:PB5", "drive1": null, "tach": "1:PB4", "drive_low": false}]));
    assert!(!o.guesses.iter().any(|g| g.contains("0:PC6")), "{:?}", o.guesses);
    // one gauge disabled: three, the others where they were
    let o = off("gauge_front_right");
    assert_eq!(o.description["gauges"].as_array().map(Vec::len), Some(3));
    assert_eq!(o.description["gauges"][1], base["gauges"][2]);
    assert!(o.guesses.contains(&"3 gauges under the bed, at its corners in the order given; how stiff the bed is".to_string()));
    // the accelerometer: gone when disabled, turned when its axes_map says so, refused when that is not one
    assert!(off("accel").description.get("accel").is_none());
    assert_eq!(with("\"axes_map\": \"x,-z,y\"", "\"axes_map\": \"-y,x,z\"").description["accel"]["map"], json!([2, -1, 3]));
    let (m, _) = read_text(&text.replace("\"axes_map\": \"x,-z,y\"", "\"axes_map\": \"x,x,y\""), &Defs::library()).unwrap();
    let r = bridge::lower(&m, &Defs::library(), None, None).unwrap_err();
    assert!(r[0].starts_with("parts.accel.set.axes_map: \"x,x,y\" is not three of x, y, z"), "{r:?}");
    // a joint without hard stops: its axis is not homed against the frame (and the firmware's sensorless homing never ends: the lint says so)
    let d = with("\"range\": [-5.5, 229.2], \"hard_stops\": true", "\"range\": [-5.5, 229.2]").description;
    assert_eq!((&d["travel"], &d["sensorless"]), (&json!([[0, 0], [-0.7, 227.5]]), &json!(true)));
    // the frame further out: the travel follows
    assert_eq!(with("\"range\": [-0.7, 227.5]", "\"range\": [-2, 227.5]").description["travel"][1], json!([-2.0, 227.5]));
    // the line between the mainboard and the bed board taken out: no "wire"
    assert!(with(", {\"join\": [\"main.PROBE_SYNC\", \"bed.PROBE_SYNC\"]}", "").description.get("wire").is_none());
    // the bed board disabled: its chip, its gauges and the line go; the others keep their numbers
    let d =
        with("\"bed\": {\"is\": \"creality/k1-bed-board\"", "\"bed\": {\"enabled\": false, \"is\": \"creality/k1-bed-board\"").description;
    assert_eq!(
        (d["mcus"].as_array().map(Vec::len), &d["gauges"], d.get("wire"), &d["hotend"]["pin"]),
        (Some(2), &json!([]), None, &json!("1:PB7"))
    );
    // the tool head's board disabled: the bed's chip becomes the second, and the line's far end with it
    let d =
        with("\"nozzle\": {\"is\": \"creality/k1-nozzle-board\"", "\"nozzle\": {\"enabled\": false, \"is\": \"creality/k1-nozzle-board\"")
            .description;
    assert_eq!(
        (&d["wire"], &d["gauges"][0]["clock"], d.get("accel"), d.get("hotend")),
        (&json!({"0": "0:PC10", "1": "1:PB1"}), &json!("1:PA5"), None, None)
    );
}

// ---- the rest of the K1 family on the K1C's boards: the K1, the K1 SE, the K1 Max

pub(super) fn template_text(id: &str, title: &str) -> String {
    let t = library::get("printers", id).unwrap_or_else(|| panic!("the template {id}"));
    adopt::text_of(&adopt::machine_from(id, t, Some(title)), &["a comment line".to_string()])
}

#[test]
fn the_k1_k1_se_and_k1_max_templates_give_cfg_rs_s_descriptions_byte_for_byte() {
    // (the family's firmware sets the K1C's microsteps on all of them: 32 for the belts, 16 for Z and the extruder)
    for (id, title, fixture, left_out) in [
        ("creality/k1", "Creality printer, from K1_CR4CU220812S12/printer.cfg", "desc-k1.json", 3),
        ("creality/k1-se", "Creality printer, from cfg/printer.cfg", "desc-k1se.json", 1),
        ("creality/k1-max", "Creality printer, from K1_MAX_CR4CU220812S12/printer.cfg", "desc-k1max.json", 3),
    ] {
        let out = lowered_with(&template_text(id, title), Some(&k1c_cfg()), &k1_fw());
        assert_eq!(serde_json::to_string_pretty(&out.description).unwrap(), data("hw", fixture).trim_end(), "{id}");
        // the fans without a speed signal are said, not carried; the four drivers' microsteps are the firmware's
        assert_eq!((out.report.len(), out.from_firmware.len()), (left_out, 4), "{id}: {:?}", out.report);
    }
    // what makes each of them another machine than the K1C
    let d = |id: &str| lowered_with(&template_text(id, "t"), Some(&k1c_cfg()), &k1_fw());
    let (k1, se, max) = (d("creality/k1"), d("creality/k1-se"), d("creality/k1-max"));
    assert_eq!(k1.description["axes"][0]["steps_per_mm"], json!(200.0 * 32.0 / 72.0));
    assert_eq!(k1.guesses[1], "where the frame stops stepper_y: [-0.7, 226.5]");
    assert_eq!((se.description.get("chamber"), se.description["fans"].as_array().map(Vec::len)), (None, Some(2)));
    assert_eq!(
        (
            &max.description["bed"]["pin"],
            &max.description["gauges"][0]["clock"],
            &max.description["gauges"][3]["x"],
            &max.description["height"]
        ),
        (&json!("0:PC8"), &json!("2:PA7"), &json!(285.0), &json!(305.0))
    );
    assert_eq!(max.guesses[..2], ["where the frame stops stepper_x: [-2.5, 306.7]", "where the frame stops stepper_y: [-2.2, 306.5]"]);
}

// ---- the CR-10 SE: a Nebula Pad with two chip boards, the nozzle's gauge on an analogue input

const CR10SE: &str = "creality/cr10-se";

/// A folder as a CR-10 SE's fw/: its two chips' firmware by name (contents are not read).
fn cr10se_fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-cr10se-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["mcu0_001_G32-mcu0_005_000.bin", "noz0_001_G30-noz0_005_000.bin"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

/// The CR-10 SE's stock configuration, as far as the bridge reads one: the microsteps the firmware sets.
fn cr10se_cfg() -> crate::cfg::Config {
    crate::cfg::parse(
        "[stepper_x]\nmicrosteps: 32\n[stepper_y]\nmicrosteps: 32\n[stepper_z]\nmicrosteps: 32\n[extruder]\nmicrosteps: 16\n",
        std::path::Path::new("."),
    )
}

#[test]
fn the_cr10_se_template_gives_cfg_rs_s_description_byte_for_byte() {
    let out = lowered_with(&template_text(CR10SE, "Creality printer, from F003/printer.cfg"), Some(&cr10se_cfg()), &cr10se_fw());
    assert_eq!(serde_json::to_string_pretty(&out.description).unwrap(), data("hw", "desc-cr10se.json").trim_end());
    // its guesses as cfg.rs says them, in its order (a real CR-10 SE's printer.json has exactly these)
    assert_eq!(
        out.guesses,
        [
            "where the frame stops stepper_x: [-10.7, 243.5]",
            "where the frame stops stepper_y: [-5.7, 225.5]",
            "heaters: 60 W hotend, 300 W bed",
            "the sensor on an analogue input: half scale (2048) at rest, rising 20000 of 4095 per mm pressed"
        ]
    );
    // the three fans (none with a speed signal) are said, not carried; four TMC2209s get the firmware's microsteps
    assert_eq!((out.report.len(), out.from_firmware.len()), (3, 4), "{:?}", out.report);
    assert_eq!(adopt::template_for("cr10-se").map(|(id, _)| id).as_deref(), Some(CR10SE));
}

#[test]
fn the_cr10_se_s_parts_drive_the_description() {
    let text = template_text(CR10SE, "CR-10 SE");
    let with = |from: &str, to: &str| {
        assert!(text.contains(from), "{from}");
        lowered_with(&text.replace(from, to), Some(&cr10se_cfg()), &cr10se_fw())
    };
    // the gauge: on another analogue input its channel follows; stiffer, the figure and its guess follow; on a pin without one it is refused
    let d = with("\"on\": \"nozzle.STRAIN\"", "\"on\": {\"signal\": \"nozzle.nozzle.PA1\"}").description;
    assert_eq!(d["gauges"], json!([{"adc_mcu": 1, "adc_channel": 1, "x": 0.0, "y": 0.0}]));
    let o = with("\"counts_per_mm\": 20000", "\"counts_per_mm\": 30000");
    assert_eq!(o.description["gauge_per_mm"], json!(30000));
    assert!(
        o.guesses.contains(&"the sensor on an analogue input: half scale (2048) at rest, rising 30000 of 4095 per mm pressed".to_string()),
        "{:?}",
        o.guesses
    );
    let e = read_text(&text.replace("\"on\": \"nozzle.STRAIN\"", "\"on\": {\"signal\": \"nozzle.nozzle.PB12\"}"), &Defs::library())
        .unwrap_err()
        .to_string();
    assert!(e.contains("nozzle.nozzle.PB12 has no analogue input"), "{e}");
    // the tool head's board disabled: the mainboard's chip alone - no hot end, probe, gauge, accelerometer or line
    let d =
        with("\"nozzle\": {\"is\": \"creality/cr10se-toolhead\"", "\"nozzle\": {\"enabled\": false, \"is\": \"creality/cr10se-toolhead\"")
            .description;
    assert_eq!(
        (d["mcus"].as_array().map(Vec::len), d.get("hotend"), d.get("touch"), &d["gauges"], d.get("accel"), d.get("wire")),
        (Some(1), None, None, &json!([]), None, None)
    );
    assert_eq!(d["bed"]["pin"], json!("0:PB2"));
}

// ---- what a value does: a heater's power reaches the machine; a value nothing uses is said to be so

#[test]
fn a_heater_s_power_is_carried_and_an_unused_value_is_named() {
    let text = ke_text("KE");
    // as the template has it (the runtime's own 60 W and 300 W): nothing said, the description byte for byte cfg.rs's
    let base = lowered(&text, Some(&stock_cfg())).description;
    assert!(base["hotend"].get("watts").is_none() && base["bed"].get("watts").is_none());
    // another power: in the heater's entry
    assert!(text.contains("\"set\": {\"watts\": 60}") && text.contains("\"set\": {\"watts\": 300}"));
    let d = lowered(
        &text
            .replace("\"set\": {\"watts\": 60}", "\"set\": {\"watts\": 40}")
            .replace("\"set\": {\"watts\": 300}", "\"set\": {\"watts\": 450}"),
        Some(&stock_cfg()),
    )
    .description;
    assert_eq!((&d["hotend"]["watts"], &d["bed"]["watts"]), (&json!(40.0), &json!(450.0)));
    assert_eq!(d["hotend"]["pin"], base["hotend"]["pin"]);
    // every parameter of the KE's parts is used ...
    let (m, _) = read_text(&text, &Defs::library()).unwrap();
    assert!(
        m.parts.iter().all(|p| bridge::not_used(&m, p).is_empty()),
        "{:?}",
        m.parts.iter().map(|p| bridge::not_used(&m, p)).collect::<Vec<_>>()
    );
    // ... and of the K1C's all but the stiffness of its second to fourth gauge: the runtime has one figure, the first gauge's
    let (m, _) = read_text(&k1c_text("K1C"), &Defs::library()).unwrap();
    let unused: Vec<(String, String)> =
        m.parts.iter().flat_map(|p| bridge::not_used(&m, p).into_iter().map(|(k, _)| (p.id.clone(), k))).collect();
    assert_eq!(unused, ["gauge_front_right", "gauge_back_left", "gauge_back_right"].map(|g| (g.to_string(), "counts_per_mm".to_string())));
}

#[test]
fn a_part_has_a_plain_name_its_own_or_made_from_what_it_does() {
    let (m, _) = read_text(&k1c_text("K1C"), &Defs::library()).unwrap();
    let name = |id: &str| m.part(id).map(|p| plain_name(&p.id, &p.rule, &p.raw)).unwrap();
    assert_eq!(
        [
            name("stepper_x"),
            name("extruder"),
            name("hotend"),
            name("hotend_temp"),
            name("bed_temp"),
            name("chamber_temp"),
            name("gauge_front_left"),
            name("model_fan")
        ],
        [
            "X motor",
            "Extruder motor",
            "Hot end heater",
            "Hot end thermistor",
            "Bed thermistor",
            "Chamber thermistor",
            "Gauge front left",
            "Model fan"
        ]
    );
    let (m, issues) =
        read_text(&k1c_text("K1C").replace("\"model_fan\": {", "\"model_fan\": {\"label\": \"Part cooling fan\", "), &Defs::library())
            .unwrap();
    assert!(issues.is_empty());
    assert_eq!(m.part("model_fan").map(|p| plain_name(&p.id, &p.rule, &p.raw)).as_deref(), Some("Part cooling fan"));
    assert_eq!(plain_name("x_stop", "endstop", &json!({"at": {"joint": "x", "pos": -12}})), "X end switch");
}

// ---- the Creator 5 family: four chips, motors the mainboard's chip drives itself, four tool heads in holders

const C5PRO: &str = "flashforge/creator5-pro";
const C5: &str = "flashforge/creator5";

/// A folder as a Creator 5's fw/: its four chips' firmware by the names the boards give (contents are not read).
fn c5_fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-c5-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["eBoard.hex", "mainBoardGD.hex", "heaterBoard.hex", "levelBoard.hex"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

/// OpenCreator's configuration for the Creator 5, as far as the bridge reads one: the microsteps the firmware sets
/// and the current it runs each of the mainboard chip's motors at (a comment behind the value, as that file has it).
fn c5_cfg() -> crate::cfg::Config {
    crate::cfg::parse("[stepper_x]\nmicrosteps: 16\n[stepper_y]\nmicrosteps: 16\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n\
                       [mclib stepper_x]\nrun_current: 1.8    # 1.5max\n[mclib stepper_y]\nrun_current: 1.8   # 2max\n[mclib stepper_z]\nrun_current: 1.3  # 1.5max\n", std::path::Path::new("."))
}

#[test]
fn the_creator_5_templates_give_cfg_rs_s_printer_json_byte_for_byte() {
    // the Pro: a printer's whole printer.json (the description and its guesses in cfg.rs's order), as a Creator 5 Pro
    // made from an OpenCreator image has it
    let out = lowered_with(&template_text(C5PRO, "Creality printer, from cfg-now/printer.cfg"), Some(&c5_cfg()), &c5_fw());
    assert!(
        printer_json(&out, false) == data("hw", "desc-c5pro.json").trim_end(),
        "the Creator 5 Pro's printer.json differs from desc-c5pro.json"
    );
    // the plain Creator 5: the same machine without the chamber's heater and fans
    let plain = lowered_with(&template_text(C5, "Creality printer, from cfg-now/printer.cfg"), Some(&c5_cfg()), &c5_fw());
    assert!(printer_json(&plain, false) == data("hw", "desc-c5.json").trim_end(), "the Creator 5's printer.json differs from desc-c5.json");
    assert_eq!((plain.description.get("heaters"), plain.guesses.len() + 2), (None, out.guesses.len()));
    // not carried: the fans (none has a speed signal) - four hot-end fans, the model fan, the board's two, the Pro's four
    assert_eq!((out.report.len(), plain.report.len()), (11, 7), "{:?}", out.report);
    // from the firmware: X, Y and Z's microsteps and currents, the first extruder's microsteps
    assert_eq!(out.from_firmware.len(), 7, "{:?}", out.from_firmware);
    assert!(
        out.from_firmware.contains(
            &"stepper_x: run_current 1.8, from printer.cfg's [mclib stepper_y] run_current (set in the driver at run time)".to_string()
        ),
        "{:?}",
        out.from_firmware
    );
    assert_eq!(adopt::template_for("flashforge-creator5-pro").map(|(id, _)| id).as_deref(), Some(C5PRO));
    assert_eq!(adopt::template_for("flashforge-creator5").map(|(id, _)| id).as_deref(), Some(C5));
}

#[test]
fn the_creator_5_s_parts_drive_the_description() {
    let text = template_text(C5PRO, "C5");
    let d = |t: &str| lowered_with(t, Some(&c5_cfg()), &c5_fw()).description;
    let stock = d(&text);
    // four chips in the file's order of boards, each with the firmware file its board names; the mainboard's wiring by name
    assert_eq!(
        stock["mcus"].as_array().unwrap().iter().map(|c| c["name"].as_str().unwrap()).collect::<Vec<_>>(),
        ["eboard", "mcu", "eheaterboard", "levelboard"]
    );
    assert_eq!(
        (&stock["mcus"][1]["firmware"], &stock["mcus"][1]["board"], stock["mcus"][0].get("board")),
        (&json!("mainBoardGD.hex"), &json!("creator5"), None)
    );
    // a chip whose firmware file is not there is refused by its name
    let empty = std::env::temp_dir().join(format!("scribbler-netlist-c5-nofw-{}", std::process::id()));
    std::fs::create_dir_all(&empty).unwrap();
    let (m, _) = read_text(&text, &Defs::library()).unwrap();
    let r = bridge::lower(&m, &Defs::library(), Some(&empty), None).err().unwrap();
    assert!(r[0].starts_with("boards.eboard: chip eboard has no firmware (eBoard.hex) in "), "{r:?}");
    // ... unless a file was given under the chip's own name when the printer was made (your own build for the board)
    std::fs::write(empty.join("eboard.bin"), b"\0").unwrap();
    let r = bridge::lower(&m, &Defs::library(), Some(&empty), None).err().unwrap();
    assert!(!r.iter().any(|l| l.starts_with("boards.eboard:")) && r.iter().any(|l| l.starts_with("boards.main:")), "{r:?}");
    // the motors the chip drives itself: the current is the firmware's, the motor's figures the part's
    let t = text.replace("\"ohm\": 1.7", "\"ohm\": 2.5");
    assert_eq!(
        (&d(&t)["axes"][0]["motor"]["ohm"], &stock["axes"][2]["motor"]["amps"], &stock["axes"][0]["in_chip"]),
        (&json!(2.5), &json!(1.3), &json!(true))
    );
    // without a configuration the current is the driver's default, and said so
    let bare = lowered_with(&text, None, &c5_fw());
    assert_eq!(bare.description["axes"][0]["motor"]["amps"], json!(0.0));
    // an end switch and the frame: the frame is carried, the axis is not homed against it
    assert_eq!(
        (&stock["travel"], &stock["sensorless"], &stock["frame_give"]),
        (&json!([[-2.5, 310.5], [-5.5, 260.5]]), &json!(false), &json!([0.5, 0.7]))
    );
    // the four extruders' drivers answer on the same lines; one motor is the axis
    assert_eq!((stock["drivers"].as_array().unwrap().len(), &stock["axes"][3]["driver"]), (4, &json!(0)));
    // a holder moved, a nozzle's offset changed, a holder's switch disabled: the docks follow
    let t = text
        .replace("\"at\": [298.605, 107.1]", "\"at\": [297.5, 108]")
        .replace("\"nozzle\": [0.25, -0.805, -2.484]", "\"nozzle\": [0.1, 0, -2.5]")
        .replace("\"t3_grabbed\": {", "\"t3_grabbed\": {\"enabled\": false, ");
    let moved = d(&t);
    assert_eq!(
        (
            &moved["docks"]["heads"][1]["x"],
            &moved["docks"]["heads"][2]["offset"],
            &moved["docks"]["heads"][3]["grab_pin"],
            &moved["docks"]["heads"][3]["dock_pin"]
        ),
        (&json!(297.5), &json!([0.1, 0.0, -2.5]), &Value::Null, &json!("2:PC5"))
    );
    // the chamber's heater disabled: no "heaters", and its thermistor (which senses a part that is still named) goes unread
    let t = text.replace("\"chamber_heater\": {", "\"chamber_heater\": {\"enabled\": false, ");
    let (m, _) = read_text(&t, &Defs::library()).unwrap();
    let r = bridge::lower(&m, &Defs::library(), Some(&c5_fw()), Some(&c5_cfg()));
    assert!(r.as_ref().err().is_some_and(|r| r[0].starts_with("parts.chamber_temp: a thermistor that senses \"chamber_heater\"")), "{r:?}");
    let t = t.replace("\"chamber_temp\": {", "\"chamber_temp\": {\"enabled\": false, ");
    assert_eq!(d(&t).get("heaters"), None);
    // the lid's switch on another pin, closed high
    let t = text.replace("\"on\": \"heater.LID\"", "\"on\": \"heater.eheaterboard.PD1\", \"set\": {\"closed\": \"high\"}");
    assert_eq!(d(&t)["doors"]["lid"], json!({"pin": "2:PD1", "closed_low": false}));
    // the probe's place and the accelerometer's map are the parts'
    let t =
        text.replace("\"at\": [-13.015, 0.183, 0]", "\"at\": [-12, 1, 0]").replace("\"axes_map\": \"-x,z,y\"", "\"axes_map\": \"x,y,z\"");
    assert_eq!((&d(&t)["probe_offset"], &d(&t)["accels"][0]["map"]), (&json!([-12.0, 1.0]), &json!([1, 2, 3])));
    // a changer of a kind the bridge does not know is refused by name
    let t = text.replace("\"model\": \"carriage-lock\"", "\"model\": \"magnets\"");
    let (m, _) = read_text(&t, &Defs::library()).unwrap();
    assert!(bridge::lower(&m, &Defs::library(), None, None)
        .err()
        .is_some_and(|r| r[0].starts_with("mechanics.changer.model: \"magnets\"")));
}

/// The figures a calibration finds are not hardware: with a configuration they are the configuration's, read at
/// each start as cfg.rs reads them; the numbers in the file serve only where the configuration has none. The tool
/// holders' places are not among them (rev 3): where a holder IS is hardware, whatever the firmware believes.
#[test]
fn calibration_figures_are_the_configuration_s_not_the_file_s() {
    let text = template_text(C5PRO, "C5");
    // a printer calibrated anew: its second holder moved, every tool measured again, the bare carriage's pin too
    // (station_z is not written by that firmware: -1.078, as cfg.rs has it)
    let recalibrated = "[creator5_toolchanger]\nt0_dock_x: 298.219\nt0_dock_y: 56.472\nt1_dock_x: 297.9\nt1_dock_y: 107.35\nt2_dock_x: 298.200\nt2_dock_y: 156.920\n\
                        t0_measure_x: 15.9\nt0_measure_y: 215.1\nt0_measure_z: 1.5\nt1_measure_x: 15.95\nt1_measure_y: 215.3\nt1_measure_z: 1.467\n\
                        t2_measure_x: 15.550\nt2_measure_y: 216.085\nt2_measure_z: 1.406\nstation_x: 28.7\nstation_y: 215.0\nt3_dock_x: 299.0\n";
    let cfg = crate::cfg::parse(&format!("[stepper_x]\nmicrosteps: 16\n{recalibrated}"), std::path::Path::new("."));
    let out = lowered_with(&text, Some(&cfg), &c5_fw());
    let d = &out.description;
    // the holders stay where the file has them, whatever the configuration says the firmware believes;
    // each nozzle against T0's (t0_measure - tN_measure, station_z - tN_measure_z)
    assert_eq!(
        (&d["docks"]["heads"][1]["x"], &d["docks"]["heads"][1]["y"], &d["docks"]["heads"][3]["x"]),
        (&json!(298.605), &json!(107.1), &json!(298.238))
    );
    assert_eq!(
        (&d["docks"]["heads"][0]["offset"], &d["docks"]["heads"][1]["offset"], &d["docks"]["heads"][2]["offset"]),
        (&json!([0.0, 0.0, -2.578]), &json!([-0.05, -0.2, -2.545]), &json!([0.35, -0.985, -2.484]))
    );
    // where the probe's pin is from the carriage's place (t0_measure - station), and the cup (t0_measure): in the
    // description and in what is said of them
    assert_eq!((&d["probe_offset"], &d["fixture"]["x"], &d["fixture"]["y"]), (&json!([-12.8, 0.1]), &json!(15.9), &json!(215.1)));
    assert!(out.guesses.iter().any(|g| g.contains("it sits at [-12.8, 0.1] mm from the carriage's place")), "{:?}", out.guesses);
    assert!(out.guesses.iter().any(|g| g.contains("at X 15.9 Y 215.1 (T0's factory calibration)")), "{:?}", out.guesses);
    // what the configuration lacks stays the file's own figure, and each is said: the fourth tool, which was not measured
    assert_eq!(&d["docks"]["heads"][3]["offset"], &json!([-0.064, -0.06, -2.515]));
    assert_eq!(out.calibration.len(), 14, "{:?}", out.calibration);
    assert!(!out.calibration.iter().any(|c| c.starts_with("mechanics.changer.docks")), "{:?}", out.calibration);
    assert!(
        out.calibration.contains(
            &"mechanics.tools[1].nozzle[1]: -0.2, from printer.cfg's [creator5_toolchanger] t0_measure_y - t1_measure_y".to_string()
        ),
        "{:?}",
        out.calibration
    );
    assert!(out.calibration.contains(&"mechanics.tools[3].nozzle[0]: -0.064, the hardware file's own figure: printer.cfg has no [creator5_toolchanger] t0_measure_x - t3_measure_x".to_string()), "{:?}", out.calibration);
    assert_eq!(bridge::calibration_line(&out.calibration).unwrap(),
               "11 calibration figures (nozzle offsets, the probe's and the cup's places: what a calibration finds) read from the configuration, as at each start; 3 the configuration does not have: the hardware file's own figure");
    // a figure whose line is taken out of "calibration" is the file's own again, whatever the configuration says
    let line = text.lines().find(|l| l.contains("\"mechanics.tools[1].nozzle[0]\"")).expect("a figure a line");
    let pinned = lowered_with(&text.replace(&format!("{line}\n"), ""), Some(&cfg), &c5_fw());
    assert_eq!((&pinned.description["docks"]["heads"][1]["offset"][0], pinned.calibration.len()), (&json!(-0.02), 13));
    // without a configuration (and with one that has no such section) the file's own figures stand: the stock printer's
    let bare = lowered_with(&text, None, &c5_fw());
    assert_eq!(bare.description["docks"], lowered_with(&text, Some(&c5_cfg()), &c5_fw()).description["docks"]);
    assert!(
        bare.calibration.iter().all(|c| c.ends_with("the hardware file's own figure: there is no printer.cfg to take it from")),
        "{:?}",
        bare.calibration
    );
    // a part that is disabled takes its figures with it
    let off = lowered_with(&text.replace("\"level_cup\": {", "\"level_cup\": {\"enabled\": false, "), Some(&cfg), &c5_fw());
    assert_eq!((off.description.get("fixture"), off.calibration.len()), (None, 12));
    // a figure that names nothing of the file, or does not say where the configuration has it: an error with its line
    let wrong = errors(&text.replace("\"mechanics.tools[1].nozzle[0]\"", "\"mechanics.tools[7].nozzle[0]\""));
    assert!(
        wrong.len() == 1
            && wrong[0].contains("calibration")
            && wrong[0].contains("\"mechanics.tools[7].nozzle[0]\" is not a number of this file's"),
        "{wrong:?}"
    );
    let wrong = errors(&text.replace(
        "{\"section\": \"creator5_toolchanger\", \"key\": \"t0_measure_x\", \"minus\": \"t1_measure_x\"}",
        "{\"key\": \"t0_measure_x\", \"minus\": \"t1_measure_x\"}",
    ));
    assert!(wrong.len() == 1 && wrong[0].contains("a calibration figure says where the configuration has it"), "{wrong:?}");
    // the other templates have no such figures
    for id in [KE, K1C, "creality/hi", "creality/k2"] {
        assert!(library::get("printers", id).unwrap()["machine"].get("calibration").is_none(), "{id}");
    }
}

// ---- the T113 family: the Hi

const HI: &str = "creality/hi";

/// A folder as a Hi's fw/: the mainboard's and the tool head's firmware, none for the chip under the bed.
fn hi_fw(more: &[&str]) -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-hi-fw-{}-{}", more.len(), std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["mcu0_110_G32-mcu0_020_000.bin", "noz0_110_G30-noz0_019_000.bin"].iter().chain(more) {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

/// The stock Hi's configuration as far as the bridge reads one: Z's microsteps.
fn hi_cfg() -> crate::cfg::Config {
    crate::cfg::parse("[stepper_z]\nmicrosteps: 32\n[stepper_z1]\nmicrosteps: 32\n", std::path::Path::new("."))
}

#[test]
fn the_hi_template_gives_cfg_rs_s_description_and_guesses() {
    let out = lowered_with(&template_text(HI, "Creality printer, from cfg/printer.cfg"), Some(&hi_cfg()), &hi_fw(&[]));
    assert!(
        serde_json::to_string_pretty(&out.description).unwrap() == data("hw", "desc-hicfs.json").trim_end(),
        "the Hi's description differs from desc-hicfs.json"
    );
    // what a stock Hi's printer.json says is guessed, in cfg.rs's order
    assert_eq!(
        out.guesses,
        [
            "chip \"bed_mcu\" has no firmware in the package: the firmware of \"nozzle_mcu\" runs in its place",
            "heaters: 60 W hotend, 800 W mains bed on 220 V",
            "how stiff the nozzle's pressure sensor is: 450000 per mm",
            "the X end switch is on the tool head (1:PB0), copied to the mainboard by the tool head's chip; it reads low when pressed",
            "where the filament cutter's lever stands: X 283.85 mm",
            "where the Z limit switches trip: 300 mm",
            "speed signal 1:PA9 belongs to the fan switched by 1:PB7",
            "speed signal 1:PA10 belongs to the fan switched by 1:PA11",
            "speed signal 1:PB9 belongs to the fan switched by 1:PA11",
            "accelerometer [lis2dw x] rides on the tool head: it feels the travel in X only",
            "accelerometer [lis2dw y] rides on the bed: it feels the travel in Y only",
            "two Z motors, one at each side; they start level with each other"
        ]
    );
    assert_eq!(adopt::template_for("hi").map(|(id, _)| id).as_deref(), Some(HI));
    // not carried: the mainboard's fan (no speed signal); the second Z motor is carried since [z_tilt]'s two motors are
    assert_eq!(out.report.len(), 1, "{:?}", out.report);
}

#[test]
fn the_hi_s_parts_drive_the_description() {
    let text = template_text(HI, "Hi");
    let d = |t: &str| lowered_with(t, Some(&hi_cfg()), &hi_fw(&[])).description;
    let stock = d(&text);
    // the X switch is on the tool head, which copies it onto the line to the mainboard: it is put at the switch, the
    // tool head chip's firmware carrying it across ("via_read": "switch", as the real Hi does it)
    assert_eq!((&stock["axes"][0]["stop"], &stock["wire"]), (&json!("1:PB0"), &json!({"0": "0:PC7", "1": "1:PA15"})));
    // ... read at the mainboard's end of the line with "via_read": "line"
    let line = text.replace("\"via_read\": \"switch\"", "\"via_read\": \"line\"");
    assert_eq!(d(&line)["axes"][0]["stop"], json!("0:PC7"));
    // ... plugged without "via" it is read where it is; a "via" that is no line's end is refused
    assert_eq!(d(&text.replace("\"via\": \"head.SWAP\"", "\"note\": \"read directly\""))["axes"][0]["stop"], json!("1:PB0"));
    let (m, _) = read_text(&text.replace("\"via\": \"head.SWAP\"", "\"via\": \"head.TH0\""), &Defs::library()).unwrap();
    assert!(bridge::lower(&m, &Defs::library(), None, None).err().is_some_and(|r| r[0].starts_with("parts.x_stop.via: \"head.TH0\"")));
    // the chip under the bed with a firmware of its own in the package is no stand-in
    let with_own = lowered_with(&text, Some(&hi_cfg()), &hi_fw(&["bed0_110_G30-bed0_001_000.bin"]));
    assert_eq!(
        (with_own.description["mcus"][2].get("stand_in"), &with_own.description["mcus"][2]["firmware"], with_own.guesses.len()),
        (None, &json!("bed0_110_G30-bed0_001_000.bin"), 11)
    );
    // the cutter's lever moved
    assert_eq!(d(&text.replace("\"at\": 283.85", "\"at\": 280"))["cutter"], json!({"stalled": "0:PA8", "at": 280.0}));
    // one Z barrier disabled: the other is the first
    let t = text.replace("\"z_limit\": {", "\"z_limit\": {\"enabled\": false, ");
    assert_eq!(d(&t)["z_limits"], json!({"0": "0:PB14", "at": 300.0, "high": true}));
    // the nozzle's sensor read as an HX711; the second model fan's signal gone
    let t = text
        .replace("\"cfg\": \"prtouch_v3\"", "\"cfg\": \"prtouch_v3\", \"set\": {\"read_as\": \"hx711\"}")
        .replace("\"model_fan2\": {", "\"model_fan2\": {\"enabled\": false, ");
    assert_eq!((&d(&t)["gauges"][0]["cs1237"], d(&t)["fans"].as_array().unwrap().len()), (&json!(false), 2));
}

// ---- the T113 family: the K2 and the K2 Pro

/// A folder as a K2's fw/.
pub(super) fn k2_fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-k2-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["mcu0_120_G32-mcu0_001_000.bin", "noz0_130_G30-noz0_021_000.bin"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

#[test]
fn the_k2_templates_give_cfg_rs_s_printer_json_byte_for_byte() {
    // each fixture: a stock printer's whole printer.json (firmware 1.1.7.1; without what a start adds, the heating's
    // speed - and without the text of the extruder's controller behind the tool head's chip, checked here)
    for (id, model, fixture) in [("creality/k2", "k2", "desc-k2-stock.json"), ("creality/k2-pro", "k2-pro", "desc-k2pro-stock.json")] {
        let mut out = lowered_with(&template_text(id, "Creality printer, from cfg-now/printer.cfg"), None, &k2_fw());
        let behind = out.description["mcus"][1].as_object_mut().unwrap().remove("behind");
        assert_eq!(behind.as_ref().and_then(Value::as_str), crate::board::data_file("rs485-k2-extruder.txt"));
        assert!(printer_json(&out, false) == data("hw", fixture).trim_end(), "the {model}'s printer.json differs from {fixture}");
        assert_eq!(adopt::template_for(model).map(|(id, _)| id).as_deref(), Some(id));
    }
}

fn i7_fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-i7-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["mcu0_110_G31-mcu0_028_000.bin", "noz0_110_G30-noz0_026_000.bin", "bed0_110_G21-bed0_017_000.bin"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

#[test]
fn the_i7_template_gives_cfg_rs_s_printer_json_byte_for_byte() {
    // the fixture: a stock SPARKX i7's whole printer.json (without the heating's speed, which a start adds)
    let text = template_text("creality/sparkx-i7", "Creality printer, from cfg-now/printer.cfg");
    let out = lowered_with(&text, None, &i7_fw());
    assert!(
        printer_json(&out, false) == data("hw", "desc-i7-stock.json").trim_end(),
        "the i7's printer.json differs from desc-i7-stock.json"
    );
    assert_eq!(adopt::template_for("sparkx-i7").map(|(id, _)| id).as_deref(), Some("creality/sparkx-i7"));
    // the X switch is on the tool head, whose chip's own firmware copies it onto the line to the mainboard: today's
    // runtime puts it at the switch ("via_read": "switch"); read at the line's far end without that
    let d = |t: &str| lowered_with(t, None, &i7_fw());
    assert_eq!(out.description["axes"][0]["stop"], json!("1:PB3"));
    let far = d(&text.replace(", \"via_read\": \"switch\"", "").replace("\"via_read\": \"switch\"", "\"pressed\": \"high\""));
    assert_eq!(far.description["axes"][0]["stop"], json!("0:PC7"));
    assert!(!far.guesses.iter().any(|g| g.starts_with("the X end switch is on the tool head")));
    // the cutter's lever is found by the X driver's DIAG output, which is the driver's own pin as well
    assert_eq!((&out.description["cutter"]["stalled"], &out.description["drivers"][0]["diag"]), (&json!("0:PA8"), &json!("0:PA8")));
}

#[test]
fn the_k2_s_parts_drive_the_description() {
    let d = |t: &str| lowered_with(t, None, &k2_fw()).description;
    let (k2, pro) = (template_text("creality/k2", "K2"), template_text("creality/k2-pro", "K2 Pro"));
    // X is homed by its motor's "stalled" line, which also finds the cutter's lever at the other end
    let stock = d(&k2);
    assert_eq!(
        (&stock["axes"][0]["stop"], &stock["cutter"]),
        (&json!("0:PB11"), &json!({"stalled": "0:PB11", "at": -9.4, "below": true, "end": 262.0}))
    );
    // a speed signal with no fan's pin known; without the part the other two stay
    assert_eq!(stock["fans"][0], json!({"drive0": null, "drive1": null, "tach": "0:PC6", "drive_low": false}));
    assert_eq!(d(&k2.replace("\"fan_speed0\": {", "\"fan_speed0\": {\"enabled\": false, "))["fans"].as_array().unwrap().len(), 2);
    // the wiper's strip moved and made softer
    let t = k2.replace("\"y\": 291.5", "\"y\": 290").replace("\"counts\": 30000", "\"counts\": 20000");
    assert_eq!(d(&t)["wiper"], json!({"x0": 141.0, "x1": 159.0, "y": 290.0, "reach": 4.0, "counts": 20000.0}));
    // the K2's chamber fans are fans like any other (no chamber heater); the K2 Pro's move the chamber's air out
    assert_eq!((stock.get("chamber_fans"), stock.get("heaters")), (None, None));
    let p = d(&pro);
    assert_eq!(
        p["chamber_fans"],
        json!([{"name": "chamber_fan", "pin": "0:PB1", "low": false}, {"name": "chamber_fan", "pin": "0:PB3", "low": false}])
    );
    // the K2 Pro's chamber thermistor is read twice: as its chamber heater's (with that type's curve) and as the chamber's
    assert_eq!(
        (&p["chamber"], &p["heaters"][0]["adc_channel"], &p["heaters"][0]["sensor"]["points"][1]),
        (&json!({"mcu": 0, "channel": 15}), &json!(15), &json!([100.0, 6304.359]))
    );
    // ... without the heater: a thermistor in the chamber, and fans like any other
    let t = pro
        .replace("\"chamber_heater\": {", "\"chamber_heater\": {\"enabled\": false, ")
        .replace("\"chamber_heater_temp\": {", "\"chamber_heater_temp\": {\"enabled\": false, ");
    assert_eq!((d(&t).get("chamber_fans"), d(&t).get("heaters"), &d(&t)["chamber"]), (None, None, &json!({"mcu": 0, "channel": 15})));
}

/// The Creator 5's saved calibration (/usr/data/firmwareRes/config/extruder.json, kept beside the configuration's
/// copy by the start) stands over the configuration's figures, as in its firmware - for a printer that follows
/// its printer.cfg and for one on its hardware file alike. Without the file, or with the factory's figures in
/// it, the description is what it was.
#[test]
fn a_creator_5_s_saved_calibration_stands_over_its_configuration() {
    let dir = std::env::temp_dir().join(format!("scribbler-saved-cal-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let factory = "[stepper_x]\nmicrosteps: 16\n[creator5_toolchanger]\nt0_dock_x: 298.219\nt0_dock_y: 56.472\nt1_dock_x: 298.605\nt1_dock_y: 107.100\n\
                   t0_measure_x: 15.800\nt0_measure_y: 215.280\nt0_measure_z: 1.541\nt1_measure_x: 15.867\nt1_measure_y: 215.371\nt1_measure_z: 1.467\nstation_x: 28.815\nstation_y: 215.097\n";
    std::fs::write(dir.join("printer.cfg"), factory).unwrap();
    let text = template_text(C5PRO, "C5");
    let lowered = || lowered_with(&text, Some(&crate::cfg::read(&dir.join("printer.cfg"))), &c5_fw());
    let plain = lowered();
    // the factory's figures in the file, as stock JSON with its comment after: nothing changes but what is said
    std::fs::write(
        dir.join(crate::cfg::CALIBRATION),
        "{\"x_check_pos\": 298.219, \"y_check_pos\": \"56.472\", \"t1_offset_z\": 1.467, \"other\": 1}\n/* saved */\n",
    )
    .unwrap();
    let same = lowered();
    assert_eq!(crate::jsonfmt::to_string(&same.description), crate::jsonfmt::to_string(&plain.description));
    assert_eq!(same.guesses, plain.guesses);
    assert!(same.calibration.contains(&"mechanics.tools[1].nozzle[2]: -2.545, from printer.cfg's [creator5_toolchanger] station_z, less the saved calibration's t1_offset_z".to_string()), "{:?}", same.calibration);
    // a printer calibrated anew: the second holder, the second tool's measurement, the cup's height. The holder is
    // only what the firmware believes: where it IS stays the hardware file's (rev 3)
    std::fs::write(dir.join(crate::cfg::CALIBRATION), "{\"x_check_pos1\": 297.5, \"y_check_pos1\": 107.4, \"t1_offset_x\": 15.9, \"t1_offset_z\": 1.5, \"z_station_pos\": -1.0, \"t2_offset_x\": \"none\", \"x_station_pos\": 30}").unwrap();
    let out = lowered();
    let d = &out.description;
    assert_eq!(
        (&d["docks"]["heads"][1]["x"], &d["docks"]["heads"][1]["y"], &d["docks"]["heads"][0]["x"]),
        (&json!(298.605), &json!(107.1), &json!(298.219))
    );
    assert_eq!(&d["docks"]["heads"][1]["offset"], &json!([-0.1, -0.091, -2.578]));
    // (the reading ends at the first value that is no number, as the firmware's does: the cup's place after it is the configuration's)
    assert_eq!(&d["probe_offset"], &plain.description["probe_offset"]);
    assert_eq!(
        &d["docks"]["heads"][0]["offset"], &plain.description["docks"]["heads"][0]["offset"],
        "z_station_pos came after the bad value: not read"
    );
    assert!(out.calibration.contains(&"mechanics.tools[1].nozzle[0]: -0.1, from printer.cfg's [creator5_toolchanger] t0_measure_x, less the saved calibration's t1_offset_x".to_string()), "{:?}", out.calibration);
    assert!(
        bridge::calibration_line(&out.calibration)
            .unwrap()
            .contains("read from the printer's saved calibration (/usr/data/firmwareRes/config/extruder.json; "),
        "{:?}",
        bridge::calibration_line(&out.calibration)
    );
    // the printer that follows its printer.cfg (Legacy) still builds its holders where the firmware believes them:
    // its saved calibration over its configuration (cfg.rs, the same reading as before)
    let (legacy, _) = crate::cfg::describe(&dir.join("printer.cfg"), None).unwrap_or_default();
    if !legacy["docks"].is_null() {
        assert_eq!(legacy["docks"]["heads"][1]["x"], json!(297.5));
    }
    // a file that is no JSON object changes nothing
    std::fs::write(dir.join(crate::cfg::CALIBRATION), "not json").unwrap();
    assert_eq!(crate::jsonfmt::to_string(&lowered().description), crate::jsonfmt::to_string(&plain.description));
    let _ = std::fs::remove_dir_all(&dir);
}

/// A template's correction reaches the printers made from it: a value that is still the template's is taken at
/// the next start, said, kept in the history; a value the user set stays and is reported; a correction undone
/// is the user's choice and is not taken again.
#[test]
fn a_template_s_correction_is_taken_where_the_value_was_the_template_s() {
    use super::update;
    let lib = library::get("printers", HI).unwrap();
    // the Hi's template as it was: the bed a 300 W guess
    let mut old = lib.clone();
    old["rev"] = json!(1);
    old["machine"]["parts"]["bed_heater"]["set"]["watts"] = json!(300);
    old["machine"]["parts"]["bed_heater"]["marks"]["watts"] = json!("guessed");
    old["machine"]["notes"] = json!(["heaters: 60 W hotend, 300 W bed"]);
    assert_ne!(old["machine"], lib["machine"], "the Hi's template says 800 W now");
    // (the template's revision as it is now: it has had other corrections since)
    let now = lib["rev"].as_u64().unwrap();
    let made = |name: &str, change: &dyn Fn(String) -> String| {
        let m = printer(name, "hi", json!({}));
        for f in std::fs::read_dir(hi_fw(&[])).unwrap().flatten() {
            std::fs::copy(f.path(), m.dir.join("fw").join(f.file_name())).unwrap();
        }
        std::fs::write(m.dir.join("cfg-now/printer.cfg"), "[stepper_z]\nmicrosteps: 32\n[stepper_z1]\nmicrosteps: 32\n").unwrap();
        let text = change(adopt::text_of(&adopt::machine_from(HI, &old, Some("Hi")), &["a comment that stays".to_string()]));
        let (read, _) = read_text(&text, &Defs::library()).unwrap();
        let mut lock = Defs::library().lock(&read.uses);
        lock["definitions"][format!("printers/{HI}")] = json!({"rev": 1, "definition": old});
        std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
        std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
        m
    };
    let watts = |m: &Printer| jsonc::parse(&file(m)).unwrap().value["parts"]["bed_heater"]["set"]["watts"].clone();
    let saves =
        |m: &Printer| std::fs::read_dir(m.dir.join(HISTORY)).map(|d| d.flatten().filter(|e| e.path().is_file()).count()).unwrap_or(0);

    // a printer made on the old template, never edited: a start only says an update is offered
    let m = made("corr", &|t| t);
    let before = file(&m);
    let notice = update::notice(&m.dir, "corr").unwrap();
    assert!(
        notice.contains("Heated bed: 800 W, as on the real printer") && notice.contains("`scribbler hw corr update --dry-run`"),
        "{notice}"
    );
    assert_eq!(file(&m), before);
    let p = update::plan(&m.dir);
    assert_eq!((p.items.len(), p.conflicts()), (1, 0), "{p:?}");
    assert!(p.items[0].details.iter().any(|d| d.path == "parts.bed_heater.set.watts" && d.now == json!(800)));
    // the update takes it, in place: one save
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert_eq!(watts(&m), json!(800));
    assert_eq!(saves(&m), 2, "the text before and the text now");
    assert!(
        file(&m).starts_with("// a comment that stays\n")
            && file(&m).len() == before.len() + "inferred".len() - "guessed".len() + "800 W mains bed on 220 V".len() - "300 W bed".len()
    );
    assert_eq!(compile(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description["bed"]["watts"], json!(800.0));
    assert!(
        update::lines(&m.dir).iter().any(|l| l.starts_with("hardware updated ") && l.contains("Heated bed: 800 W")),
        "{:?}",
        update::lines(&m.dir)
    );
    // nothing more to take; the lock holds the template as it is now
    assert!(update::plan(&m.dir).is_empty() && update::notice(&m.dir, "corr").is_none());
    assert_eq!(defs_of(&m.dir).get("printers", HI).unwrap()["rev"], json!(now));
    // undone (`hw ID undo` right after an update undoes it whole, its lock too): 300 again, and offered again
    edit::undo(&m).unwrap();
    assert_eq!((file(&m), watts(&m)), (before, json!(300)));
    assert_eq!(defs_of(&m.dir).get("printers", HI).unwrap()["rev"], json!(1));
    assert!(update::plan(&m.dir).takes_anything() && update::last_update(&m.dir).is_none());
    assert!(!m.dir.join(update::RECORD).exists() || update::history_lines(&m.dir).is_empty());

    // a printer whose user set the bed's power himself: never touched, said, and taken only when he says so
    let m = made("corr-own", &|t| t.replace("\"watts\": 300", "\"watts\": 350"));
    let p = update::plan(&m.dir);
    assert_eq!(p.conflicts(), 1, "{p:?}");
    assert!(p.items[0].details.iter().any(|d| d.path == "parts.bed_heater.set.watts" && d.yours == Some(json!(350))));
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert_eq!(watts(&m), json!(350));
    assert!(
        jsonc::parse(&file(&m)).unwrap().value["parts"]["bed_heater"]["marks"]["watts"] != json!("guessed"),
        "what was the template's is taken beside it"
    );
    assert!(
        update::lines(&m.dir).iter().any(|l| l.starts_with(
            "template change not taken: parts.bed_heater.set.watts - yours, 350, stays; the template now says 800 (it said 300)"
        )),
        "{:?}",
        update::lines(&m.dir)
    );
    assert!(update::update(&m, "parts.nothing")
        .unwrap_err()
        .to_string()
        .starts_with("no such change: parts.nothing. There are: parts.bed_heater.set.watts"));
    update::update(&m, "all").unwrap();
    assert_eq!(watts(&m), json!(800));
    assert!(!update::lines(&m.dir).iter().any(|l| l.contains("stays")));
    assert_eq!(update::update(&m, "all").unwrap(), [format!("{}'s hardware is up to date.", m.id)]);

    // a printer made on the template as it is: nothing to say
    let m = made("corr-new", &|t| t);
    std::fs::write(m.dir.join(crate::hw::FILE), adopt::text_of(&adopt::machine_from(HI, lib, Some("Hi")), &[])).unwrap();
    let mut lock: Value = serde_json::from_str(&std::fs::read_to_string(m.dir.join(LOCK)).unwrap()).unwrap();
    lock["definitions"][format!("printers/{HI}")] = json!({"rev": 2, "definition": lib});
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    assert!(update::plan(&m.dir).is_empty() && update::notice(&m.dir, "x").is_none() && !m.dir.join(update::RECORD).exists());
}

/// The Creator 5's tool holders left the "calibration" block (rev 3: where a holder IS is hardware, where the
/// firmware believes it is is the firmware's). A printer made on the older template keeps its holders where its
/// last start built them - its saved calibration over its configuration - written into its file as its own
/// figures, said, undoable; the holders its configuration and the file agree on are only said. The nozzle offsets
/// stay calibration figures.
#[test]
fn holders_leaving_the_calibration_block_keep_their_last_start_s_figures() {
    use super::update;
    let lib = library::get("printers", C5PRO).unwrap();
    // the template as it was (rev 2): the eight holder coordinates read from the configuration at each start
    let mut old = lib.clone();
    old["rev"] = json!(2);
    for t in 0..4 {
        for (i, axis) in ["x", "y"].iter().enumerate() {
            old["machine"]["calibration"][format!("mechanics.changer.docks[{t}].at[{i}]")] =
                json!({"section": "creator5_toolchanger", "key": format!("t{t}_dock_{axis}")});
        }
    }
    let m = printer("c5-holders", "flashforge-creator5-pro", json!({}));
    for f in std::fs::read_dir(c5_fw()).unwrap().flatten() {
        std::fs::copy(f.path(), m.dir.join("fw").join(f.file_name())).unwrap();
    }
    // its configuration: T1's holder recalibrated in X; the saved calibration over it says T1's Y (as the firmware reads it)
    std::fs::write(
        m.dir.join("cfg-now/printer.cfg"),
        "[stepper_x]\nmicrosteps: 16\n[stepper_y]\nmicrosteps: 16\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n\
         [creator5_toolchanger]\nt0_dock_x: 298.219\nt0_dock_y: 56.472\nt1_dock_x: 297.9\nt1_dock_y: 107.100\n",
    )
    .unwrap();
    std::fs::write(
        m.dir.join("cfg-now").join(crate::cfg::CALIBRATION),
        "{\"x_check_pos\": 298.219, \"y_check_pos\": 56.472, \"x_check_pos1\": 297.9, \"y_check_pos1\": 107.4}",
    )
    .unwrap();
    let text = adopt::text_of(&adopt::machine_from(C5PRO, &old, Some("C5")), &[]);
    let (read, _) = read_text(&text, &Defs::library()).unwrap();
    let mut lock = Defs::library().lock(&read.uses);
    lock["definitions"][format!("printers/{C5PRO}")] = json!({"rev": 2, "definition": old});
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
    // what the last start built: the holders where the firmware believed them
    let before = compile(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description["docks"].clone();
    assert_eq!((&before["heads"][1]["x"], &before["heads"][1]["y"]), (&json!(297.9), &json!(107.4)));

    let said = update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    let at = |m: &Printer, p: &str| jsonc::at(&jsonc::parse(&file(m)).unwrap().value, p).clone();
    assert_eq!(
        (at(&m, "mechanics.changer.docks[1].at"), at(&m, "mechanics.changer.docks[0].at")),
        (json!([297.9, 107.4]), json!([298.219, 56.472]))
    );
    assert!(
        at(&m, "calibration").get("mechanics.changer.docks[1].at[0]").is_none()
            && at(&m, "calibration").get("mechanics.tools[1].nozzle[0]").is_some()
    );
    assert!(said.iter().any(|l| l.starts_with("Tool holders: fixed in place as on the real printer")), "{said:?}");
    // ... and it stands in the printer's hardware history
    let h = update::history_lines(&m.dir);
    assert!(
        h.iter().any(|l| l.ends_with("template change taken by the hardware update (flashforge/creator5-pro rev 2 -> 4): calibration")),
        "{h:?}"
    );
    assert!(said.iter().any(|l| l == "mechanics.changer.docks[1].at[0] is now stored in the hardware file (no longer read from the configuration at each start): kept at 297.9, the value from the last start (from the printer's saved calibration x_check_pos1 (over printer.cfg's [creator5_toolchanger] t1_dock_x)) - written into the file; `scribbler hw ID update --undo` reverts it"), "{said:?}");
    assert!(
        said.iter()
            .any(|l| l.starts_with("6 values are now stored in the hardware file") && l.contains("mechanics.changer.docks[3].at[1]")),
        "{said:?}"
    );
    // nothing moved: the start after builds the holders where the last one did
    assert_eq!(compile(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description["docks"], before);
    assert!(update::lines(&m.dir).iter().any(|l| l.starts_with("mechanics.changer.docks[1].at[1] is now stored in the hardware file")));
    // ... and from now on the firmware's belief no longer moves them
    std::fs::write(m.dir.join("cfg-now").join(crate::cfg::CALIBRATION), "{\"x_check_pos1\": 296.0}").unwrap();
    assert_eq!(compile(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description["docks"]["heads"][1]["x"], json!(297.9));
    assert!(update::plan(&m.dir).is_empty());
    // undone: the old block and the template's figures again
    edit::undo(&m).unwrap();
    assert_eq!(file(&m), text);
}

/// The Creator 5's holders as `hw ID` and the Hardware page show them: where each is (hardware) beside where the
/// firmware believes it is, with what a pickup there does; a holder moved by hand is a change of the file, undoable.
#[test]
fn a_holder_is_shown_beside_the_firmware_s_belief_and_moved_in_the_file() {
    let m = printer("c5-table", "flashforge-creator5-pro", json!({}));
    for f in std::fs::read_dir(c5_fw()).unwrap().flatten() {
        std::fs::copy(f.path(), m.dir.join("fw").join(f.file_name())).unwrap();
    }
    let text = template_text(C5PRO, "C5");
    let (read, _) = read_text(&text, &Defs::library()).unwrap();
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&Defs::library().lock(&read.uses))).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), &text).unwrap();
    std::fs::write(
        m.dir.join("cfg-now/printer.cfg"),
        "[creator5_toolchanger]\nt0_dock_x: 298.219\nt0_dock_y: 56.472\nt1_dock_x: 299.9\nt1_dock_y: 108.6\n",
    )
    .unwrap();
    let t = super::holders::table(&m).unwrap();
    assert_eq!((&t[0]["off"], &t[0]["will"]), (&json!([0.0, 0.0]), &json!("")));
    assert_eq!(&t[1]["off"], &json!([1.295, 1.5]));
    assert_eq!(t[1]["will"], "too far in X: the carriage hits the tool early, the belt stretches, then the motor skips steps; off in Y: the lock misses the tool");
    assert_eq!(t[2]["believed"], Value::Null);
    let lines = super::holders::lines(&m);
    assert_eq!(lines[0], "holder T0: at X 298.219 Y 56.472; the firmware thinks X 298.219 Y 56.472 (printer.cfg [creator5_toolchanger])");
    assert!(lines[2].ends_with("printer.cfg has no [creator5_toolchanger] t2_dock_x/t2_dock_y"), "{lines:?}");
    // the bracket bumped: the file says so, the firmware is not told
    let said = super::holders::set(&m, 1, 299.9, 108.6).unwrap();
    assert!(said[0].starts_with("holder T1 moved to X 299.9 Y 108.6 (was [298.605, 107.1])"), "{said:?}");
    assert_eq!(super::holders::table(&m).unwrap()[1]["off"], json!([0.0, 0.0]));
    assert_eq!(compile(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description["docks"]["heads"][1]["x"], json!(299.9));
    assert!(super::holders::set(&m, 7, 1.0, 1.0).is_err() && super::holders::set(&m, 1, f64::NAN, 1.0).is_err());
    edit::undo(&m).unwrap();
    assert_eq!(file(&m), text);
}

/// A board's correction reaches the printers that took the board before it: the SPARKX i7's tool head, whose
/// hot-end fan runs with its pin low (since rev 1; rev 0 had it high; rev 2 is the library's now). Taken at the next start where the lock's copy is
/// the library's, one save, said; `undo` takes it back and it is not taken again; a copy edited by hand stays,
/// said at the start, by `hw ID` and in the config check, until `hw ID update boards.NAME`.
#[test]
fn a_board_s_correction_is_taken_where_the_lock_s_copy_was_the_library_s() {
    use super::update;
    const I7: &str = "creality/sparkx-i7";
    const HEAD: &str = "creality/i7-toolhead";
    let lib = library::get("boards", HEAD).unwrap();
    assert_eq!(lib["rev"], json!(2));
    let mut old = lib.clone();
    old.as_object_mut().unwrap().remove("rev");
    old["connectors"]["FAN_HOTEND"].as_object_mut().unwrap().remove("active");
    let text = template_text(I7, "SPARKX i7");
    let made = |name: &str, lock_entry: Value| {
        let m = printer(name, "sparkx-i7", json!({}));
        for f in std::fs::read_dir(i7_fw()).unwrap().flatten() {
            std::fs::copy(f.path(), m.dir.join("fw").join(f.file_name())).unwrap();
        }
        std::fs::remove_file(m.dir.join("cfg-now/printer.cfg")).unwrap();
        let (read, _) = read_text(&text, &Defs::library()).unwrap();
        let mut lock = Defs::library().lock(&read.uses);
        lock["definitions"][format!("boards/{HEAD}")] = lock_entry;
        std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
        run::save(&m.dir, &text).unwrap();
        m
    };
    let cfg_now = |m: &Printer| m.dir.join("cfg-now");
    let hot_end_low = |m: &Printer| compile(&m.dir, &cfg_now(m)).unwrap().out.description["fans"][0]["drive_low"].clone();
    let saves =
        |m: &Printer| std::fs::read_dir(m.dir.join(HISTORY)).map(|d| d.flatten().filter(|e| e.path().is_file()).count()).unwrap_or(0);

    // adopted before the correction (a lock written without fingerprints): the fan ran with its pin high
    let m = made("bcorr", json!({"rev": 0, "definition": old}));
    assert_eq!(hot_end_low(&m), json!(false));
    let before = saves(&m);
    let p = update::plan(&m.dir);
    assert_eq!((p.items.len(), p.items[0].key.as_str(), p.items[0].from, p.items[0].to), (1, "boards.head", 0, 2), "{p:?}");
    assert!(p.items[0].details.iter().any(|d| d.path == "connectors.FAN_HOTEND.active" && d.now == json!("low")), "{p:?}");
    assert_eq!(saves(&m), before, "a start takes nothing by itself");
    update::take_all(&m.dir, &cfg_now(&m)).unwrap();
    assert_eq!((saves(&m), &jsonc::parse(&file(&m)).unwrap().value["boards"]["head"]["rev"]), (before + 1, &json!(2)));
    assert_eq!(hot_end_low(&m), json!(true));
    // the machine is the library's again, byte for byte
    assert_eq!(compile(&m.dir, &cfg_now(&m)).unwrap().out.description, lowered_with(&text, None, &m.dir.join("fw")).description);
    assert!(update::plan(&m.dir).is_empty() && defs_of(&m.dir).newer_in_library().is_empty());
    assert!(show(&m).unwrap().iter().any(|l| l.starts_with("  board head = creality/i7-toolhead (rev 2)")), "{:?}", show(&m));
    assert!(update::history_lines(&m.dir)
        .iter()
        .any(|l| l.contains("board correction taken by the hardware update (creality/i7-toolhead rev 0 -> 2, board head)")));
    // undone: the first revision again, and offered again; `update boards.head` takes it
    edit::undo(&m).unwrap();
    assert_eq!((file(&m), hot_end_low(&m)), (text.clone(), json!(false)));
    assert!(update::plan(&m.dir).takes_anything());
    update::update(&m, "boards.head").unwrap();
    assert_eq!(hot_end_low(&m), json!(true));
    assert!(update::update(&m, "boards.head").is_err());

    // the lock's copy edited by hand (its fingerprint no longer fits): never overwritten, said everywhere
    let mut mine = old.clone();
    mine["connectors"]["FAN_HOTEND"]["volts"] = json!(12);
    let m = made("bcorr-own", json!({"rev": 0, "hash": hash(&old), "definition": mine}));
    let kept = file(&m);
    let p = update::plan(&m.dir);
    assert!(
        p.items[0].blocked.as_deref().is_some_and(|b| b.starts_with("this printer's copy of the board was edited by hand"))
            && !p.takes_anything(),
        "{p:?}"
    );
    assert!(update::notice(&m.dir, "x").is_none(), "nothing to offer: the only change is in the user's way");
    update::take_all(&m.dir, &cfg_now(&m)).unwrap();
    assert_eq!((file(&m), hot_end_low(&m)), (kept, json!(false)));
    assert!(
        update::lines(&m.dir).iter().any(|l| l.contains("not offered: this printer's copy of the board was edited by hand")
            && l.contains("`scribbler hw ID update boards.head`")),
        "{:?}",
        update::lines(&m.dir)
    );
    update::update(&m, "all").unwrap();
    assert_eq!(hot_end_low(&m), json!(true));
    assert!(update::plan(&m.dir).is_empty() && update::boards_not_taken(&m.dir).is_empty());
    // a lock written now keeps each definition's fingerprint, and the board's entry may only name a revision it holds
    let lock: Value = serde_json::from_str(&std::fs::read_to_string(m.dir.join(LOCK)).unwrap()).unwrap();
    assert_eq!(lock["definitions"][format!("boards/{HEAD}@2")]["hash"], json!(hash(lib)));
    let wrong = read_text(&file(&m).replace("\"rev\": 2", "\"rev\": 7"), &defs_of(&m.dir)).unwrap_err().to_string();
    assert!(wrong.contains("this printer's lock has no revision 7 of the board \"creality/i7-toolhead\""), "{wrong}");
}

/// The K1 Max on the CFS-C firmware line: the K1 Max's boards, configured otherwise by that firmware. Its
/// extruder's driver is configured with a DIAG line on the MAINBOARD's PB12 (a pin without a chip's name - the X
/// driver's DIAG): the part's own word on its on-board driver's lines ("driver"), both parts "shared".
#[test]
fn the_k1_max_cfs_c_template_gives_cfg_rs_s_description_byte_for_byte() {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-cfsc-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["mcu0_120_G32.bin", "noz0_120_G30.bin", "bed0_110_G21.bin"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    let cfg = crate::cfg::parse(
        "[stepper_x]\nmicrosteps: 32\n[stepper_y]\nmicrosteps: 32\n[stepper_z]\nmicrosteps: 32\n[extruder]\nmicrosteps: 16\n",
        std::path::Path::new("."),
    );
    let text = template_text("creality/k1max-cfsc", "Creality printer, from cfg/printer.cfg");
    let out = lowered_with(&text, Some(&cfg), &dir);
    assert_eq!(serde_json::to_string_pretty(&out.description).unwrap(), data("hw", "desc-k1maxcfsc.json").trim_end());
    // the extruder's driver: one wire on the tool head's PB11, its DIAG the mainboard's PB12 - the X driver's
    assert_eq!(out.description["drivers"][3], json!({"tx": "1:PB11", "rx": "1:PB11", "diag": "0:PB12", "version": 33, "addr": 3}));
    assert_eq!(out.description["drivers"][0]["diag"], json!("0:PB12"));
    // X's and Y's mm a turn are the configuration's at each start: the firmware keeps two configurations (40 and
    // 72 mm a turn) and changes the active one itself
    let other = crate::cfg::parse("[stepper_x]\nmicrosteps: 32\nrotation_distance: 72\n[stepper_y]\nmicrosteps: 32\nrotation_distance: 72\n[stepper_z]\nmicrosteps: 32\n[extruder]\nmicrosteps: 16\n", std::path::Path::new("."));
    let d = lowered_with(&text, Some(&other), &dir).description;
    assert_eq!(
        (
            d["axes"][0]["steps_per_mm"].as_f64().map(|v| (v * 1000.0).round()),
            d["axes"][1]["steps_per_mm"].as_f64().map(|v| (v * 1000.0).round())
        ),
        (Some(88889.0), Some(88889.0))
    );
    // without "shared" on both parts the one pin under two parts is an error, as anywhere
    let alone = errors(&text.replacen("\"shared\": true", "\"shared\": false", 1));
    assert!(alone.iter().any(|e| e.contains("main.mcu.PB12 is already used by part")), "{alone:?}");
    // the word on the driver's lines is checked: a line the driver has not, a pin that is none
    let wrong = errors(&text.replace("\"diag\": \"main.mcu.PB12\"", "\"diagx\": \"main.mcu.PB12\""));
    assert!(wrong.iter().any(|e| e.contains("has no line \"diagx\"")), "{wrong:?}");
    let wrong = errors(&text.replace("\"diag\": \"main.mcu.PB12\"", "\"diag\": \"main.PB12\""));
    assert!(wrong.iter().any(|e| e.contains("a raw pin is written board.chip.PIN")), "{wrong:?}");
}

/// A printer made with no configuration to read takes its model's template as its hardware file at once
/// (`adopt::from_template`): every chip emulated, the lock written, and `at_create` then leaves it alone.
#[test]
fn a_printer_without_a_configuration_is_made_on_its_template() {
    let mut m = printer("from-template", "hi", json!({"chips": "simulated"}));
    let said = std::cell::RefCell::new(Vec::new());
    adopt::from_template(&mut m, &|l| said.borrow_mut().push(l.to_string())).unwrap();
    assert!(adopted(&m.dir) && m.dir.join(LOCK).exists());
    let (read, _) = read_text(&file(&m), &defs_of(&m.dir)).unwrap();
    assert_eq!(jsonc::parse(&file(&m)).unwrap().value["from"], json!(HI));
    assert!(
        !read.chips.is_empty() && read.chips.iter().all(|c| c.run == EMULATED),
        "{:?}",
        read.chips.iter().map(|c| (&c.id, &c.run)).collect::<Vec<_>>()
    );
    assert_eq!((m.meta["settings"].get("chips"), &m.meta["settings"]["preset_hardware"]), (None, &json!("emulated")));
    assert!(said.borrow().iter().any(|l| l.contains("a copy of the template creality/hi")), "{:?}", said.borrow());
    // made already: creating it again changes nothing, and a run= is answered
    let before = file(&m);
    adopt::at_create(&mut m, Some("simulated"), &|l| said.borrow_mut().push(l.to_string())).unwrap();
    assert_eq!(file(&m), before);
    assert!(said.borrow().last().unwrap().starts_with("run=: this printer's chips start erased and emulated"));
    // a model without a template is refused in words
    let mut none = printer("from-template-none", "k2-plus", json!({}));
    assert!(adopt::from_template(&mut none, &|_| {})
        .unwrap_err()
        .to_string()
        .starts_with("there is no hardware template for the model \"k2-plus\""));
}

/// A folder as a printer's fw/: the named chip firmware files, empty (their contents are not read).
fn fw_with(name: &str, files: &[&str]) -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-{name}-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for f in files {
        std::fs::write(dir.join(f), b"").unwrap();
    }
    dir
}

/// The templates of the last stock models (parts/README.md): each gives cfg.rs's description of the model's stock
/// configuration with the model's hints (what the installed program's `describe CFG FW model=ID` printed), and its
/// guesses, byte for byte. Each fw/ as the model's: the chips' firmware files by name (the U1's and the K3's with a
/// file no chip takes).
#[test]
fn the_last_stock_models_templates_give_cfg_rs_s_descriptions_byte_for_byte() {
    let k1c_cfsc = "[stepper_x]\nmicrosteps: 32\n[stepper_y]\nmicrosteps: 32\n[stepper_z]\nmicrosteps: 16\n[extruder]\nmicrosteps: 16\n";
    #[expect(clippy::type_complexity, reason = "a table of test cases, its row type spelled out once")]
    let cases: &[(&str, &str, &str, &[&str], Option<&str>, &str)] = &[
        (
            "creality/ender3-v4",
            "ender3-v4",
            "Creality printer, from F009_CR4NU200360C20/printer.cfg",
            &["mcu0_140_G31-mcu0_022_000.bin", "noz0_110_G30-noz0_019_000.bin"],
            None,
            "desc-v4-stock.json",
        ),
        (
            "creality/sparkx-i8",
            "sparkx-i8",
            "Creality printer, from cfg-now/printer.cfg",
            &["mcu0_110_G31-mcu0_027_000.bin", "noz0_110_G31-noz0_031_000.bin", "bed0_110_G21-bed0_017_000.bin"],
            None,
            "desc-i8-stock.json",
        ),
        (
            "creality/sparkx-i8-own",
            "sparkx-i8-own",
            "Creality printer, from F030_CR3SUF030C10_i/printer.cfg",
            &["amp_rv0.bin", "noz0_110_G31-noz0_043_010.bin", "bed0_110_G21-bed0_025_000.bin"],
            None,
            "desc-i8own-stock.json",
        ),
        (
            "sovol/sv08",
            "sovol-sv08",
            "Creality printer, from cfg-now/printer.cfg",
            &["Sv08_klipper_7.22.bin"],
            None,
            "desc-sv08-stock.json",
        ),
        (
            "snapmaker/u1",
            "snapmaker-u1",
            "Creality printer, from cfg-now/printer.cfg",
            &["at32f403a.bin", "at32f415.bin", "gd32h757.bin"],
            None,
            "desc-u1-stock.json",
        ),
        (
            "creality/k3",
            "k3",
            "Creality printer, from cfg-now/printer.cfg",
            &["mcu0_110_G41-mcu0_121_000.bin", "noz1_100_G30-noz1_110_000.bin", "mot2_022_C30-mot2_002_094.bin"],
            None,
            "desc-k3-stock.json",
        ),
        // (the K1C on the CFS-C line has no golden printer: the configuration from the CFS-C package, k1c-x2000-cfs-c,
        // with the K1 Max CFS-C golden printer's chip firmware - the same package's files)
        (
            "creality/k1c-cfsc",
            "k1c-cfsc",
            "Creality printer, from k1c-x2000-cfs-c/printer.cfg",
            &["mcu0_120_G32.bin", "noz0_120_G30.bin", "bed0_110_G21.bin"],
            Some(k1c_cfsc),
            "desc-k1ccfsc.json",
        ),
    ];
    for (id, model, title, files, cfg, fixture) in cases {
        let cfg = cfg.map(|text| crate::cfg::parse(text, std::path::Path::new(".")));
        let mut out = lowered_with(&template_text(id, title), cfg.as_ref(), &fw_with(model, files));
        if *model == "k3" {
            // the extruder's controller behind the tool head's chip, as the K2's (machine.rs adds it for either path)
            let behind = out.description["mcus"][1].as_object_mut().unwrap().remove("behind");
            assert_eq!(behind.as_ref().and_then(Value::as_str), crate::board::data_file("rs485-k2-extruder.txt"));
        }
        let (got, want) = (printer_json(&out, false), data("hw", fixture));
        let first = got.lines().zip(want.lines()).position(|(a, b)| a != b);
        assert!(
            got == want.trim_end(),
            "the {model}'s description differs from {fixture} at line {:?}: {:?}",
            first.map(|n| n + 1),
            first.map(|n| (got.lines().nth(n), want.lines().nth(n)))
        );
        assert_eq!(adopt::template_for(model).map(|(id, _)| id).as_deref(), Some(*id));
    }
}

/// A variant of a model ("variant_of": the Creator 5 and Creator 5 Pro made from an OpenCreator from Scratch package)
/// is made on its base model's template; "fits" names real hardware only, so the variants are in no template's.
#[test]
fn a_variant_of_a_model_is_made_on_its_base_model_s_template() {
    for (variant, base) in
        [("flashforge-creator5-ocfs", "flashforge/creator5"), ("flashforge-creator5-pro-ocfs", "flashforge/creator5-pro")]
    {
        assert!(crate::machine::model(variant).and_then(|m| m["variant_of"].as_str().map(str::to_string)).is_some(), "{variant}");
        assert_eq!(adopt::template_for(variant).map(|(id, _)| id).as_deref(), Some(base));
        assert!(
            library::list("printers").iter().all(|(_, t)| t["fits"].as_array().into_iter().flatten().all(|f| f["model"] != variant)),
            "{variant} is in a template's fits"
        );
    }
    // a model with neither: none
    assert!(adopt::template_for("k2-plus").is_none());
}

// ---- Legacy printers move to their template by themselves at a start, only byte for byte (2026-12-07, the owner's decision)

/// The record of a printer's moves (MOVES), as written.
fn moves_of(m: &Printer) -> Vec<Value> {
    adopt::moves(&m.dir)
}

#[test]
fn a_legacy_printer_whose_template_gives_its_printer_json_moves_at_its_start() {
    // a KE that follows its printer.cfg, its chip simulated by its settings; the printer.json its start wrote is the template's
    let mut m = printer("auto-moves", "ender3-v3-ke", json!({"chips": "simulated"}));
    let legacy = std::fs::read(m.dir.join("printer.json")).unwrap();
    let said = adopt::at_start(&mut m);
    assert!(adopted(&m.dir) && m.dir.join(LOCK).is_file(), "{said:?}");
    assert_eq!(said.len(), 1);
    assert!(
        said[0].starts_with(
            "hardware: at this start the printer was given its own hardware file (hardware.json, format 3), a copy of the template \
             creality/ender3-v3-ke. It describes the same machine as before, byte for byte apart from its title. Its title is now \"Ender-3 V3 KE\"."
        ),
        "{}",
        said[0]
    );
    assert!(!said[0].contains("unadopt"), "{}", said[0]);
    // the chips go on as they ran: the file says it, machine.json no longer does
    assert_eq!(run_of(&m), SIMULATED);
    assert!(stored_settings(&m).as_object().unwrap().keys().all(|k| !crate::simchips::is_setting(k)), "{}", stored_settings(&m));
    assert!(file(&m).contains("Made from the template creality/ender3-v3-ke by itself at a start."), "{}", file(&m));
    assert!(!review::is_draft(&jsonc::parse(&file(&m)).unwrap().value));
    // printer.json is what it was, and kept as it was for the way back
    assert_eq!(std::fs::read(m.dir.join("printer.json")).unwrap(), legacy);
    assert_eq!(std::fs::read(m.dir.join(LEGACY_JSON)).unwrap(), legacy);
    // the printer's history has it
    let moves = moves_of(&m);
    assert_eq!(moves.len(), 1);
    assert_eq!(
        (moves[0]["moved"].as_str(), moves[0]["how"].as_str(), moves[0]["template"].as_str(), moves[0]["identical"].as_bool()),
        (Some("to the template"), Some("automatically at its start"), Some(KE), Some(true))
    );
    assert_eq!(
        (moves[0]["bytes"].as_u64(), &moves[0]["settings"], &moves[0]["differences"]),
        (Some(legacy.len() as u64), &json!({"chips": "simulated"}), &json!([]))
    );
    let history = edit::history(&m).unwrap().join("\n");
    assert!(
        history.contains(&format!(
            "given a copy of the template {KE}, automatically at its start: the same machine byte for byte apart from its title ({} bytes of printer.json)",
            legacy.len()
        )) && history.contains("title: \"Ender-3 V3 KE\" (it was \"Creality printer, from cfg-now/printer.cfg\")"),
        "{history}"
    );
    // what its next start makes from the file is the same printer.json
    let c = checked(&m, &m.dir.join("cfg-now")).unwrap();
    let (mut d, mut g) = (c.out.description.clone(), c.out.guesses.clone());
    m.describe_rest(&mut d, &mut g);
    assert_eq!(d["name"], "Ender-3 V3 KE");
    d["name"] = json!("Creality printer, from cfg-now/printer.cfg");
    assert_eq!(serde_json::to_vec_pretty(&d).unwrap(), legacy);
    // once on its file, a start has nothing more to do
    assert!(adopt::at_start(&mut m).is_empty());
    assert_eq!(moves_of(&m).len(), 1);
}

#[test]
fn a_legacy_printer_whose_template_differs_is_given_the_nearest_file_as_a_draft() {
    // a KE whose printer.cfg SimpleAF replaced: its start's printer.json is not the template's (and the bare
    // configuration of this test's printer drafts to nothing nearer)
    let mut m = printer("auto-differs", "ender3-v3-ke", json!({"chips": "simulated"}));
    std::fs::write(m.dir.join("printer.json"), data("netlist", "ke-simpleaf.printer.json")).unwrap();
    let said = adopt::at_start(&mut m);
    assert!(adopted(&m.dir), "{said:?}");
    assert_eq!(said.len(), 1);
    assert!(
        said[0].starts_with(
            "hardware: at this start the printer was given its own hardware file (hardware.json, format 3), a copy of the template \
             creality/ender3-v3-ke - the nearest match, marked as a draft. It differs from the machine printer.cfg described in 3 \
             place(s): height: 243.0 now, 246.0 on the template; ...."
        ),
        "{}",
        said[0]
    );
    assert!(said[0].contains(" item(s) to look over: scribbler hw netlist-test-auto-differs review"), "{}", said[0]);
    // the file is a draft with each difference to look over; the record has them; the chip runs as it ran
    let v = jsonc::parse(&file(&m)).unwrap().value;
    assert!(review::is_draft(&v));
    assert_eq!(v["draft"]["undecided"].as_array().map(Vec::len), Some(3));
    assert_eq!(v["draft"]["undecided"][0]["what"], "printer.cfg describes this differently - height: 243.0 now, 246.0 on the template");
    let items = review::items(&file(&m)).unwrap();
    assert_eq!(items.iter().filter(|i| i.mark == "undecided").count(), 3);
    let moves = moves_of(&m);
    assert_eq!((moves[0]["identical"].as_bool(), moves[0]["differences"].as_array().map(Vec::len)), (Some(false), Some(3)));
    assert_eq!(run_of(&m), SIMULATED);
    let history = adopt::moves_said(&m).join("\n");
    assert!(
        history.contains(
            "given a copy of the template creality/ender3-v3-ke, automatically at its start - the nearest match (3 difference(s)):"
        ),
        "{history}"
    );
    // the printer.json it had is kept, and what the file makes is the template's machine
    assert_eq!(String::from_utf8(std::fs::read(m.dir.join(LEGACY_JSON)).unwrap()).unwrap(), data("netlist", "ke-simpleaf.printer.json"));
    // the differences in words, as `adopt --dry-run` and the Move to template dialog list them
    let has: Value = serde_json::from_str(&data("netlist", "ke-simpleaf.printer.json")).unwrap();
    let made: Value = serde_json::from_str(&data("netlist", "ke-stock.printer.json")).unwrap();
    assert_eq!(
        adopt::differences(&has, &made, adopt::NOW_AND_TEMPLATE),
        [
            "height: 243.0 now, 246.0 on the template",
            "gauge 1: {\"clock\": \"0:PA4\", \"data\": \"0:PC6\", \"x\": 0.0, \"y\": 0.0} on the template only",
            "gauge_per_mm: none now, 150000 on the template",
        ]
    );
    // a list of named items by name, a list of texts by what only one side has
    let a = json!({"mcus": [{"name": "mcu", "serial": "/dev/ttyS1"}, {"name": "nozzle_mcu", "serial": "/dev/ttyS2"}], "guesses": ["one", "two"]});
    let b = json!({"mcus": [{"name": "nozzle_mcu", "serial": "/dev/ttyS3"}, {"name": "mcu", "serial": "/dev/ttyS1"}], "guesses": ["one"]});
    assert_eq!(
        adopt::differences(&a, &b, ("then", "now")),
        ["chip \"nozzle_mcu\" serial: \"/dev/ttyS2\" then, \"/dev/ttyS3\" now", "assumption: \"two\" then only"]
    );
    // a list of unnamed items with one more on one side: that item, not every item after it shifted by one
    let fan = |d: &str| json!({"drive0": d, "tach": null});
    let a = json!({"fans": [fan("0:PA1"), fan("0:PA9"), fan("1:PB3"), fan("2:PB3")]});
    let b = json!({"fans": [fan("0:PA1"), fan("1:PB3"), fan("2:PB4")]});
    assert_eq!(
        adopt::differences(&a, &b, adopt::NOW_AND_TEMPLATE),
        ["fan 2: {\"drive0\": \"0:PA9\", \"tach\": null} now only", "fan 4 drive0: \"2:PB3\" now, \"2:PB4\" on the template"]
    );
    // a printer with fitted parts (machine.json "mods") is moved like any other
    let mut m = printer("auto-mods", "ender3-v3-ke", json!({}));
    m.meta["mods"] = json!({"neopixel": {}});
    m.save().unwrap();
    let said = adopt::at_start(&mut m);
    assert!(adopted(&m.dir) && said[0].contains("byte for byte"), "{said:?}");
    // a model without a template that is no printer of the user's own: it cannot be given a file, and is told how to make one
    let mut m = printer("auto-k2plus", "k2-plus", json!({}));
    let said = adopt::at_start(&mut m);
    assert!(!adopted(&m.dir) && said[0].contains("could not be given one") && said[0].contains("scribbler hw import"), "{said:?}");
}

/// A KE that follows a configuration of its own (the template differs from it): its start gives it a file drafted from
/// that configuration, its chips as its settings ran them (a chosen dictionary too). Put back as an earlier version's
/// `unadopt` left such a printer - printer.json, its format 1 machine file, its settings word for word - its next start
/// takes the kept file up again.
#[test]
fn a_move_put_back_by_an_earlier_version_is_taken_up_again_at_the_next_start() {
    use crate::simdict::tests::{made_up, program};
    let mut m = printer("undo", "ender3-v3-ke", json!({}));
    std::fs::create_dir_all(m.dir.join("cfg")).unwrap();
    std::fs::write(m.dir.join("cfg").join("printer.cfg"), "[mcu]\nserial: /dev/ttyS1\n[printer]\nkinematics: cartesian\n[stepper_x]\nstep_pin: PC2\ndir_pin: PB9\nmicrosteps: 16\nrotation_distance: 40\n\
                                                           [stepper_y]\nstep_pin: PB8\ndir_pin: PB7\nmicrosteps: 16\nrotation_distance: 40\n[stepper_z]\nstep_pin: PB6\ndir_pin: PB5\nmicrosteps: 16\nrotation_distance: 8\n\
                                                           [extruder]\nstep_pin: PB4\ndir_pin: PB3\nmicrosteps: 16\nrotation_distance: 7.53\nheater_pin: PA1\nsensor_pin: PC5\n[heater_bed]\nheater_pin: PB2\nsensor_pin: PC4\n").unwrap();
    // its chip simulated with the dictionary of a file of the user's choice, said in a way of its own (all emulated, this one simulated)
    let files = std::env::temp_dir().join(format!("scribbler-netlist-{}-undo-files", std::process::id()));
    let _ = std::fs::remove_dir_all(&files);
    std::fs::create_dir_all(&files).unwrap();
    let mine = files.join("klipper.hex");
    std::fs::write(&mine, program(&made_up("gd32f303xe", json!({}), &[], &[]))).unwrap();
    m.prepare_new().unwrap();
    m.set_settings(&json!({"chips": "emulated"})).unwrap();
    m.set_settings(&json!({"chip.mcu": {"run": "simulated", "dict": mine.display().to_string()}})).unwrap();
    let settings = stored_settings(&m);
    assert_eq!(
        (settings["chips"].as_str(), settings["chip.mcu"].as_str(), settings["chip.mcu.dict"].as_str()),
        (Some(EMULATED), Some(SIMULATED), Some("chip-dict/mcu/klipper.hex"))
    );
    // as an earlier version's start left it: printer.json from its configuration, and a format 1 machine file
    m.prepare_new().unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), "{\"format\": 1, \"boards\": [], \"parts\": []}\n").unwrap();
    let keep = [crate::hw::FILE, "printer.json"];
    let before: Vec<Vec<u8>> = keep.iter().map(|f| std::fs::read(m.dir.join(f)).unwrap()).collect();
    // the dry run lists what the move would change, and moves nothing
    let dry = adopt::adopt(&mut m, true).unwrap();
    assert!(!dry.switched && dry.identical && dry.drafted && !adopted(&m.dir), "{:?}", dry.lines);
    assert!(dry.lines.iter().any(|l| l.contains("its hardware file is drafted from its own printer.cfg instead")), "{:?}", dry.lines);
    assert_eq!(dry.lines.last().map(String::as_str), Some("dry run: nothing was changed"));
    for (f, bytes) in keep.iter().zip(&before) {
        assert_eq!(&std::fs::read(m.dir.join(f)).unwrap(), bytes, "{f}");
    }
    // the start moves it: the chip as it ran (with its dictionary) is in the file
    let said = adopt::at_start(&mut m);
    assert!(
        adopted(&m.dir)
            && said[0]
                .contains("drafted from its printer.cfg. It describes the same machine as before, byte for byte apart from its title."),
        "{said:?}"
    );
    assert!(file(&m).contains("\"run\": \"simulated\"") && file(&m).contains("\"dict\": \"chip-dict/mcu/klipper.hex\""), "{}", file(&m));
    assert_eq!(run::settings(&m)["chip.mcu.dict"], "chip-dict/mcu/klipper.hex");
    m.tidy_chip_dicts();
    assert!(m.dir.join("chip-dict/mcu/klipper.hex").is_file(), "the chosen dictionary's copy stays");
    let record = moves_of(&m);
    assert_eq!(
        (record[0]["how"].as_str(), record[0]["identical"].as_bool(), record[0]["drafted"].as_bool()),
        (Some("automatically at its start"), Some(true), Some(true))
    );
    assert_eq!(record[0]["settings"], json!({"chips": "emulated", "chip.mcu": "simulated", "chip.mcu.dict": "chip-dict/mcu/klipper.hex"}));
    // an earlier version's `unadopt` (removed since) put the files back as they were; the next start takes the kept file up
    let kept = file(&m);
    as_an_earlier_unadopt_left_it(&mut m);
    assert!(!adopted(&m.dir) && m.dir.join(KEPT).is_file());
    for (f, bytes) in keep.iter().zip(&before) {
        assert_eq!(&std::fs::read(m.dir.join(f)).unwrap(), bytes, "{f}");
    }
    assert_eq!(stored_settings(&m), settings);
    let history = adopt::moves_said(&m).join("\n");
    assert!(history.contains("its files put back as they were before, by hand"), "{history}");
    let said = adopt::at_start(&mut m);
    assert!(adopted(&m.dir) && moves_of(&m).len() == 3, "{said:?}");
    assert!(said[0].contains("the hardware file it had before (kept as hardware.format3.json), taken up again"), "{said:?}");
    assert_eq!(file(&m), kept);
    assert!(!m.dir.join(KEPT).exists());
    let _ = std::fs::remove_dir_all(&files);
}

/// The same on a real KE's configuration (as `adopt_unadopt_adopt_on_a_real_configuration`: SCRIBBLER_NETLIST_KE names
/// a KE printer's folder, its cfg/ and fw/ are copied, nothing is written there; `cargo test -- --ignored real_ke_moves`):
/// its start moves it by itself, byte for byte.
#[test]
#[ignore]
fn a_real_ke_moves_at_its_start_and_back_byte_for_byte() {
    let Some(ke) = std::env::var_os("SCRIBBLER_NETLIST_KE").map(std::path::PathBuf::from) else {
        eprintln!("SCRIBBLER_NETLIST_KE is not set: nothing to move");
        return;
    };
    let mut m = printer("real-moves", "ender3-v3-ke", json!({"chips": "simulated", "fast_heat": "off"}));
    std::fs::create_dir_all(m.dir.join("cfg")).unwrap();
    std::fs::remove_file(m.dir.join("fw").join(KE_FIRMWARE)).unwrap();
    for (folder, kind) in [("cfg", "cfg"), ("fw", "bin")] {
        for f in std::fs::read_dir(ke.join(folder)).unwrap().flatten().filter(|f| f.path().extension().is_some_and(|e| e == kind)) {
            std::fs::copy(f.path(), m.dir.join(folder).join(f.file_name())).unwrap();
        }
    }
    // a start: printer.json from printer.cfg, then the move
    m.prepare_new().unwrap();
    let legacy = std::fs::read(m.dir.join("printer.json")).unwrap();
    let said = adopt::at_start(&mut m);
    assert!(adopted(&m.dir) && said[0].starts_with("hardware: moved to its model's template"), "{said:?}");
    assert_eq!(run_of(&m), SIMULATED);
    // its next start from the file: the same printer.json
    std::fs::remove_file(m.dir.join("printer.json")).unwrap();
    m.prepare_new().unwrap();
    assert_eq!(std::fs::read(m.dir.join("printer.json")).unwrap(), legacy);
    eprintln!("moved, byte for byte: {} bytes of printer.json", legacy.len());
}

// ---- the Ender-5 Max: a Nebula Pad with three chip boards, the four gauges on a leveling board under the bed

const E5MAX: &str = "creality/ender5-max";

/// A folder as an Ender-5 Max's fw/: its chips' firmware by name (contents are not read) - the leveling board's is the
/// K1 bed board's, whose dictionary the simulated chip speaks by (models.json "fw_also").
pub(super) fn e5max_fw() -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-netlist-e5max-fw-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for name in ["mcu0_001_G32-mcu0_005_000.bin", "noz0_001_G30-noz0_005_000.bin", "bed0_110_G21-bed0_003_000.bin"] {
        std::fs::write(dir.join(name), b"").unwrap();
    }
    dir
}

#[test]
fn the_ender5_max_template_gives_cfg_rs_s_description_and_its_lights_and_the_bed_s_bottom() {
    // desc-e5max.json: what cfg.rs made of F004's printer.cfg, plus what only the template says - the status light's
    // three colours and the chamber light (four plain lamps on mainboard pins) and where the frame stops the bed.
    let out = lowered_with(&template_text(E5MAX, "Creality printer, from F004/printer.cfg"), Some(&cr10se_cfg()), &e5max_fw());
    assert_eq!(serde_json::to_string_pretty(&out.description).unwrap(), data("hw", "desc-e5max.json").trim_end());
    assert_eq!(adopt::template_for("ender5-max").map(|(id, _)| id).as_deref(), Some(E5MAX));
    // its guesses as cfg.rs says them (none for the leveling board: a new printer adopts the template), and the bed's bottom
    assert_eq!(
        out.guesses,
        [
            "where the frame's bottom stops the bed: the nozzle 407 mm over it",
            "heaters: 60 W hotend, 300 W bed",
            "4 gauges under the bed, at its corners in the order given; how stiff the bed is"
        ]
    );
}
