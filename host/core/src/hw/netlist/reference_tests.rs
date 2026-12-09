//! Each printer template's own reference output: the printer.json it is lowered to, kept beside the tests
//! (src/testdata/templates/VENDOR-NAME.printer.json). A change to a template, to a board or part it uses, or to
//! the bridge that moves a template's machine shows here as a difference against the template's own history -
//! to be looked at, and accepted by writing the reference anew (and saying why in the commit):
//!
//!     SCRIBBLER_WRITE_REFERENCE=1 cargo test -p scribbler-core reference_output
//!
//! The references were first written when every template gave, byte for byte, what the old reading of the model's
//! stock printer.cfg (cfg.rs) gave - the last time that reading was the measure. From then on a template answers
//! to itself. What each is lowered with is in testdata/templates/inputs.json: the names of the chips' firmware
//! files and the firmware's own settings (microsteps, driver current), nothing of a vendor's.

use super::*;
use crate::hw::library;

fn folder() -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src/testdata/templates")
}

fn file_of(id: &str) -> String {
    format!("{}.printer.json", id.replace('/', "-"))
}

#[test]
fn every_template_gives_its_reference_output() {
    let inputs: Value = serde_json::from_str(&std::fs::read_to_string(folder().join("inputs.json")).unwrap()).unwrap();
    let write = std::env::var("SCRIBBLER_WRITE_REFERENCE").is_ok_and(|v| v == "1");
    let defs = Defs::library();
    let mut differ = Vec::new();
    let templates = library::list("printers");
    for (id, template) in &templates {
        let input = &inputs["templates"][id.as_str()];
        assert!(
            input.is_object(),
            "the template {id} has no line in testdata/templates/inputs.json: give it its chips' firmware file names (and the \
             firmware's microsteps), then SCRIBBLER_WRITE_REFERENCE=1 cargo test -p scribbler-core reference_output"
        );
        let fw = std::env::temp_dir().join(format!("scribbler-reference-fw-{}-{}", id.replace('/', "-"), std::process::id()));
        let _ = std::fs::remove_dir_all(&fw);
        std::fs::create_dir_all(&fw).unwrap();
        for name in input["fw"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            std::fs::write(fw.join(name), b"").unwrap();
        }
        let cfg = input["cfg"].as_str().map(|text| crate::cfg::parse(text, std::path::Path::new(".")));
        let text = adopt::text_of(&adopt::machine_from(id, template, None), &[]);
        let (m, issues) = read_text(&text, &defs).unwrap_or_else(|e| panic!("{id}: {e}"));
        assert!(issues.iter().all(|i| i.level != Level::Error), "{id}: {:?}", issues.iter().map(Issue::say).collect::<Vec<_>>());
        let out = bridge::lower(&m, &defs, Some(&fw), cfg.as_ref()).unwrap_or_else(|r| panic!("{id}: refused: {r:?}"));
        let _ = std::fs::remove_dir_all(&fw);
        // printer.json as a start writes it: the description, then what was guessed
        let mut d = out.description;
        d["guesses"] = json!(out.guesses);
        let made = format!("{}\n", serde_json::to_string_pretty(&d).unwrap());
        let path = folder().join(file_of(id));
        if write {
            std::fs::write(&path, &made).unwrap();
            continue;
        }
        let want = std::fs::read_to_string(&path).unwrap_or_else(|_| {
            panic!(
                "the template {id} has no reference output ({}): SCRIBBLER_WRITE_REFERENCE=1 cargo test -p scribbler-core reference_output",
                path.display()
            )
        });
        if made != want {
            let (has, makes): (Value, Value) = (serde_json::from_str(&want).unwrap(), serde_json::from_str(&made).unwrap());
            differ.push(format!("{id}:\n    {}", adopt::differences(&has, &makes, ("in its reference", "now")).join("\n    ")));
        }
    }
    assert!(
        differ.is_empty(),
        "these templates no longer give their reference output. If the change is meant: SCRIBBLER_WRITE_REFERENCE=1 cargo test -p \
         scribbler-core reference_output, and say why in the commit.\n{}",
        differ.join("\n")
    );
    // every reference is some template's
    let known: Vec<String> = templates.iter().map(|(id, _)| file_of(id)).collect();
    for f in std::fs::read_dir(folder()).unwrap().flatten() {
        let name = f.file_name().to_string_lossy().to_string();
        assert!(name == "inputs.json" || known.contains(&name), "testdata/templates/{name} is no template's reference");
    }
}

/// A single gauge's place says where it is: under the bed (the Ender-3 V3 SE's - `control bed_weight=` weighs on
/// it, printer_boards.c gauges_under_bed()) or, with no place (0, 0), in the tool head, where a weight on the bed
/// is nothing to it.
#[test]
fn a_single_gauge_under_the_bed_has_a_place_and_one_in_the_head_has_none() {
    let place = |id: &str| {
        let d: Value = serde_json::from_str(&std::fs::read_to_string(folder().join(file_of(id))).unwrap()).unwrap();
        let gauges = d["gauges"].as_array().unwrap().clone();
        assert_eq!(gauges.len(), 1, "{id}");
        (gauges[0]["x"].as_f64().unwrap(), gauges[0]["y"].as_f64().unwrap())
    };
    assert_eq!(place("creality/ender3-v3-se"), (20.0, 25.0));
    for head in ["creality/hi", "creality/k2", "creality/cr10-se"] {
        assert_eq!(place(head), (0.0, 0.0), "{head}");
    }
}
