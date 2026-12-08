//! The parts library: every file listed, valid, and its look-ups.

use super::*;
use serde_json::json;

#[test]
fn library_files_listed() {
    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("parts");
    fn walk(d: &std::path::Path, root: &std::path::Path, out: &mut Vec<String>) {
        for e in std::fs::read_dir(d).unwrap().flatten() {
            let p = e.path();
            if p.is_dir() {
                walk(&p, root, out);
            } else if p.extension().is_some_and(|x| x == "json") {
                out.push(p.strip_prefix(root).unwrap().to_string_lossy().replace('\\', "/"));
            }
        }
    }
    let mut on_disk = Vec::new();
    walk(&root, &root, &mut on_disk);
    on_disk.sort();
    let mut listed: Vec<String> = library::library().files.keys().map(|k| format!("{k}.json")).collect();
    listed.sort();
    assert_eq!(on_disk, listed, "host/core/src/hw/library_files.rs must list every file of host/core/parts");
}

#[test]
fn library_is_valid() {
    let errors = library::validate_all();
    assert!(errors.is_empty(), "{errors:#?}");
}

#[test]
fn library_validation_finds_mistakes() {
    let bad = json!({"schema": "board", "id": "x/y", "name": "Y", "chips": [{"id": "mcu", "family": "gd32f303"}],
                     "pins": {"PZ1": {}}, "connectors": {"A": {"pins": {"s": "PH3"}}}, "sources": ["here"]});
    let e = library::validate("boards/x/z.json", &bad);
    assert!(e.iter().any(|e| e.contains("\"id\" must be")), "{e:?}");
    assert!(e.iter().any(|e| e.contains("PZ1")), "{e:?}");
    assert!(e.iter().any(|e| e.contains("PH3")), "{e:?}");
    let dev = json!({"schema": "device", "id": "fan/x", "kind": "fan", "name": "X", "machine_kinds": ["fan"], "pins": {"a": {"dir": "sideways"}}, "sources": []});
    let e = library::validate("devices/fan/x.json", &dev);
    assert!(e.iter().any(|e| e.contains("sources")) && e.iter().any(|e| e.contains("dir")), "{e:?}");
}

#[test]
fn analogue_inputs_by_pin() {
    assert_eq!(library::adc_channel("gd32f303", "PC5"), Some(15));
    assert_eq!(library::adc_pin("gd32f303", 8).as_deref(), Some("PB0"));
    // the GD32H737's three converters (cfg.rs H737_ADC)
    assert_eq!(library::adc_channel("gd32h737", "PC2"), Some(64));
    assert_eq!(library::adc_channel("gd32h737", "PA0"), Some(16));
    assert!(library::chip_has_pin("gd32h737", "PJ4"));
    assert!(!library::chip_has_pin("gd32e230", "PD2"));
    assert!(library::chip_has_pin("at32f415", "PF4"));
    // the Creator 5's Nations chips: an N32G455's four converters (cfg.rs N32G455_ADC), its ports A to E and the
    // eBoard firmware's virtual PG0; an N32G430's ports C and D with only some of their pins
    assert_eq!(library::adc_channel("n32g455", "PA4"), Some(33));
    assert_eq!(library::adc_channel("n32g455", "PB11"), Some(65));
    assert_eq!(library::adc_channel("n32g455", "PD9"), Some(109));
    assert_eq!(library::adc_channel("n32g455", "PA8"), None);
    assert!(library::chip_has_pin("n32g455", "PE15") && library::chip_has_pin("n32g455", "PG0"));
    assert!(!library::chip_has_pin("n32g455", "PF2"));
    assert!(
        library::chip_has_pin("n32g430", "PC14") && library::chip_has_pin("n32g430", "PD0") && library::chip_has_pin("n32g430", "PB15")
    );
    assert!(
        !library::chip_has_pin("n32g430", "PC5") && !library::chip_has_pin("n32g430", "PD2") && !library::chip_has_pin("n32g430", "PE0")
    );
}

#[test]
fn labels_of_a_board_resolve() {
    assert_eq!(library::label_pin("generic/klipper-can-toolhead", "mcu", "TH0").as_deref(), Some("PA0"));
    assert_eq!(library::label_pin("generic/klipper-can-toolhead", "mcu", "CAN.rx").as_deref(), Some("PB8"));
    assert_eq!(library::label_pin("generic/klipper-can-toolhead", "mcu", "CAN"), None);
}
