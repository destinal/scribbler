//! The schema files are the reader's own key lists written out; every shipped library file and
//! template keeps to them; the page for people names every key.

use super::*;
use crate::hw::library;

fn folder() -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("schema")
}

/// `SCRIBBLER_WRITE_SCHEMA=1 cargo test -p scribbler-core schema` writes the files anew.
#[test]
fn the_schema_files_are_the_reader_s_key_lists() {
    for (name, schema) in files() {
        let path = folder().join(name);
        let want = crate::jsonfmt::to_string(&schema);
        if std::env::var("SCRIBBLER_WRITE_SCHEMA").is_ok() {
            std::fs::create_dir_all(folder()).unwrap();
            std::fs::write(&path, &want).unwrap();
        }
        let have = std::fs::read_to_string(&path).unwrap_or_default().replace("\r\n", "\n");
        assert!(
            have == want,
            "{} is not what host/core/src/hw/netlist/schema.rs says: write it anew with SCRIBBLER_WRITE_SCHEMA=1 cargo test -p scribbler-core schema",
            path.display()
        );
    }
}

fn found(schema: &Value, v: &Value) -> Vec<String> {
    let mut out = Vec::new();
    check(schema, v, "", &mut out);
    out.into_iter().map(|f| format!("{}: {}", f.path, f.what)).collect()
}

#[test]
fn every_library_file_keeps_to_its_schema() {
    // (the files as they are on disk are validated against the schema FILES, as an editor would)
    let mut wrong = Vec::new();
    let mut seen = 0;
    for (kind, file) in [("chips", "chip"), ("boards", "board"), ("devices", "device"), ("kits", "kit"), ("printers", "printer")] {
        let schema: Value = serde_json::from_str(&std::fs::read_to_string(folder().join(format!("{file}.schema.json"))).unwrap()).unwrap();
        assert!(Some(&schema["properties"]) == of_kind(kind).as_ref().map(|s| &s["properties"]), "{file}.schema.json is not the reader's");
        for (id, def) in library::list(kind) {
            seen += 1;
            wrong.extend(found(&schema, def).into_iter().map(|f| format!("{kind}/{id}: {f}")));
        }
    }
    assert!(seen > 150, "{seen} library files only");
    assert!(wrong.is_empty(), "{} finding(s):\n{}", wrong.len(), wrong.join("\n"));
}

#[test]
fn a_file_s_own_schema_key_is_read_past_and_a_wrong_key_is_named() {
    let h = hardware(true);
    let ok = json!({"$schema": format!("{BASE}hardware.schema.json"), "format": 3, "boards": {}, "mechanics": {}});
    assert_eq!(found(&h, &ok), Vec::<String>::new());
    let v = json!({"format": 3, "boards": {"main": {"is": "x", "chip": {}}}, "mechanics": {"bodies": {"bed": {"colour": "red", "size": [1, "a"]}}},
                   "parts": {"a": {"is": "x", "drive": "x", "shared": "yes", "mount": {"at": 3}}}, "nets": [{"join": ["a.B"]}]});
    assert_eq!(
        found(&h, &v),
        [
            "boards.main.chip: \"chip\" is not a key of a board (did you mean chips?)",
            "mechanics.bodies.bed.colour: \"colour\" is not a key of a body (it has: size, plate, marks, note)",
            "mechanics.bodies.bed.size[1]: \"a\" is not a number",
            "parts.a.drive: \"drive\" is not a key of a part (did you mean drives?)",
            "parts.a.shared: \"yes\" is not true or false",
            "parts.a.mount.at: 3 is not a list ([ ... ])",
            "nets[0].join: [\"a.B\"] is not a list of 2 texts",
        ]
    );
    assert_eq!(
        found(&h, &json!({"boards": {}})),
        [
            "no \"format\": The format of the file. Always 3.",
            "no \"mechanics\": What moves: bodies, joints, tools, and which motor moves which axis."
        ]
        .map(|s| format!(": {s}"))
    );
}

/// Every key the hardware schema has is on the page for people, as `key` in a table.
#[test]
fn the_page_names_every_key_of_the_file() {
    let page = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../docs/hardware-file.md");
    let Ok(text) = std::fs::read_to_string(&page) else {
        // (a source package without the docs folder)
        return;
    };
    fn keys(s: &Value, out: &mut Vec<String>) {
        for (k, x) in s["properties"].as_object().into_iter().flatten() {
            out.push(k.clone());
            keys(x, out);
        }
        for sub in [&s["additionalProperties"], &s["items"]] {
            if sub.is_object() {
                keys(sub, out);
            }
        }
        for alt in s["anyOf"].as_array().into_iter().flatten() {
            keys(alt, out);
        }
    }
    let mut missing = Vec::new();
    for (name, schema) in files() {
        let mut all = Vec::new();
        keys(&schema, &mut all);
        all.sort();
        all.dedup();
        missing.extend(all.into_iter().filter(|k| !text.contains(&format!("`{k}`"))).map(|k| format!("{name}: {k}")));
    }
    assert!(missing.is_empty(), "docs/hardware-file.md does not name these keys:\n{}", missing.join("\n"));
}
