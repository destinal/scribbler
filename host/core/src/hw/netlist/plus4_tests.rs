//! The QIDI Plus 4's follow-ups: its filament width sensor, and what the import learned from its printer.cfg
//! (testdata/import/plus4-like.cfg: the sections that name hardware, with that printer's pins).

use super::draft::{draft, Options};
use super::{adopt, bridge, read_text, Defs};
use serde_json::{json, Value};

const PLUS4: &str = "qidi/plus4";
const PLUS4_CFG: &str = include_str!("../../testdata/import/plus4-like.cfg");

/// A folder as a Plus 4's fw/: its two chips' firmware, each only a data dictionary that says the chip (QIDI's
/// tool head runs an STM32F103 build, its mainboard an STM32F401 one), under the names the import and the
/// template look for.
fn fw(name: &str) -> std::path::PathBuf {
    let dir = std::env::temp_dir().join(format!("scribbler-plus4-fw-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let head = super::identity_tests::dict_only(json!({"MCU": "stm32f103xe"}));
    let main = super::identity_tests::dict_only(json!({"MCU": "stm32f401xc"}));
    for (f, bytes) in
        [("klipper-plus4-toolhead.bin", &head), ("mcu.bin", &head), ("klipper-plus4-mainboard.bin", &main), ("U_1.bin", &main)]
    {
        std::fs::write(dir.join(f), bytes).unwrap();
    }
    dir
}

/// The fixture drafted as `hw import` does: (the draft, the configuration as read, the firmware folder).
fn drafted(name: &str, model: Option<&str>) -> (super::draft::Draft, crate::cfg::Config, std::path::PathBuf) {
    let dir = std::env::temp_dir().join(format!("scribbler-plus4-cfg-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let cfg = dir.join("printer.cfg");
    std::fs::write(&cfg, PLUS4_CFG).unwrap();
    let fw = fw(name);
    let options = Options { model: model.and_then(crate::machine::model), fw: Some(fw.clone()), ..Options::default() };
    let d = draft(&cfg, &options).unwrap();
    let config = crate::cfg::read(&cfg);
    let _ = std::fs::remove_dir_all(&dir);
    (d, config, fw)
}

fn lowered(text: &str, fw: &std::path::Path, cfg: Option<&crate::cfg::Config>) -> Result<bridge::Output, Vec<String>> {
    let defs = Defs::library();
    let (m, _) = read_text(text, &defs).unwrap_or_else(|e| panic!("{e}"));
    bridge::lower(&m, &defs, Some(fw), cfg)
}

/// The template's machine, changed by `change` before it is written out.
fn template_with(change: impl Fn(&mut Value)) -> String {
    let (id, t) = adopt::template_for("qidi-plus4").unwrap();
    assert_eq!(id, PLUS4);
    let mut m = adopt::machine_from(&id, t, None);
    change(&mut m);
    adopt::text_of(&m, &[])
}

/// What Klipper's hall_filament_width_sensor.py makes of the two inputs (each read as a fraction of 4095, times
/// 10000) with the Plus 4's calibration: cal_dia 1.5 and 2.0 at raw 14397 and 15058.
fn klipper_diameter(adc1: i64, adc2: i64) -> f64 {
    let raw = (adc1 + adc2) as f64 / 4095.0 * 10000.0;
    1.5 + (2.0 - 1.5) / (15058.0 - 14397.0) * (raw - 14397.0)
}

/// The sensor's two outputs: analogue inputs of the tool head's chip (PA2, PA3: ADC channels 2 and 3) held where
/// the calibration puts 1.75 mm filament, and where it puts an empty sensor once the filament is out. Its filament
/// is the second the machine counts (the filament switch [fila] is the first): `control filament1=out`.
#[test]
fn the_filament_width_sensor_reads_as_its_calibration_says() {
    let fw = fw("hall");
    let out = lowered(&template_with(|_| {}), &fw, None).unwrap();
    let analog = &out.description["analog"];
    assert_eq!(
        analog,
        &json!([
            {"mcu": 0, "channel": 2, "value": 3015, "head": 1, "carried": 2542, "sense": 4, "name": "hall_filament_width_sensor adc1"},
            {"mcu": 0, "channel": 3, "value": 3016, "head": 1, "carried": 2542, "sense": 4, "name": "hall_filament_width_sensor adc2"}
        ])
    );
    // Klipper reads 1.75 mm with filament in it, and less than its min_diameter (0.3) without: run-out
    assert!((klipper_diameter(3015, 3016) - 1.75).abs() < 0.001, "{}", klipper_diameter(3015, 3016));
    assert!(klipper_diameter(2542, 2542).abs() < 0.01, "{}", klipper_diameter(2542, 2542));
    assert!(out.guesses.iter().any(|g| g.starts_with("the filament width sensor (filament_width): its two outputs read 3015 and 3016")));

    // another filament in it: the outputs follow the calibration's line
    let out = lowered(&template_with(|m| m["parts"]["filament_width"]["set"]["diameter"] = json!(1.6)), &fw, None).unwrap();
    let (a, b) = (out.description["analog"][0]["value"].as_i64().unwrap(), out.description["analog"][1]["value"].as_i64().unwrap());
    assert!((klipper_diameter(a, b) - 1.6).abs() < 0.002, "{a} {b}");
    // two calibration points the same: no diameter can be told from them
    let refused =
        lowered(&template_with(|m| m["parts"]["filament_width"]["set"]["raw_dia2"] = json!(14397)), &fw, None).err().unwrap_or_default();
    assert!(refused.iter().any(|r| r.starts_with("parts.filament_width.set: the two calibration points are the same")), "{refused:?}");
    let _ = std::fs::remove_dir_all(&fw);
}

/// QIDI's printer.cfg drafted with the model's hints: its own boards (the tool head's although its firmware is an
/// STM32F103 build and the board's chip a GD32F303), every part the template has, and lowered, what the template
/// lowers to - but for the heaters' watts, the maker's figures, which no printer.cfg holds.
#[test]
fn the_plus4_s_configuration_drafts_as_its_template() {
    let (d, config, fw) = drafted("as-template", Some("qidi-plus4"));
    let f = &d.file;
    let chips: Vec<(&str, &str, &str)> = f["draft"]["chips"]
        .as_array()
        .unwrap()
        .iter()
        .map(|c| (c["chip"].as_str().unwrap(), c["family"].as_str().unwrap(), c["board"].as_str().unwrap()))
        .collect();
    assert_eq!(chips, [("mcu", "stm32f103", "qidi/plus4-toolhead"), ("U_1", "stm32f401", "qidi/plus4-mainboard")]);
    assert_eq!(f["boards"]["host"]["is"], "qidi/plus4-rk3328");
    let p = &f["parts"];
    // the filament width sensor, with the configuration's calibration
    assert_eq!(p["hall_filament_width_sensor"]["is"], "filament/hall-width");
    assert_eq!(p["hall_filament_width_sensor"]["set"], json!({"raw_dia1": 14397, "raw_dia2": 15058, "empty": 0}));
    assert_eq!(p["hall_filament_width_sensor"]["mount"]["body"], "head");
    // the bed's contact sensors ([smart_effector]) and the inductive probe ([qdprobe]) where the probe section says
    assert_eq!((&p["smart_effector"]["is"], &p["smart_effector"]["mount"]["body"]), (&json!("probe/bed-contact"), &json!("bed")));
    assert_eq!((&p["qdprobe"]["is"], &p["qdprobe"]["mount"]), (&json!("probe/inductive"), &json!({"body": "head", "at": [25, 1.3]})));
    // the chamber heater's fan; the part fan with its speed signal
    assert_eq!((&p["chamber_fan"]["is"], &p["chamber_fan"]["mount"]["body"]), (&json!("fan/fan"), &json!("chamber")));
    assert_eq!((&p["cooling_fan"]["is"], &p["cooling_fan"]["set"]), (&json!("fan/fan-tach"), &json!({"ppr": 2, "paired": "configured"})));
    // the case light, named by the model (models.json "lamps")
    assert_eq!((&p["caselight"]["is"], &p["caselight"]["set"]), (&json!("led/lamp"), &json!({"group": "chamber light"})));
    // the two Z motors of [z_tilt], at its z_positions
    assert_eq!(
        f["mechanics"]["kinematics"]["z_motors"],
        json!([{"motor": "stepper_z", "at": [-17.5, 138.5]}, {"motor": "stepper_z1", "at": [335.7, 138.5]}])
    );
    // nothing left unread but the pin nothing says the use of
    let unread: Vec<&str> = f["draft"]["unread"].as_array().unwrap().iter().map(|u| u["section"].as_str().unwrap()).collect();
    assert_eq!(unread, ["output_pin ctlyd"]);

    let ours = lowered(&d.text, &fw, Some(&config)).unwrap().description;
    let theirs = lowered(&template_with(|_| {}), &fw, Some(&config)).unwrap().description;
    assert_eq!(super::draft::differences(&theirs, &ours), ["hotend", "bed", "heaters"]);
    let no_watts = |mut v: Value| {
        v["hotend"].as_object_mut().unwrap().remove("watts");
        v["bed"].as_object_mut().unwrap().remove("watts");
        v["heaters"][0].as_object_mut().unwrap().remove("watts");
        v
    };
    assert_eq!(no_watts(ours.clone()), no_watts(theirs));
    // the bed as big as the plate (not 320: the mesh's low X margin is the probe's offset)
    assert_eq!(ours["bed_size"], json!([305.0, 305.0]));
    // X and Y's TMC2240s on pins the firmware makes a bus of: drivers, found by their select pins
    assert_eq!((&ours["drivers"][0]["cs"], &ours["drivers"][0]["spi"]), (&json!("1:PD2"), &Value::Null));
    assert_eq!((&ours["drivers"][1]["cs"], &ours["drivers"][1]["spi"]), (&json!("1:PB9"), &Value::Null));
    // both Z motors at the configuration's 128 microsteps (the second was once taken at its part's 16)
    let steps: Vec<f64> = ours["z_motors"].as_array().unwrap().iter().map(|z| z["steps_per_mm"].as_f64().unwrap()).collect();
    assert_eq!(steps, [6400.0, 6400.0]);
    let _ = std::fs::remove_dir_all(&fw);
}

/// What the review shows of the Plus 4's draft: each calibration value of the width sensor with its own line of
/// printer.cfg (not the section's adc1 line), the part fan on the tool head (its chip is [mcu], the one that steps
/// the extruder) and the filament switch on the frame (it is on the mainboard's chip [mcu U_1]).
#[test]
fn the_plus4_s_review_points_at_the_right_lines_and_bodies() {
    let (d, _, fw) = drafted("review", Some("qidi-plus4"));
    let p = &d.file["parts"];
    assert_eq!((&p["cooling_fan"]["mount"]["body"], &p["cooling_fan"]["marks"]["mount"]), (&json!("head"), &json!("inferred")));
    assert_eq!((&p["fila"]["mount"]["body"], &p["fila"]["marks"]["mount"]), (&json!("frame"), &json!("inferred")));
    // the frame's fans on the mainboard stay on the frame
    assert_eq!(p["auxiliary_cooling_fan"]["mount"]["body"], "frame");
    let items = super::review::items(&d.text).unwrap();
    let from = |path: &str| items.iter().find(|i| i.path == path).and_then(|i| i.from.clone()).unwrap_or_default();
    assert_eq!(from("parts.hall_filament_width_sensor.raw_dia1"), "printer.cfg:25 [hall_filament_width_sensor] raw_dia1");
    assert_eq!(from("parts.hall_filament_width_sensor.raw_dia2"), "printer.cfg:26 [hall_filament_width_sensor] raw_dia2");
    // (what has no line of its own still shows its section's)
    assert_eq!(from("parts.hall_filament_width_sensor.empty"), "printer.cfg:21 [hall_filament_width_sensor] adc1");
    let _ = std::fs::remove_dir_all(&fw);
}

/// Without the model's hints the serial lines still tell the host board, and the mainboard is found by its pins.
/// (The tool head is not: its firmware says STM32F103 and the board's chip is a GD32F303 - only the model's own
/// board is taken across that.)
#[test]
fn the_plus4_s_host_board_is_told_by_its_serial_lines() {
    let (d, _, fw) = drafted("no-model", None);
    assert_eq!(d.file["boards"]["host"]["is"], "qidi/plus4-rk3328");
    let boards: Vec<&str> = d.file["draft"]["chips"].as_array().unwrap().iter().map(|c| c["board"].as_str().unwrap()).collect();
    assert_eq!(boards, ["generic/chip-stm32f103", "qidi/plus4-mainboard"]);
    let _ = std::fs::remove_dir_all(&fw);
}

/// Z motors: four at a gantry's corners or two, one at each side; any other count is refused by name.
#[test]
fn two_z_motors_or_four() {
    let fw = fw("z-count");
    let one = template_with(|m| {
        m["mechanics"]["kinematics"]["z_motors"].as_array_mut().unwrap().truncate(1);
    });
    let refused = lowered(&one, &fw, None).err().unwrap_or_default();
    assert!(refused.iter().any(|r| r.starts_with("mechanics.kinematics.z_motors: today's runtime has four Z motors")), "{refused:?}");
    let out = lowered(&template_with(|_| {}), &fw, None).unwrap();
    assert!(out.guesses.iter().any(|g| g == "two Z motors, one at each side; they start level with each other"));
    let _ = std::fs::remove_dir_all(&fw);
}

/// The config check of a hardware file's text against a configuration (printer.cfg only).
fn config_check(hardware: &str, printer_cfg: &str) -> super::lint::Report {
    let defs = Defs::library();
    let doc = crate::hw::netlist::jsonc::parse(hardware).unwrap();
    let (m, _) = read_text(hardware, &defs).unwrap_or_else(|e| panic!("{e}"));
    let files: indexmap::IndexMap<String, String> = [("printer.cfg".to_string(), printer_cfg.to_string())].into_iter().collect();
    super::lint::check(&m, &doc, &defs, &super::lint::ghosts(&doc, &defs), &super::lint::Cfg::read(&files), "a test")
}

/// The config check of the template against QIDI's configuration: the filament width sensor, the bed's contact
/// sensors, the inductive probe and the chamber heater's fan are checked like any part, and a pin or a polarity
/// changed in the configuration is named. The software SPI lines of the X and Y drivers and of the thermocouple
/// converter are their devices' buses (a MAX6675 has no input line: its spi_software_mosi_pin goes nowhere); a
/// converter's clock moved to another pin is named. (What stays "nothing there": [output_pin ctlyd].)
#[test]
fn the_plus4_s_configuration_checks_against_its_template() {
    let keys = |cfg: &str| -> Vec<String> {
        config_check(&template_with(|_| {}), cfg).findings.iter().filter(|f| !f.acked).map(|f| f.key.clone()).collect()
    };
    let stock = keys(PLUS4_CFG);
    assert_eq!(stock, ["nothing:output_pin/ctlyd.pin:U_1.PA14"]);
    let more = |cfg: String| -> Vec<String> { keys(&cfg).into_iter().filter(|k| !stock.contains(k)).collect() };
    assert_eq!(more(PLUS4_CFG.replace("adc2: PA3", "adc2: PA1")), ["wrong:hall_filament_width_sensor.adc2:mcu.PA1"]);
    let flipped = more(PLUS4_CFG.replace("pin: !PA10", "pin: PA10"));
    assert!(flipped.len() == 1 && flipped[0].contains("qdprobe"), "{flipped:?}");
    let flipped = more(PLUS4_CFG.replace("pin: U_1:PC1", "pin: !U_1:PC1"));
    assert!(flipped.len() == 1 && flipped[0].contains("smart_effector"), "{flipped:?}");
    let moved = more(PLUS4_CFG.replace("[chamber_fan chamber_fan]\npin: U_1:PA4", "[chamber_fan chamber_fan]\npin: U_1:PB15"));
    assert!(moved.len() == 1 && moved[0].contains("chamber_fan"), "{moved:?}");
    // a software SPI line: the converter's clock on another pin, a driver's bus on a chip without the driver
    assert_eq!(
        more(PLUS4_CFG.replace("spi_software_sclk_pin: PB13", "spi_software_sclk_pin: PB15")),
        ["wrong:extruder.spi_software_sclk_pin:mcu.PB15"]
    );
    let elsewhere = PLUS4_CFG.replace("cs_pin: U_1:PD2\nspi_software_sclk_pin: U_1:PA5", "cs_pin: U_1:PD2\nspi_software_sclk_pin: PB0");
    assert_eq!(more(elsewhere), ["nothing:tmc2240/stepper_x.spi_software_sclk_pin:mcu.PB0"]);
}
