//! The hardware update (`update.rs`): printers made before a library improvement are offered it, take it only when
//! asked, keep their users' edits, and can go back.

use super::tests::{k2_fw, printer};
use super::*;
use crate::hw::library;
use crate::machine::Machine as Printer;

const KE: &str = "creality/ender3-v3-ke";
const PAD: &str = "creality/nebula-pad";
const K2: &str = "creality/k2";

fn file(m: &Printer) -> String {
    std::fs::read_to_string(m.dir.join(crate::hw::FILE)).unwrap()
}

fn at(m: &Printer, path: &str) -> Value {
    jsonc::at(&jsonc::parse(&file(m)).unwrap().value, path).clone()
}

/// A printer of `model` whose file and lock are as `template` (an older revision of the library's) made them, with
/// `boards` older in its lock too: (board id, its old definition).
fn made_before(
    name: &str,
    model: &str,
    id: &str,
    template: &Value,
    boards: &[(&str, &Value)],
    change: &dyn Fn(String) -> String,
) -> Printer {
    let m = printer(name, model, json!({}));
    let text = change(adopt::text_of(&adopt::machine_from(id, template, Some(name)), &["your own comment".to_string()]));
    let mut defs = Defs::library();
    for (b, d) in boards {
        defs.locked.insert(format!("boards/{b}"), (*d).clone());
    }
    let (read, _) = read_text(&text, &defs).unwrap();
    let mut lock = defs.lock(&read.uses);
    lock["definitions"][format!("printers/{id}")] = json!({"rev": template["rev"], "definition": template});
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    run::save(&m.dir, &text).unwrap();
    m
}

/// The KE and its Nebula Pad as they were before the pad's accelerometer (template rev 1, pad rev 1).
fn old_ke() -> (Value, Value) {
    let mut t = library::get("printers", KE).unwrap().clone();
    t["rev"] = json!(1);
    t["machine"]["parts"].as_object_mut().unwrap().shift_remove("pad_accel");
    let mut pad = library::get("boards", PAD).unwrap().clone();
    pad["rev"] = json!(1);
    pad["connectors"].as_object_mut().unwrap().shift_remove("SPI2");
    (t, pad)
}

#[test]
fn an_old_ke_is_offered_its_accelerometer_and_gets_it_in_one_update_with_the_user_s_edits_kept() {
    let (t, pad) = old_ke();
    // the user made the hot end's heater stronger and wrote a comment of his own
    let m = made_before("upd-ke", "ender3-v3-ke", KE, &t, &[(PAD, &pad)], &|s| s.replacen("\"watts\": 60", "\"watts\": 70", 1));
    let before = file(&m);
    let accels = |m: &Printer| compile(&m.dir, &m.dir.join("cfg-now")).unwrap().out.description["accels"].as_array().map_or(0, Vec::len);
    assert_eq!(accels(&m), 0);
    // offered: the board first, then the template, each in the library's words
    let p = update::plan(&m.dir);
    assert_eq!(
        p.items.iter().map(|i| (i.kind, i.key.as_str())).collect::<Vec<_>>(),
        [("board", "boards.host"), ("template", "printers/creality/ender3-v3-ke")]
    );
    assert_eq!(
        p.plain(),
        [
            "Accelerometer socket: the pad's SPI line for the ADXL345 is now there, so the sensor can answer",
            "Accelerometer: the ADXL345 on the Nebula Pad is now fitted and answers, so input shaping and the screen's vibration test work"
        ]
    );
    assert_eq!(p.conflicts(), 0, "the heater's watts are not part of the update");
    assert!(p.items[1]
        .details
        .iter()
        .any(|d| d.path == "parts.pad_accel" && d.words == "new part pad_accel: accel/adxl345-spi on host.SPI2"));
    // a start says so and changes nothing
    assert!(update::notice(&m.dir, "upd-ke").unwrap().starts_with("a hardware update is available (2 changes: Accelerometer socket:"));
    assert_eq!(file(&m), before);
    // taken in one go: the template's new part needs the board's new socket, so the board goes first
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert_eq!(accels(&m), 1);
    assert_eq!((at(&m, "boards.host.rev"), at(&m, "parts.pad_accel.on")), (json!(2), json!("host.SPI2")));
    assert!(file(&m).contains("// your own comment") && file(&m).contains("\"watts\": 70"), "the user's edits stay");
    assert!(update::plan(&m.dir).is_empty());
    // and back again: the file and the lock as they were; offered again
    let lock_after = std::fs::read_to_string(m.dir.join(LOCK)).unwrap();
    edit::undo(&m).unwrap();
    assert_eq!(file(&m), before);
    assert_ne!(std::fs::read_to_string(m.dir.join(LOCK)).unwrap(), lock_after);
    assert_eq!((accels(&m), update::plan(&m.dir).plain().len()), (0, 2));
    let _ = std::fs::remove_dir_all(&m.dir);
}

/// A K2 made before its camera was powered the way the real one's is.
fn old_k2() -> Value {
    let mut t = library::get("printers", K2).unwrap().clone();
    t["rev"] = json!(3);
    t["machine"]["parts"]["cam"]["set"].as_object_mut().unwrap().shift_remove("power");
    t
}

fn k2(name: &str, change: &dyn Fn(String) -> String) -> Printer {
    let m = made_before(name, "k2", K2, &old_k2(), &[], change);
    for f in std::fs::read_dir(k2_fw()).unwrap().flatten() {
        std::fs::copy(f.path(), m.dir.join("fw").join(f.file_name())).unwrap();
    }
    std::fs::remove_file(m.dir.join("cfg-now/printer.cfg")).unwrap();
    m
}

fn camera_power(m: &Printer) -> Value {
    let c = compile(&m.dir, &m.dir.join("cfg-now")).unwrap();
    c.machine.part("cam").and_then(|p| p.params.get("power").cloned()).unwrap_or(Value::Null)
}

#[test]
fn an_old_k2_is_offered_its_camera_power_and_the_user_s_own_values_are_kept_and_said() {
    // never edited: offered in words, taken, and the camera is powered as the real K2's
    let m = k2("upd-k2", &|s| s);
    let p = update::plan(&m.dir);
    assert_eq!(p.plain(), ["Camera: now powered the way the real K2's is, so it's found after every restart"]);
    assert_eq!(p.items[0].details[0].words, "Chamber camera, power: not set -> PG18:driven-low:PG7");
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert_eq!(camera_power(&m), json!("PG18:driven-low:PG7"));
    assert!(update::plan(&m.dir).is_empty());
    let _ = std::fs::remove_dir_all(&m.dir);

    // the user set the camera's power himself (as HANDOFF told owners of old K2s to): already so, nothing to offer
    let m = k2("upd-k2-done", &|s| s.replacen("\"port\": \"otg\"", "\"port\": \"otg\", \"power\": \"PG18:driven-low:PG7\"", 1));
    assert!(update::plan(&m.dir).is_empty(), "{:?}", update::plan(&m.dir));
    let _ = std::fs::remove_dir_all(&m.dir);

    // ... or to something else: his stays, said, and the template's when he asks
    let m = k2("upd-k2-own", &|s| s.replacen("\"port\": \"otg\"", "\"port\": \"otg\", \"power\": \"PG18:low\"", 1));
    let p = update::plan(&m.dir);
    assert_eq!((p.conflicts(), p.takes_anything()), (1, true));
    assert_eq!(p.items[0].details[0].yours, Some(json!("PG18:low")));
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert_eq!(camera_power(&m), json!("PG18:low"));
    assert!(update::lines(&m.dir)
        .iter()
        .any(|l| l.starts_with("template change not taken: parts.cam.set.power - yours, \"PG18:low\", stays")));
    update::update(&m, "parts.cam.set.power").unwrap();
    assert_eq!(camera_power(&m), json!("PG18:driven-low:PG7"));
    let _ = std::fs::remove_dir_all(&m.dir);

    // ... or took the camera out: it stays out
    let m = k2("upd-k2-nocam", &|s| s);
    edit::remove(&m, "cam").unwrap();
    let p = update::plan(&m.dir);
    assert_eq!(p.items[0].details[0].yours, Some(json!({"taken_out": "parts.cam"})));
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert!(at(&m, "parts.cam").is_null(), "{}", file(&m));
    let _ = std::fs::remove_dir_all(&m.dir);
}

#[test]
fn an_update_is_undone_whole_only_while_the_file_is_as_it_left_it() {
    let m = k2("upd-k2-undo", &|s| s);
    let (before, lock_before) = (file(&m), std::fs::read_to_string(m.dir.join(LOCK)).unwrap());
    assert!(update::undo(&m).unwrap_err().to_string().contains("no hardware update to undo"));
    update::take_all(&m.dir, &m.dir.join("cfg-now")).unwrap();
    assert!(update::last_update(&m.dir).is_some());
    let kept = update::BACKUPS;
    assert_eq!(std::fs::read_dir(m.dir.join(kept)).unwrap().count(), 1);
    // changed after the update: not undone as a whole
    edit::set(&m, "cam", &[("fps".to_string(), "10".to_string())]).unwrap();
    assert!(update::last_update(&m.dir).is_none());
    assert!(update::undo(&m).unwrap_err().to_string().contains("was changed after the last hardware update"));
    edit::undo(&m).unwrap();
    // as the update left it again: undone whole, the lock too
    let said = update::undo(&m).unwrap();
    assert!(said[0].starts_with(&format!("Put back {}'s hardware as it was before the update of ", m.id)), "{said:?}");
    assert_eq!((file(&m), std::fs::read_to_string(m.dir.join(LOCK)).unwrap()), (before, lock_before));
    assert_eq!(camera_power(&m), json!(""), "not set: always powered, as before");
    assert!(update::plan(&m.dir).takes_anything());
    let _ = std::fs::remove_dir_all(&m.dir);
}

#[test]
fn not_now_hides_the_launcher_s_notice_until_a_newer_change_comes() {
    let m = k2("upd-k2-later", &|s| s);
    assert_eq!(update::available(&m.dir)["not_now"], false);
    update::not_now(&m.dir).unwrap();
    let u = update::available(&m.dir);
    assert_eq!((u["available"].clone(), u["not_now"].clone()), (json!(true), json!(true)));
    // something newer for it (here: as if made when the camera sent no H.264 yet): the notice comes back
    let mut lock: Value = serde_json::from_str(&std::fs::read_to_string(m.dir.join(LOCK)).unwrap()).unwrap();
    lock["definitions"]["printers/creality/k2"]["definition"]["machine"]["parts"]["cam"]["set"]["h264"] = json!("off");
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&lock)).unwrap();
    std::fs::write(m.dir.join(crate::hw::FILE), file(&m).replacen("\"h264\": \"on\"", "\"h264\": \"off\"", 1)).unwrap();
    assert_eq!(update::plan(&m.dir).plain().len(), 1, "the same revision's words: one line");
    let u = update::available(&m.dir);
    assert_eq!((u["available"].clone(), u["not_now"].clone()), (json!(true), json!(false)), "{u}");
    let _ = std::fs::remove_dir_all(&m.dir);
}

#[test]
fn every_revision_of_a_shipped_library_file_says_what_it_changed() {
    // the hardware update shows these words; a revision raised without one shows only technical lines
    let mut missing = Vec::new();
    for kind in ["printers", "boards", "devices"] {
        for (id, d) in library::list(kind) {
            for n in 2..=d["rev"].as_u64().unwrap_or(0) {
                if d["changes"][n.to_string()].as_str().is_none_or(str::is_empty) {
                    missing.push(format!("{kind}/{id} rev {n}"));
                }
            }
        }
    }
    assert!(missing.is_empty(), "add a \"changes\" line for: {missing:?}");
}
