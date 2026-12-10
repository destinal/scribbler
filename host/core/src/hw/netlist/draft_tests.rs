//! The import's tests that need no firmware: configurations of mainline Klipper's kind, written here or
//! in the repository already.

use super::draft::{draft, Options};
use serde_json::{json, Value};

fn in_dir(name: &str, text: &str) -> (std::path::PathBuf, std::path::PathBuf) {
    let dir = std::env::temp_dir().join(format!("scribbler-draft-test-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let cfg = dir.join("printer.cfg");
    std::fs::write(&cfg, text).unwrap();
    (dir, cfg)
}

const VORON: &str = include_str!("../../generic/voron24-octopus-ebb36.cfg");

fn drafted(name: &str, text: &str, pairs: &[(&str, &str)]) -> super::draft::Draft {
    let (dir, cfg) = in_dir(name, text);
    let pairs: Vec<(String, String)> = pairs.iter().map(|(k, v)| (k.to_string(), v.to_string())).collect();
    let d = draft(&cfg, &Options::from_pairs(&pairs).unwrap());
    let _ = std::fs::remove_dir_all(&dir);
    d.unwrap()
}

/// A printer.cfg written from a library board's own definition: its motor sockets, its first heater and
/// thermistor, its bed's. What the import must find its way back from.
fn config_of(board: &str) -> String {
    let def = crate::hw::library::board(board).unwrap();
    let pin = |text: &Value| text.as_str().unwrap().split_once('.').unwrap().1.to_string();
    let mut out = String::from("[mcu]\nserial: /dev/ttyS1\n\n[printer]\nkinematics: cartesian\nmax_velocity: 300\nmax_accel: 3000\n\n");
    let sockets: Vec<&Value> = def["connectors"].as_object().unwrap().values().filter(|c| c["type"] == "coils").collect();
    for (section, c) in ["stepper_x", "stepper_y", "stepper_z", "extruder"].iter().zip(&sockets) {
        let drv = &def["onboard"][c["from"].as_str().unwrap().split('.').next().unwrap()];
        out += &format!(
            "[{section}]\nstep_pin: {}\ndir_pin: {}\nenable_pin: !{}\nmicrosteps: 16\nrotation_distance: 40\n",
            pin(&drv["pins"]["step"]),
            pin(&drv["pins"]["dir"]),
            pin(&drv["pins"]["en"])
        );
        if *section == "extruder" {
            let c = &def["connectors"];
            out += &format!("nozzle_diameter: 0.4\nfilament_diameter: 1.75\nheater_pin: {}\nsensor_pin: {}\nsensor_type: EPCOS 100K B57560G104F\ncontrol: pid\npid_kp: 20\npid_ki: 1\npid_kd: 100\nmin_temp: 0\nmax_temp: 300\n\n", pin(&c["HEATER0"]["signals"]["gate"]), pin(&c["TH0"]["signals"]["signal"]));
        } else {
            out += "position_endstop: 0\nposition_max: 220\nendstop_pin: tmc2208_stepper:virtual_endstop\n\n";
        }
        if let Some(uart) = drv["pins"]["uart"].as_str() {
            out += &format!("[tmc2208 {section}]\nuart_pin: {}\nrun_current: 0.8\n\n", uart.split_once('.').unwrap().1);
        }
    }
    let c = &def["connectors"];
    out += &format!("[heater_bed]\nheater_pin: {}\nsensor_pin: {}\nsensor_type: EPCOS 100K B57560G104F\ncontrol: watermark\nmin_temp: 0\nmax_temp: 110\n", pin(&c["HEATER_BED"]["signals"]["gate"]), pin(&c["TH_BED"]["signals"]["signal"]));
    out
}

#[test]
fn a_config_of_a_library_board_s_pins_goes_back_onto_its_connectors() {
    let d = drafted("ke", &config_of("creality/ke-mainboard"), &[("chip.mcu", "gd32f303")]);
    let f = &d.file;
    assert_eq!(f["format"], 3);
    // (the KE's and the Ender-3 V3 SE's mainboards have these pins alike: both are said, the first by name taken)
    assert_eq!(f["boards"]["main"]["is"], "creality/e3v3se-mainboard", "{}", d.said.join("\n"));
    assert!(f["draft"]["chips"][0]["fit"].as_str().unwrap().contains("fit(s) as well: creality/ke-mainboard"));
    assert!(f["draft"]["undecided"]
        .as_array()
        .unwrap()
        .iter()
        .any(|u| u["what"].as_str().unwrap().contains("check that it is this printer's board")));
    // said to be the KE's, it is the KE's
    let ke = drafted("ke2", &config_of("creality/ke-mainboard"), &[("chip.mcu", "gd32f303"), ("board.mcu", "creality/ke-mainboard")]);
    assert_eq!(ke.file["boards"]["main"]["is"], "creality/ke-mainboard");
    assert_eq!(ke.file["parts"]["stepper_x"]["on"], "main.X_MOTOR");
    // the host: the library's boards with /dev/ttyS1, none of them certain
    assert!(f["boards"]["host"]["is"].is_string());
    assert_eq!(f["nets"][0]["join"][1], "main.HOST");
    // parts on connectors, not on pins
    assert_eq!(f["parts"]["stepper_x"]["on"], "main.X_MOTOR");
    assert_eq!(f["parts"]["stepper_x"]["drives"], "x");
    assert_eq!(f["parts"]["hotend"]["on"], "main.HEATER0");
    assert_eq!(f["parts"]["hotend_temp"]["on"], "main.TH0");
    assert_eq!(f["parts"]["hotend_temp"]["senses"], "hotend");
    assert_eq!(f["parts"]["bed_heater"]["cfg"], "heater_bed");
    // the score is said, with the runner-up
    let chip = &f["draft"]["chips"][0];
    assert_eq!(chip["family"], "gd32f303");
    assert!(chip["fit"].as_str().unwrap().contains("lines of the configuration are on its connectors"), "{chip}");
    assert!(chip["runner_up"].is_string(), "{chip}");
    // the marks: a heater's power is a guess, mm a turn and the travel are the firmware's configuration
    assert_eq!(f["parts"]["hotend"]["marks"]["watts"], "guessed");
    assert_eq!(f["mechanics"]["joints"]["x"]["marks"]["mm_per_rev"], "from-config");
    assert_eq!(f["mechanics"]["joints"]["x"]["mm_per_rev"], 40);
    assert_eq!(f["mechanics"]["bodies"]["bed"]["marks"]["size"], "inferred");
    // where each came from
    assert!(f["draft"]["lines"]["parts.stepper_x"].as_str().unwrap().starts_with("printer.cfg:"), "{}", f["draft"]["lines"]);
    // it reads, and the bridge lowers it to what cfg.rs reads of the same file
    assert_eq!(f["draft"]["not_carried"], json!([]), "{}", d.said.join("\n"));
    let (m, _) = super::read_text(&d.text, &super::Defs::library()).unwrap();
    assert!(m.part("stepper_x").unwrap().driver.is_some());
}

/// A board the library does not have: never the nearest by family (the audit's SKR Mini E3 on an EBB36). Its X
/// motor is wired as an SKR Mini E3 V3.0's - the driver at an address on its serial line - and nothing else is.
const UNKNOWN_BOARD: &str = "\
# a board of our own: STM32G0B1
[mcu]
serial: /dev/serial/by-id/usb-Klipper_stm32g0b1xx_0123456789ABCDEF01234567-if00

[printer]
kinematics: cartesian
max_velocity: 300
max_accel: 3000

[stepper_x]
step_pin: PB13
dir_pin: !PB12
enable_pin: !PB14
microsteps: 16
rotation_distance: 40
endstop_pin: ^PC0
position_endstop: 0
position_max: 235

[tmc2209 stepper_x]
uart_pin: PC11
tx_pin: PC10
uart_address: 0
run_current: 0.58

[stepper_y]
step_pin: PE1
dir_pin: !PE2
enable_pin: !PE3
microsteps: 16
rotation_distance: 40
endstop_pin: ^PD6
position_endstop: 0
position_max: 235

[stepper_z]
step_pin: PA8
dir_pin: PA9
enable_pin: !PA10
microsteps: 16
rotation_distance: 8
endstop_pin: ^PF2
position_endstop: 0
position_max: 250

[extruder]
step_pin: PB7
dir_pin: !PB8
enable_pin: !PB9
microsteps: 16
rotation_distance: 33.5
nozzle_diameter: 0.4
filament_diameter: 1.75
heater_pin: PA15
sensor_type: EPCOS 100K B57560G104F
sensor_pin: PA0
control: pid
pid_kp: 21.5
pid_ki: 1.0
pid_kd: 114
min_temp: 0
max_temp: 250

[heater_bed]
heater_pin: PD0
sensor_type: ATC Semitec 104GT-2
sensor_pin: PA1
control: watermark
min_temp: 0
max_temp: 130

[heater_fan heatbreak]
pin: PF0

[fan]
pin: PF1

[probe]
pin: ^PC14
z_offset: 1.5

[output_pin relay]
pin: PB5
";

#[test]
fn a_board_the_library_does_not_have_is_a_chip_with_parts_on_raw_pins() {
    let d = drafted("unknown", UNKNOWN_BOARD, &[]);
    let f = &d.file;
    // the family by the USB name, said to be inferred; the board only a chip, said with the nearest
    assert_eq!(f["boards"]["main"]["is"], "generic/chip-stm32g0b1");
    assert_ne!(f["boards"]["main"]["is"], "bigtreetech/ebb36-v1.2");
    let undecided: Vec<&str> = f["draft"]["undecided"].as_array().unwrap().iter().filter_map(|u| u["what"].as_str()).collect();
    assert!(undecided.iter().any(|u| u.contains("by its USB name")), "{undecided:#?}");
    assert!(undecided.iter().any(|u| u.contains("a board that is only a chip")), "{undecided:#?}");
    assert!(undecided.iter().any(|u| u.contains("the printer's own computer")), "{undecided:#?}");
    // the host's socket is not known: the net says the device
    assert_eq!(f["nets"][0]["join"], json!(["host", "main.HOST"]));
    assert!(f["nets"][0]["device"].as_str().unwrap().contains("usb-Klipper_stm32g0b1xx"));
    // a motor on raw pins, with its driver's lines and type
    let x = &f["parts"]["stepper_x"];
    assert_eq!(
        x["on"],
        json!({"step": "main.mcu.PB13", "dir": "main.mcu.PB12", "en": "main.mcu.PB14", "uart": "main.mcu.PC11", "uart_tx": "main.mcu.PC10"})
    );
    // (its driver's address on the serial line, as the configuration's uart_address has it)
    assert_eq!(x["driver"], json!({"is": "driver/tmc2209", "set": {"address": 0}}));
    assert_eq!(x["set"]["sense"], -1);
    assert_eq!(f["parts"]["x_stop"]["on"], "main.mcu.PC0");
    assert_eq!(f["parts"]["x_stop"]["marks"]["at"], "from-config");
    assert_eq!(f["parts"]["hotend_temp"]["on"], "main.mcu.PA0");
    // fans from their sections; where they are fixed is inferred
    assert_eq!(f["parts"]["heatbreak"]["is"], "fan/fan");
    assert_eq!(f["parts"]["heatbreak"]["cfg"], "heater_fan heatbreak");
    assert_eq!(f["parts"]["part_fan"]["marks"]["mount"], "inferred");
    // what became no part is listed with why, and the draft still reads
    let unread: Vec<(&str, &str)> =
        f["draft"]["unread"].as_array().unwrap().iter().map(|u| (u["section"].as_str().unwrap(), u["why"].as_str().unwrap())).collect();
    // the probe is a switch of no particular make, said to be a guess; triggered high as the configuration has its pin
    assert!(!unread.iter().any(|(s, _)| *s == "probe"), "{unread:#?}");
    assert_eq!(f["parts"]["probe"]["is"], "probe/switch");
    assert_eq!(f["parts"]["probe"]["marks"]["is"], "guessed");
    assert!(unread.iter().any(|(s, _)| *s == "output_pin relay"), "{unread:#?}");
    let (m, issues) = super::read_text(&d.text, &super::Defs::library()).unwrap();
    assert!(issues.iter().all(|i| i.level != super::Level::Error), "{issues:#?}");
    // and the bridge gives the motors' drivers on their bus, as cfg.rs reads them
    let out = super::bridge::lower(&m, &super::Defs::library(), None, None).unwrap();
    assert_eq!(out.description["drivers"][0], json!({"tx": "0:PC10", "rx": "0:PC11", "diag": null, "version": 33, "addr": 0}));
    assert_eq!(out.description["mcus"][0]["serial"], f["nets"][0]["device"]);
    assert_eq!(f["draft"]["not_carried"].as_array().unwrap().len(), 0, "{}", d.said.join("\n"));
    assert_eq!(out.description["probe"]["pin"], format!("0:{}", f["parts"]["probe"]["on"].as_str().unwrap().rsplit('.').next().unwrap()));
    assert!(f["mechanics"]["joints"]["z"]["frame_at"].is_null());
    // a Z homed by its driver's stall at its top: where the frame's bottom stops the bed is the z joint's frame_at,
    // a guess (cfg.rs's: 0.2 mm past where it homes), and the bridge gives what cfg.rs reads
    let stall = UNKNOWN_BOARD.replace(
        "endstop_pin: ^PF2\nposition_endstop: 0\nposition_max: 250",
        "endstop_pin: tmc2209_stepper_z:virtual_endstop\nposition_endstop: 250\nposition_max: 250",
    );
    let d = drafted("stall", &stall, &[]);
    let z = &d.file["mechanics"]["joints"]["z"];
    assert_eq!((z["frame_at"].as_f64(), &z["marks"]["frame_at"]), (Some(250.2), &json!("guessed")), "{z}");
    let (m, _) = super::read_text(&d.text, &super::Defs::library()).unwrap();
    assert_eq!(super::bridge::lower(&m, &super::Defs::library(), None, None).unwrap().description["z_stall_at"], json!(250.2));
    assert!(!d.file["draft"]["not_carried"].as_array().unwrap().iter().any(|n| n["key"] == "z_stall_at"), "{}", d.file["draft"]);
    // board.NAME= puts it on a library board all the same, the score said
    let forced = drafted("forced", UNKNOWN_BOARD, &[("board.mcu", "generic/chip-stm32g0b1"), ("board.host", "creality/nebula-pad")]);
    assert_eq!(forced.file["boards"]["host"]["is"], "creality/nebula-pad");
    assert!(forced.file["draft"]["chips"][0]["fit"].as_str().unwrap().starts_with("said"));
    // ... and on BTT's EBB36, which has its connectors now: said, with how little of this configuration is on them
    let ebb = drafted("ebb", UNKNOWN_BOARD, &[("board.mcu", "bigtreetech/ebb36-v1.2")]);
    assert_eq!(ebb.file["boards"]["main"]["is"], "bigtreetech/ebb36-v1.2");
    assert!(ebb.file["draft"]["chips"][0]["fit"].as_str().unwrap().starts_with("said (board.NAME=); 0 of "));
}

#[test]
fn a_chip_nothing_identifies_is_left_out_and_the_rest_is_drafted() {
    // the Voron: the Octopus by its USB name, the EBB36 on CAN left out with everything on it
    let d = drafted("voron", VORON, &[]);
    let f = &d.file;
    assert_eq!(f["boards"].as_object().unwrap().len(), 2, "{}", d.text);
    assert_eq!(f["draft"]["chips"][1]["chip"], "EBBCan");
    assert!(f["draft"]["chips"][1]["board"].is_null());
    assert!(f["draft"]["unread"]
        .as_array()
        .unwrap()
        .iter()
        .any(|u| u["section"] == "extruder" && u["why"].as_str().unwrap().contains("left out")));
    // four Z motors lift the gantry
    assert_eq!(f["mechanics"]["kinematics"]["z_motors"].as_array().unwrap().len(), 4);
    assert_eq!(f["parts"]["stepper_z1"]["drives"], "z");
    // sensorless X and Y: where the frame stops them is a guess
    assert_eq!(f["mechanics"]["joints"]["x"]["hard_stops"], true);
    assert_eq!(f["mechanics"]["joints"]["x"]["marks"]["range"], "guessed");
    // no chip at all can be told: still a draft, with nothing on it and the reason
    let none = drafted(
        "none",
        &UNKNOWN_BOARD
            .replace("usb-Klipper_stm32g0b1xx_0123456789ABCDEF01234567-if00", "usb-1a86_USB_Serial-if00")
            .replace("STM32G0B1", "something"),
        &[],
    );
    assert_eq!(none.file["parts"], json!({}));
    assert!(
        none.file["draft"]["undecided"].as_array().unwrap().iter().any(|u| u["what"].as_str().unwrap().contains("chip.mcu=FAMILY")),
        "{}",
        none.text
    );
    assert!(super::read_text(&none.text, &super::Defs::library()).is_ok());
    // a comment tells: inferred, and said
    let by_comment = drafted(
        "comment",
        &UNKNOWN_BOARD.replace("usb-Klipper_stm32g0b1xx_0123456789ABCDEF01234567-if00", "usb-1a86_USB_Serial-if00"),
        &[],
    );
    assert_eq!(by_comment.file["draft"]["chips"][0]["family"], "stm32g0b1");
    assert!(by_comment.file["draft"]["chips"][0]["family_by"].as_str().unwrap().contains("a comment at printer.cfg:1"));
    // a family the library has no chip file for is not invented
    let (dir, cfg) = in_dir("f402", UNKNOWN_BOARD);
    let e = draft(&cfg, &Options::from_pairs(&[("chip.mcu".to_string(), "stm32f402".to_string())]).unwrap()).unwrap_err();
    let _ = std::fs::remove_dir_all(&dir);
    assert!(e.to_string().contains("no chip file"), "{e}");
}

#[test]
fn a_draft_is_reviewed_confirmed_and_accepted_in_place() {
    use super::review;
    let d = drafted("review", UNKNOWN_BOARD, &[]);
    // a comment of the user's must survive everything below
    let text = d.text.replacen("\"parts\": {", "\"parts\": { // my own note", 1);
    // (this configuration is carried whole; a key that is not, as the import lists one)
    let carried = "\"not_carried\": []";
    assert!(text.contains(carried), "{text}");
    let text = text.replacen(
        carried,
        "\"not_carried\": [{\"key\": \"lcd\", \"what\": \"the display\", \"why\": \"the import has no rule for it yet\"}]",
        1,
    );
    let file = super::jsonc::parse(&text).unwrap().value;
    let line = review::status_line(&file).unwrap();
    assert!(line.starts_with("Draft: from printer.cfg, not reviewed ("), "{line}");
    let items = review::items(&text).unwrap();
    // least certain first: what is undecided, what was not read, then guessed, inferred, from-config
    let order: Vec<&str> = items.iter().map(|i| i.mark.as_str()).collect();
    let mut seen = order.clone();
    seen.dedup();
    assert_eq!(seen, vec!["undecided", "unread", "not_carried", "guessed", "inferred", "from-config"], "{order:?}");
    let watts = items.iter().find(|i| i.path == "parts.hotend.watts").unwrap();
    assert_eq!(watts.mark, "guessed");
    assert!(watts.line.is_some());
    assert!(watts.from.as_deref().unwrap().contains("[extruder]"), "{watts:?}");
    let turn = items.iter().find(|i| i.path == "mechanics.joints.x.mm_per_rev").unwrap();
    assert!(turn.from.as_deref().unwrap().ends_with("[stepper_x] rotation_distance"), "{turn:?}");
    // confirm by path: the mark goes, and its "marks" with it when it was the last
    let (text, said) = review::confirmed(&text, &["parts.hotend.watts".to_string()]).unwrap();
    assert!(said[0].starts_with("confirmed: parts.hotend.watts = 60"), "{said:?}");
    let v = super::jsonc::parse(&text).unwrap().value;
    assert!(v["parts"]["hotend"]["marks"].is_null());
    assert_eq!(v["parts"]["hotend"]["set"]["watts"], 60);
    // by number, and all of one mark
    let n = review::items(&text).unwrap().len();
    let (text, _) = review::confirmed(&text, &["1".to_string()]).unwrap();
    assert_eq!(review::items(&text).unwrap().len(), n - 1);
    let (text, _) = review::confirmed(&text, &["--all".to_string(), "from-config".to_string()]).unwrap();
    assert!(review::items(&text).unwrap().iter().all(|i| i.mark != "from-config"));
    assert!(review::confirmed(&text, &["--all".to_string(), "from-config".to_string()]).is_err());
    assert!(review::confirmed(&text, &["parts.nothing.watts".to_string()]).is_err());
    // a marked value changed by a command is settled
    let edited = review::edited(&text, "parts.bed_heater", "set.watts");
    assert!(super::jsonc::parse(&edited).unwrap().value["parts"]["bed_heater"]["marks"].is_null());
    assert_eq!(review::edited(&edited, "parts.bed_heater", "set.watts"), edited);
    // accept: no longer a draft; what is still marked stays marked
    let (text, said) = review::accepted(&edited).unwrap();
    assert!(said[0].starts_with("Accepted"), "{said:?}");
    let v = super::jsonc::parse(&text).unwrap().value;
    assert!(review::status_line(&v).is_none());
    assert!(!review::marks_of(&v).is_empty());
    assert!(text.contains("// my own note"));
    assert!(super::read_text(&text, &super::Defs::library()).is_ok());
    // everything confirmed at once
    let (all, said) = review::confirmed(&d.text, &["--all".to_string()]).unwrap();
    assert_eq!(said.last().unwrap(), "Nothing left to review. `accept` ends the draft.");
    assert_eq!(review::open_items(&super::jsonc::parse(&all).unwrap().value), 0);
    assert!(super::read_text(&all, &super::Defs::library()).is_ok());
}

#[test]
fn what_an_unknown_board_needs_of_the_format_is_checked() {
    let base = json!({
        "format": 3, "title": "t",
        "boards": {"host": {"is": "bigtreetech/cb1"}, "main": {"is": "generic/chip-stm32g0b1", "chips": {"mcu": {"name": "EBBCan"}}}},
        "nets": [{"join": ["host", "main.HOST"], "device": "/dev/ttyACM0"}],
        "parts": {"stepper_x": {"is": "motor/stepper", "on": {"step": "main.mcu.PB13", "dir": "main.mcu.PB12"}, "drives": "x"}},
        "mechanics": {"kinematics": {"type": "cartesian", "motors": {"x": "stepper_x"}}, "bodies": {}, "joints": {"x": {"mm_per_rev": 40}}}
    });
    let read = |v: &Value| super::read_text(&crate::jsonfmt::to_string(v), &super::Defs::library());
    let (m, _) = read(&base).unwrap();
    // a chip's name with capitals, its line's device from the net, a motor with a driver without a bus
    assert_eq!(m.chips[0].id, "EBBCan");
    assert_eq!(m.chips[0].serial.as_deref(), Some("/dev/ttyACM0"));
    assert_eq!(m.part("stepper_x").unwrap().driver.as_ref().unwrap().is, "driver/standalone");
    let fails = |change: &dyn Fn(&mut Value), with: &str| {
        let mut v = base.clone();
        change(&mut v);
        let e = read(&v).unwrap_err().to_string();
        assert!(e.contains(with), "{e}");
    };
    fails(&|v| v["parts"]["stepper_x"]["on"] = json!({"step": "main.mcu.PB13"}), "needs its driver's \"dir\" line");
    fails(&|v| v["parts"]["stepper_x"]["on"]["coil"] = json!("main.mcu.PB1"), "has no line \"coil\"");
    fails(&|v| v["parts"]["stepper_x"]["on"]["step"] = json!("main.mcu.PZ99"), "has no pin PZ99");
    fails(&|v| v["parts"]["stepper_x"]["driver"] = json!("fan/fan"), "is not a stepper driver of the library");
    fails(&|v| v["nets"][0]["join"][0] = json!("main"), "is not a host board");
    fails(&|v| v["nets"][0]["device"] = json!(""), "the device the line ends on");
    fails(&|v| v["nets"][0]["join"][1] = json!("main.NOPE"), "has no line to a host called NOPE");
}

/// What `create` decides for a new printer of each model, on this computer's stock configurations (the same list as
/// the import proof's): the description cfg.rs makes of the model's stock printer.cfg beside what the model's
/// template lowers to. A model whose line says a difference gets a drafted hardware file, not its template.
/// `SCRIBBLER_IMPORT_PROOF=FILE cargo test -- --ignored stock_configurations_against_their_templates --nocapture`;
/// with `SCRIBBLER_TEMPLATES_MATCH=model,model,...` the test fails when one of those models differs.
#[test]
#[ignore]
fn stock_configurations_against_their_templates() {
    use super::{adopt, bridge, read_text, Defs};
    let Some(list) = std::env::var_os("SCRIBBLER_IMPORT_PROOF") else {
        println!("SCRIBBLER_IMPORT_PROOF is not set: nothing compared");
        return;
    };
    let must: Vec<String> =
        std::env::var("SCRIBBLER_TEMPLATES_MATCH").map(|v| v.split(',').map(|m| m.trim().to_string()).collect()).unwrap_or_default();
    let defs = Defs::library();
    let mut failed: Vec<String> = Vec::new();
    println!("| model | the stock configuration's description against the template's |");
    println!("|---|---|");
    for line in std::fs::read_to_string(list).unwrap().lines() {
        let words: Vec<&str> = line.split('\t').collect();
        let [model, cfg, fw, ..] = words[..] else { continue };
        let (cfg, fw) = (std::path::Path::new(cfg), std::path::Path::new(fw));
        let said = (|| -> Result<String, String> {
            let (tid, template) = adopt::template_for(model).ok_or("no template")?;
            let hints = crate::machine::model(model).as_ref().map(crate::cfg::Hints::of_model).unwrap_or_default();
            let (has, _) = crate::cfg::describe_with(cfg, Some(fw), &hints).map_err(|e| format!("cfg.rs does not read it: {e:#}"))?;
            let (m, _) = read_text(&adopt::text_of(&adopt::machine_from(&tid, template, None), &[]), &defs).map_err(|e| e.to_string())?;
            let made = bridge::lower(&m, &defs, Some(fw), Some(&crate::cfg::read(cfg)))
                .map_err(|r| format!("the template does not lower here: {}", r.join("; ")))?
                .description;
            // (the boards behind a chip are put into its entry by a start, for both alike: machine.rs `prepare`)
            let (mut has, mut made) = (has, made);
            for d in [&mut has, &mut made] {
                for chip in d["mcus"].as_array_mut().into_iter().flatten() {
                    chip.as_object_mut().map(|c| c.remove("behind"));
                }
            }
            let diffs: Vec<String> = super::draft::differences(&has, &made)
                .into_iter()
                .map(|k| {
                    super::draft::first_difference(&k, has.get(&k).unwrap_or(&Value::Null), made.get(&k).unwrap_or(&Value::Null))
                        .unwrap_or(k)
                })
                .collect();
            Ok(if diffs.is_empty() { "the same machine".to_string() } else { diffs.join("; ") })
        })()
        .unwrap_or_else(|e| e);
        if must.iter().any(|m| m == model) && said != "the same machine" {
            failed.push(format!("{model}: {said}"));
        }
        println!("| {model} | {} |", said.replace('\n', " / ").chars().take(400).collect::<String>());
    }
    assert!(failed.is_empty(), "a new printer of these models would not get its template:\n{}", failed.join("\n"));
}

/// The proof against the templates, on this computer's stock configurations (firmware: never in the repository).
/// `SCRIBBLER_IMPORT_PROOF=FILE cargo test -- --ignored import_against_the_templates --nocapture`; FILE has a line a
/// model: model<TAB>printer.cfg<TAB>firmware folder. For each: the draft made of its stock printer.cfg with the
/// model's hints, lowered by the bridge, beside what the model's own template lowers to.
#[test]
#[ignore]
fn import_against_the_templates() {
    use super::{adopt, bridge, read_text, Defs};
    let Some(list) = std::env::var_os("SCRIBBLER_IMPORT_PROOF") else {
        println!("SCRIBBLER_IMPORT_PROOF is not set: nothing compared");
        return;
    };
    let defs = Defs::library();
    println!("| model | parts (template / draft / same type on the same pins) | boards | differences in the lowered description |");
    println!("|---|---|---|---|");
    for line in std::fs::read_to_string(list).unwrap().lines() {
        let words: Vec<&str> = line.split('\t').collect();
        let [model, cfg, fw, ..] = words[..] else { continue };
        let (cfg, fw) = (std::path::Path::new(cfg), std::path::Path::new(fw));
        let Some((tid, template)) = adopt::template_for(model) else {
            println!("| {model} | - | - | no template |");
            continue;
        };
        let options = Options { model: crate::machine::model(model), fw: Some(fw.to_path_buf()), ..Options::default() };
        let d = match draft(cfg, &options) {
            Ok(d) => d,
            Err(e) => {
                println!("| {model} | - | - | the import failed: {} |", e.to_string().replace('\n', " / "));
                continue;
            }
        };
        // (SCRIBBLER_IMPORT_PROOF_SHOW=MODEL: that model's draft, to look at)
        if std::env::var("SCRIBBLER_IMPORT_PROOF_SHOW").ok().as_deref() == Some(model) {
            println!("{}", d.text);
        }
        let config = crate::cfg::read(cfg);
        let lowered = |text: &str| -> Result<(super::Machine, Value), String> {
            let (m, _) = read_text(text, &defs).map_err(|e| e.to_string())?;
            let out = bridge::lower(&m, &defs, Some(fw), Some(&config)).map_err(|r| r.join("; "))?;
            Ok((m, out.description))
        };
        let ours = lowered(&d.text);
        let theirs = lowered(&adopt::text_of(&adopt::machine_from(&tid, template, None), &[]));
        let boards: Vec<String> = d.file["draft"]["chips"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|c| format!("{}: {}", c["chip"].as_str().unwrap_or("?"), c["board"].as_str().unwrap_or("left out")))
            .collect();
        match (ours, theirs) {
            (Ok((om, od)), Ok((tm, td))) => {
                let sig = |p: &super::Part| {
                    let mut pins: Vec<String> = p.signals.iter().map(|(s, pin)| format!("{s}={}", pin.text())).collect();
                    pins.sort();
                    (p.is.clone(), pins)
                };
                let same = tm.parts.iter().filter(|t| om.parts.iter().any(|o| sig(o) == sig(t))).count();
                let diffs: Vec<String> = super::draft::differences(&td, &od)
                    .into_iter()
                    .map(|k| {
                        super::draft::first_difference(&k, td.get(&k).unwrap_or(&Value::Null), od.get(&k).unwrap_or(&Value::Null))
                            .unwrap_or(k)
                    })
                    .collect();
                let exact = serde_json::to_string(&td).unwrap() == serde_json::to_string(&od).unwrap();
                println!(
                    "| {model} | {} / {} / {same} | {} | {} |",
                    tm.parts.len(),
                    om.parts.len(),
                    boards.join(", "),
                    if !diffs.is_empty() {
                        diffs.join("; ")
                    } else if exact {
                        "none: byte for byte".to_string()
                    } else {
                        // equal as the simulator reads them; said where the bytes differ
                        let keys: Vec<String> = td
                            .as_object()
                            .into_iter()
                            .flatten()
                            .filter(|(k, v)| {
                                serde_json::to_string(v).ok() != od.get(k.as_str()).and_then(|o| serde_json::to_string(o).ok())
                            })
                            .map(|(k, v)| {
                                format!("{k}: {} against {}", v, od.get(k.as_str()).unwrap_or(&Value::Null)).chars().take(160).collect()
                            })
                            .collect();
                        format!("none in the machine; the bytes differ in {}", keys.join("; "))
                    }
                );
            }
            (Err(e), _) => println!("| {model} | - | {} | the draft does not lower: {} |", boards.join(", "), e.replace('\n', " / ")),
            (_, Err(e)) => println!("| {model} | - | - | the template does not lower here: {} |", e.replace('\n', " / ")),
        }
    }
}

/// A thermistor that printer.cfg names by a type of Klipper's: the library's part of that type where it has one (the
/// ATC Semitec 104GT-2 of mainline Klipper's SKR Mini E3 configurations); where it has none, the nearest by name,
/// marked guessed and said in the draft's undecided list with its printer.cfg line - not quietly an NTC 100k.
#[test]
fn a_thermistor_type_the_library_lacks_is_said_not_swapped_quietly() {
    let text =
        config_of("creality/ke-mainboard").replacen("sensor_type: EPCOS 100K B57560G104F", "sensor_type: ATC Semitec 104GT-2", 1).replace(
            "sensor_type: EPCOS 100K B57560G104F\ncontrol: watermark",
            "sensor_type: Honeywell 100K 135-104LAG-J01\ncontrol: watermark",
        );
    let d = drafted("thermistors", &text, &[("chip.mcu", "gd32f303"), ("board.mcu", "creality/ke-mainboard")]);
    let p = &d.file["parts"];
    assert_eq!((&p["hotend_temp"]["is"], &p["hotend_temp"]["marks"]["is"]), (&json!("thermistor/semitec-104gt2"), &Value::Null));
    assert_eq!((&p["bed_temp"]["is"], &p["bed_temp"]["marks"]["is"]), (&json!("thermistor/ntc-100k"), &json!("guessed")));
    let said: Vec<&str> = d.file["draft"]["undecided"]
        .as_array()
        .unwrap()
        .iter()
        .filter_map(|u| u["what"].as_str())
        .filter(|w| w.contains("sensor_type"))
        .collect();
    assert_eq!(said.len(), 1, "{said:?}");
    assert!(said[0].starts_with("[heater_bed] sensor_type \"Honeywell 100K 135-104LAG-J01\": the library has no part of this type, so bed_temp is a thermistor/ntc-100k"), "{}", said[0]);
    let items = super::review::items(&d.text).unwrap();
    assert!(
        items.iter().any(|i| i.mark == "undecided" && i.from.as_deref().is_some_and(|f| f.ends_with("[heater_bed] sensor_type"))),
        "{items:#?}"
    );
    // the 104NT-4 too; a table of the configuration's own is not asked about
    let own = format!("{}\n[thermistor my_bed]\ntemperature1: 25\nresistance1: 100000\ntemperature2: 150\nresistance2: 1770\ntemperature3: 250\nresistance3: 230\n", config_of("creality/ke-mainboard"))
        .replacen("sensor_type: EPCOS 100K B57560G104F", "sensor_type: ATC Semitec 104NT-4-R025H42G", 1)
        .replace("sensor_type: EPCOS 100K B57560G104F\ncontrol: watermark", "sensor_type: my_bed\ncontrol: watermark");
    let d = drafted("thermistors-own", &own, &[("chip.mcu", "gd32f303"), ("board.mcu", "creality/ke-mainboard")]);
    assert_eq!(d.file["parts"]["hotend_temp"]["is"], "thermistor/semitec-104nt4");
    assert_eq!(d.file["parts"]["bed_temp"]["is"], "thermistor/table");
    assert!(!d.file["draft"]["undecided"].to_string().contains("sensor_type"), "{}", d.file["draft"]["undecided"]);
}

/// A further heater ([heater_generic]) with its thermistor, and the fans of the chamber - one section on two pins.
#[test]
fn a_chamber_heater_and_the_chamber_s_fans_become_parts() {
    let text = format!(
        "{UNKNOWN_BOARD}\n[heater_generic chamber_heater]\nheater_pin: PD2\nsensor_type: Generic 3950\nsensor_pin: PA4\ncontrol: watermark\n\
         min_temp: 0\nmax_temp: 70\n\n[multi_pin exhaust]\npins: PD3, !PD4\n\n[temperature_fan chamber_fan]\npin: multi_pin: exhaust\n\
         sensor_type: Generic 3950\nsensor_pin: PA5\ncontrol: watermark\nmin_temp: 0\nmax_temp: 70\ntarget_temp: 40\n"
    );
    let d = drafted("chamber", &text, &[]);
    let p = &d.file["parts"];
    assert_eq!(p["chamber_heater"]["is"], "heater/generic", "{}", d.text);
    assert_eq!(p["chamber_heater"]["on"], "main.mcu.PD2");
    assert_eq!((&p["chamber_heater"]["mount"]["body"], &p["chamber_heater"]["set"]["role"]), (&json!("chamber"), &json!("chamber")));
    assert_eq!(p["chamber_heater"]["cfg"], "heater_generic chamber_heater");
    assert_eq!(p["chamber_heater_temp"]["is"], "thermistor/generic-3950");
    assert_eq!((&p["chamber_heater_temp"]["on"], &p["chamber_heater_temp"]["senses"]), (&json!("main.mcu.PA4"), &json!("chamber_heater")));
    for (id, pin) in [("chamber_fan", "main.mcu.PD3"), ("chamber_fan_2", "main.mcu.PD4")] {
        assert_eq!((&p[id]["is"], &p[id]["on"], &p[id]["mount"]["body"]), (&json!("fan/fan"), &json!(pin), &json!("chamber")), "{id}");
        assert_eq!(p[id]["cfg"], "temperature_fan chamber_fan");
    }
    // "!PD4": on a raw pin the part itself says the line is on when low; a connector's part may not
    assert_eq!((&p["chamber_fan_2"]["line"], &p["chamber_fan"]["line"]), (&json!({"active": "low"}), &Value::Null));
    let on_a_connector = r#"{"format": 3, "boards": {"host": {"is": "creality/nebula-pad"}, "main": {"is": "creality/ke-mainboard"}},
        "nets": [{"join": ["host.UART1", "main.HOST"]}], "mechanics": {},
        "parts": {"fan": {"is": "fan/fan", "on": "main.FAN_BOARD", "line": {"active": "low"}}}}"#;
    let said = super::read_text(on_a_connector, &super::Defs::library())
        .map(|(_, i)| i.iter().map(|i| i.say()).collect::<Vec<_>>().join("\n"))
        .unwrap_or_else(|e| format!("{e:#}"));
    assert!(said.contains("is for a part on one raw pin"), "{said}");
    // both are in the lowered description as printer.cfg's reading has them: nothing of them is "not carried"
    let not: Vec<&str> = d.file["draft"]["not_carried"].as_array().unwrap().iter().filter_map(|n| n["key"].as_str()).collect();
    assert!(!not.contains(&"heaters") && !not.contains(&"chamber_fans"), "{:#}", d.file["draft"]["not_carried"]);
}

#[test]
fn an_adxl345_on_klipper_s_linux_process_goes_into_the_pi_s_spi0() {
    // Klipper's docs: [mcu rpi] on /tmp/klipper_host_mcu, [adxl345] cs_pin: rpi:None (spi_bus left out: spidev0.0)
    let host = "\n[mcu rpi]\nserial: /tmp/klipper_host_mcu\n\n[adxl345]\ncs_pin: rpi:None\naxes_map: x,-y,z\n\n\
                [resonance_tester]\naccel_chip: adxl345\nprobe_points: 100, 100, 20\n";
    let text = config_of("creality/ke-mainboard") + host;
    let d = drafted("pi-adxl", &text, &[("chip.mcu", "gd32f303"), ("board.host", "raspberrypi/pi3b")]);
    let a = &d.file["parts"]["adxl345"];
    assert_eq!((&a["is"], &a["on"], &a["set"]["axes_map"]), (&json!("accel/adxl345-spi"), &json!("host.SPI0"), &json!("x,-y,z")), "{a:#}");
    let unread: Vec<&str> = d.file["draft"]["unread"].as_array().unwrap().iter().filter_map(|u| u["section"].as_str()).collect();
    let not: Vec<&str> = d.file["draft"]["not_carried"].as_array().unwrap().iter().filter_map(|n| n["key"].as_str()).collect();
    assert!(!unread.contains(&"adxl345") && !not.contains(&"accels"), "{unread:?} {not:?}");
    // lowered: on a pin of the computer, which its emulator has (qemu/hw/arm/host_accel.c.inc)
    let (m, issues) = super::read_text(&d.text, &super::Defs::library()).unwrap();
    assert!(issues.iter().all(|i| i.level != super::Level::Error), "{issues:#?}");
    let out = super::bridge::lower(&m, &super::Defs::library(), None, None).unwrap();
    assert_eq!(out.description["accels"], json!([{"type": "adxl345", "cs": "host:gpio8", "bus": 0, "map": [1, -2, 3], "feels": "xy"}]));
    assert!(out.description.get("accel_spi").is_none());
    // on another bus of the process, which the Pi's board has no connector for: said, not placed
    let other = text.replace("cs_pin: rpi:None\n", "cs_pin: rpi:None\nspi_bus: spidev1.0\n");
    let d = drafted("pi-adxl-bus1", &other, &[("chip.mcu", "gd32f303"), ("board.host", "raspberrypi/pi3b")]);
    assert!(d.file["parts"].get("adxl345").is_none());
    let why = d.file["draft"]["unread"].as_array().unwrap().iter().find(|u| u["section"] == "adxl345").map(|u| u["why"].clone());
    assert!(why.as_ref().and_then(Value::as_str).is_some_and(|w| w.contains("spidev1.0")), "{why:?}");
}
