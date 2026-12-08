//! Telling the user that a chip was flashed: one note for each new program in a chip's flash
//! history (flashhist.rs) - written into it by software on the printer, or chosen with `use`,
//! `use-file` or the window's Flash again - and for a flash that stopped half-way and left the
//! chip with only a part of a program (its `.partial` mark).
//!
//! The notes are kept in the printer's folder, `chip-flashes.json` (the last `KEEP`), whoever
//! made them (the run, `scribbler chips ...`, the window); the run writes each one into its log
//! (launch.log) as it comes, the printer's status and list line carry the newest, and the
//! launcher makes each one a desktop notification, once (gui: Preferences "Notify when a chip is
//! flashed"). Not a note: the factory's entry a history begins with, nor a program found in
//! `chip-flash` when the history began - only flashes.
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime};

/// In the printer's folder: {"flashes": [note, ... newest last]}.
pub const FILE: &str = "chip-flashes.json";
pub const KEEP: usize = 20;
/// A `.partial` mark that has stayed this long with its program file unchanged: the flash has stopped.
pub const PARTIAL_QUIET: Duration = Duration::from_secs(10);

fn short(sha: &str) -> &str {
    sha.get(..12).unwrap_or(sha)
}

/// The note for a new history entry (`previous`: the newest before it), at `now`; None for those
/// that are not flashes (the factory's, one found).
pub fn note(chip: &str, entry: &Value, previous: Option<&Value>, now: f64) -> Option<Value> {
    let how = entry["how"].as_str().unwrap_or("");
    if !matches!(how, crate::flashhist::HOW_FLASHED | crate::flashhist::HOW_USE) {
        return None;
    }
    Some(json!({"chip": chip, "time": now, "how": how, "stamp": entry["stamp"], "size": entry["size"], "sha256": entry["sha256"],
                "version": entry["version"].as_str().or(entry["reports"].as_str()), "was": previous.and_then(|p| p["sha256"].as_str()),
                "partial": false}))
}

/// The note for a flash that stopped half-way: `data` the chip's file as it was left, `was` the newest entry.
pub fn partial_note(chip: &str, data: &[u8], was: Option<&Value>, now: f64) -> Value {
    use sha2::{Digest, Sha256};
    let sha: String = Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect();
    json!({"chip": chip, "time": now, "how": crate::flashhist::HOW_FLASHED, "stamp": null, "size": crate::flashhist::written_len(data),
           "sha256": sha, "version": null, "was": was.and_then(|p| p["sha256"].as_str()), "partial": true})
}

/// The note in words: `<printer>: chip "mcu" flashed - Klipper v0.12.0, 34 920 bytes, SHA-256 3f9a2c1b0d4e; was 77aa01b2c3d4`.
pub fn words(printer: &str, n: &Value) -> String {
    let chip = n["chip"].as_str().unwrap_or("?");
    let size = n["size"].as_u64().map(crate::crash::grouped).unwrap_or_else(|| "?".into());
    let sha = short(n["sha256"].as_str().unwrap_or(""));
    let was = n["was"].as_str().map(|w| format!("; was {}", short(w))).unwrap_or_default();
    if n["partial"] == true {
        return format!("{printer}: chip \"{chip}\" only partly flashed - {size} bytes written, SHA-256 {sha}{was} (the flash stopped before it finished)");
    }
    let version = n["version"].as_str().map(|v| format!("{v}, ")).unwrap_or_default();
    let how = if n["how"] == crate::flashhist::HOW_USE { " from scribbler" } else { "" };
    format!("{printer}: chip \"{chip}\" flashed{how} - {version}{size} bytes, SHA-256 {sha}{was}")
}

pub fn read(printer: &Path) -> Vec<Value> {
    std::fs::read(printer.join(FILE))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .and_then(|v| v["flashes"].as_array().cloned())
        .unwrap_or_default()
}

/// The note kept (the last KEEP stay).
pub fn add(printer: &Path, n: Value) {
    let mut all = read(printer);
    all.push(n);
    let from = all.len().saturating_sub(KEEP);
    let tmp = printer.join(format!("{FILE}.new"));
    if std::fs::write(&tmp, serde_json::to_vec_pretty(&json!({"flashes": &all[from..]})).unwrap_or_default()).is_ok() {
        let _ = std::fs::rename(&tmp, printer.join(FILE));
    }
}

/// flashhist's hook: an entry was added to the chip's history.
pub fn added(printer: &Path, chip: &str, entry: &Value, previous: Option<&Value>) {
    if let Some(n) = note(chip, entry, previous, crate::tools::unix_now()) {
        add(printer, n);
    }
}

/// The printer's status gets `chip_flash` (the newest note) and the list line `chip_flashes` (the
/// notes of the last ten minutes, for the launcher's notifications), each with its "words" (`name`:
/// the printer's): one small file read.
pub fn add_to_status(s: &mut Value, printer: &Path, name: &str) {
    if let Some(mut n) = read(printer).pop() {
        n["words"] = json!(words(name, &n));
        s["chip_flash"] = n;
    }
}

pub fn add_to_summary(v: &mut Value, printer: &Path, name: &str) {
    let now = crate::tools::unix_now();
    let recent: Vec<Value> = read(printer)
        .into_iter()
        .filter(|n| n["time"].as_f64().is_some_and(|t| now - t < 600.0))
        .map(|mut n| {
            n["words"] = json!(words(name, &n));
            n
        })
        .collect();
    if !recent.is_empty() {
        v["chip_flashes"] = json!(recent);
    }
}

/// The run's part (runner.rs, beside flashhist's `Watch`): each new note into the run's log, and a
/// flash that stopped half-way noticed - the chip's `.partial` mark there with its file unchanged
/// for `PARTIAL_QUIET`. A mark already there when the run started is not a new flash.
/// A file's size and time.
type FileSeen = (u64, Option<SystemTime>);

pub struct Watch {
    printer: PathBuf,
    name: String,
    chips: Vec<String>,
    /// per chip: the file as last seen with its mark (size, time), since when, and whether noted
    marks: Vec<Option<(FileSeen, Instant, bool)>>,
    printed: f64,
    file_seen: Option<SystemTime>,
    last: Instant,
}

impl Watch {
    pub fn new(printer: &Path, name: &str, chips: Vec<String>) -> Watch {
        let mut w = Watch {
            printer: printer.to_path_buf(),
            name: name.to_string(),
            marks: vec![None; chips.len()],
            chips,
            printed: crate::tools::unix_now(),
            file_seen: None,
            last: Instant::now(),
        };
        for i in 0..w.chips.len() {
            // (left by a run before: noted then, or the chip was switched off in the middle - not a flash of this run)
            w.marks[i] = w.mark(i).map(|f| (f, Instant::now(), true));
        }
        w
    }

    fn files(&self, i: usize) -> (PathBuf, PathBuf) {
        let f = self.printer.join(crate::runner::CHIP_FLASH).join(format!("{}.bin", self.chips[i]));
        let p = PathBuf::from(format!("{}.partial", f.display()));
        (f, p)
    }

    /// The chip's file (size, time) while its `.partial` mark is there.
    fn mark(&self, i: usize) -> Option<FileSeen> {
        let (f, p) = self.files(i);
        if !p.exists() {
            return None;
        }
        let md = std::fs::metadata(&f).ok();
        Some((md.as_ref().map_or(0, |m| m.len()), md.and_then(|m| m.modified().ok())))
    }

    /// Called often (the runner's loop); looks once a second.
    pub fn tick(&mut self) {
        if self.last.elapsed() < Duration::from_secs(1) {
            return;
        }
        self.last = Instant::now();
        for i in 0..self.chips.len() {
            match (self.mark(i), self.marks[i]) {
                (None, _) => self.marks[i] = None,
                (Some(now), Some((was, since, noted))) if now == was => {
                    if !noted && since.elapsed() >= PARTIAL_QUIET {
                        self.marks[i] = Some((now, since, true));
                        let (f, _) = self.files(i);
                        let data = crate::flashhist::image(&f).unwrap_or_default();
                        let newest =
                            crate::flashhist::read(&self.printer, &self.chips[i])["entries"].as_array().and_then(|e| e.last().cloned());
                        add(&self.printer, partial_note(&self.chips[i], &data, newest.as_ref(), crate::tools::unix_now()));
                    }
                }
                (Some(now), _) => self.marks[i] = Some((now, Instant::now(), false)),
            }
        }
        // the new notes, into the run's log
        let seen = std::fs::metadata(self.printer.join(FILE)).and_then(|m| m.modified()).ok();
        if seen != self.file_seen {
            self.file_seen = seen;
            for n in read(&self.printer) {
                let t = n["time"].as_f64().unwrap_or(0.0);
                if t > self.printed {
                    self.printed = t;
                    println!("{}", words(&self.name, &n));
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn entry(how: &str, sha: &str) -> Value {
        json!({"stamp": "2026-12-07T10-00-00_aabbccdd", "how": how, "size": 34920, "sha256": sha, "version": "Klipper v0.12.0-1"})
    }

    #[test]
    fn a_note_for_each_flash_and_none_for_the_rest() {
        let was = entry("factory", "77aa01b2c3d4e5f6");
        let n = note("mcu", &entry("flashed", "3f9a2c1b0d4e9999"), Some(&was), 100.0).unwrap();
        assert_eq!(words("K1C", &n), "K1C: chip \"mcu\" flashed - Klipper v0.12.0-1, 34 920 bytes, SHA-256 3f9a2c1b0d4e; was 77aa01b2c3d4");
        let u = note("nozzle", &entry("use", "3f9a2c1b0d4e9999"), None, 100.0).unwrap();
        assert_eq!(words("K1C", &u), "K1C: chip \"nozzle\" flashed from scribbler - Klipper v0.12.0-1, 34 920 bytes, SHA-256 3f9a2c1b0d4e");
        assert!(note("mcu", &entry("factory", "aa"), None, 1.0).is_none());
        assert!(note("mcu", &entry("found", "aa"), None, 1.0).is_none());
        // a program without a Klipper dictionary: what its loader reports, else no version
        let mut e = entry("flashed", "3f9a2c1b0d4e9999");
        e["version"] = Value::Null;
        e["reports"] = json!("noz0_001_G32-noz0_003_000");
        assert!(words("K1C", &note("nozzle", &e, None, 1.0).unwrap()).contains("flashed - noz0_001_G32-noz0_003_000, 34 920 bytes"));
        e["reports"] = Value::Null;
        assert!(words("K1C", &note("nozzle", &e, None, 1.0).unwrap()).contains("flashed - 34 920 bytes"));
        let mut part = vec![0x11u8; 16384];
        part.extend(vec![0xffu8; 4096]);
        let p = partial_note("mcu", &part, Some(&was), 5.0);
        assert!(
            words("C5", &p).starts_with("C5: chip \"mcu\" only partly flashed - 16 384 bytes written, SHA-256 "),
            "{}",
            words("C5", &p)
        );
        assert!(words("C5", &p).contains("; was 77aa01b2c3d4"));
    }

    /// The trigger itself: flashhist's `look` adds the entries; a note for the flashed one and the one chosen, none for the rest.
    #[test]
    fn flashhist_entries_make_notes() {
        let dir = std::env::temp_dir().join(format!("flashnote-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let flash = dir.join(crate::runner::CHIP_FLASH);
        std::fs::create_dir_all(dir.join("fw")).unwrap();
        std::fs::create_dir_all(&flash).unwrap();
        let package = dir.join("fw/noz.bin");
        std::fs::write(&package, vec![0x22u8; 3000]).unwrap();
        // a program in chip-flash when the history begins: found, no note (and the factory's entry before it: none)
        std::fs::write(flash.join("nozzle.bin"), vec![0x33u8; 2000]).unwrap();
        crate::flashhist::look(&dir, "nozzle", Some(&package), "", crate::flashhist::HOW_FOUND, None).unwrap().unwrap();
        assert!(read(&dir).is_empty());
        // the same program looked at again: no entry, no note
        assert!(crate::flashhist::look(&dir, "nozzle", Some(&package), "", crate::flashhist::HOW_FLASHED, None).unwrap().is_none());
        assert!(read(&dir).is_empty());
        // flashed by the printer's own updater: one note, "was" the program before
        std::fs::write(flash.join("nozzle.bin"), vec![0x44u8; 2500]).unwrap();
        crate::flashhist::look(&dir, "nozzle", Some(&package), "", crate::flashhist::HOW_FLASHED, None).unwrap().unwrap();
        let notes = read(&dir);
        assert_eq!(notes.len(), 1);
        assert_eq!(notes[0]["chip"], "nozzle");
        assert_eq!(notes[0]["size"], 2500);
        assert_eq!(notes[0]["partial"], false);
        let sha33 = crate::flashhist::read(&dir, "nozzle")["entries"][1]["sha256"].clone();
        assert_eq!(notes[0]["was"], sha33);
        // half-written (its .partial mark): no entry and no note from flashhist (the Watch notes it once it stops)
        std::fs::write(flash.join("nozzle.bin.partial"), b"").unwrap();
        std::fs::write(flash.join("nozzle.bin"), vec![0x55u8; 100]).unwrap();
        assert!(crate::flashhist::look(&dir, "nozzle", Some(&package), "", crate::flashhist::HOW_FLASHED, None).unwrap().is_none());
        assert_eq!(read(&dir).len(), 1);
        // chosen with `use`: a note
        std::fs::remove_file(flash.join("nozzle.bin.partial")).unwrap();
        crate::flashhist::use_version(&dir, "nozzle", "factory").unwrap();
        let notes = read(&dir);
        assert_eq!(notes.len(), 2);
        assert_eq!(notes[1]["how"], "use");
        // the status and the list line carry them
        let mut s = json!({});
        add_to_status(&mut s, &dir, "K1C");
        assert_eq!(s["chip_flash"]["how"], "use");
        assert!(s["chip_flash"]["words"].as_str().unwrap().starts_with("K1C: chip \"nozzle\" flashed from scribbler - "));
        let mut v = json!({});
        add_to_summary(&mut v, &dir, "K1C");
        assert_eq!(v["chip_flashes"].as_array().unwrap().len(), 2);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_flash_that_stops_half_way_is_noted_once_when_it_has_stopped() {
        let dir = std::env::temp_dir().join(format!("flashnote-watch-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let flash = dir.join(crate::runner::CHIP_FLASH);
        std::fs::create_dir_all(&flash).unwrap();
        // a mark left by a run before: not noted
        std::fs::write(flash.join("bed.bin"), vec![0x10u8; 64]).unwrap();
        std::fs::write(flash.join("bed.bin.partial"), b"").unwrap();
        let mut w = Watch::new(&dir, "P", vec!["mcu".into(), "bed".into()]);
        // a flash under way on mcu
        std::fs::write(flash.join("mcu.bin.partial"), b"").unwrap();
        std::fs::write(flash.join("mcu.bin"), vec![0x20u8; 128]).unwrap();
        w.last -= Duration::from_secs(2);
        w.tick();
        assert!(read(&dir).is_empty(), "under way: nothing yet");
        // ... and stopped: quiet for PARTIAL_QUIET (the time made to have passed)
        if let Some((f, since, noted)) = w.marks[0] {
            w.marks[0] = Some((f, since - PARTIAL_QUIET, noted));
        }
        w.last -= Duration::from_secs(2);
        w.tick();
        w.last -= Duration::from_secs(2);
        w.tick();
        let notes = read(&dir);
        assert_eq!(notes.len(), 1, "{notes:?}");
        assert_eq!(notes[0]["partial"], true);
        assert_eq!(notes[0]["chip"], "mcu");
        assert_eq!(notes[0]["size"], 128);
        // the mark gone and a whole program written: the mark is forgotten (a later stop is noted again)
        std::fs::remove_file(flash.join("mcu.bin.partial")).unwrap();
        w.last -= Duration::from_secs(2);
        w.tick();
        assert!(w.marks[0].is_none());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn only_the_last_ones_are_kept() {
        let dir = std::env::temp_dir().join(format!("flashnote-keep-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        for i in 0..(KEEP + 5) {
            add(&dir, json!({"chip": "mcu", "time": i as f64}));
        }
        let all = read(&dir);
        assert_eq!(all.len(), KEEP);
        assert_eq!(all[0]["time"], 5.0);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
