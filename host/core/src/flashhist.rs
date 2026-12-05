//! The programs the printer's controller chips have run, one history per chip: what software on
//! the printer flashed into them through their loaders (Creality's serial loader, DFU, the
//! Creator 5's boot stages, Katapult ... whichever), kept in the printer's folder:
//!
//! ```text
//! chip-flash/<chip>.bin                       what the chip runs (runner.rs `CHIP_FLASH`)
//! chip-flash/history/<chip>/history.json      the index: one entry per DISTINCT program, oldest first
//! chip-flash/history/<chip>/<stamp>.bin       a program's copy, stamp = UTC time and short SHA-256
//!                                             ("2026-12-05T07-41-12_3f9a2c1b")
//! ```
//!
//! The rule (`look`): when the chip's program is complete - its file there and no
//! `<chip>.bin.partial` beside it - and its SHA-256 is not the newest entry's, an entry is added.
//! The loaders' models write the file in one step when a flash completes (temporary file and
//! rename) and keep the `.partial` mark beside it while what is in it is not a whole program, so
//! the rule does not depend on which tool flashed or how: the runner looks every second while
//! the printer runs, at its start and at its end (`Watch`).
//!
//! The first entry is the factory's program, the one from the printer's firmware package that
//! the chip ran before its first flash: by reference (the package's file in the printer's `fw`
//! folder, with its SHA-256), not copied - until the package's file is about to change
//! (`keep_factory`), when it is copied in. An entry whose program is already in the history
//! names that file again. `use` makes an entry the chip's program from its next start (itself
//! an entry, if it differs from the newest); `forget` deletes entries, never the newest.
//! The history is part of the printer's folder: snapshots, copies and deletion take it along.

use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

pub const HISTORY: &str = "history";
pub const INDEX: &str = "history.json";
/// The stamp of the first entry: the chip's program from the printer's firmware package.
pub const FACTORY: &str = "factory";

/// How an entry came: the factory's program, a program found in chip-flash when the history began
/// (a printer from before it), one flashed by software on the printer, one chosen with `use`.
pub const HOW_FACTORY: &str = "factory";
pub const HOW_FOUND: &str = "found";
pub const HOW_FLASHED: &str = "flashed";
pub const HOW_USE: &str = "use";

fn flash_dir(printer: &Path) -> PathBuf {
    printer.join(crate::runner::CHIP_FLASH)
}

/// The chip's program file (what its emulator is given) and its "not complete" mark.
fn program(printer: &Path, chip: &str) -> (PathBuf, PathBuf) {
    let f = flash_dir(printer).join(format!("{chip}.bin"));
    (f.clone(), PathBuf::from(format!("{}.partial", f.display())))
}

/// The chip's history folder.
pub fn dir(printer: &Path, chip: &str) -> PathBuf {
    flash_dir(printer).join(HISTORY).join(chip)
}

/// The chip's index: {"chip", "loader" (the loader's own half of the version Creality's chips
/// report, where known), "entries": [...]}. Each entry: "stamp", "time" (Unix seconds), "date"
/// (UTC), "sha256" and "size" (of the program as the flash holds it: an Intel HEX package file's binary image), "version" (what the program's Klipper dictionary says it is: "Kalico
/// v2026.08.00-14-g95698ac7"), "reports" (what the chip's loader reports with it, Creality's:
/// "mcu0_001_G32-mcu0_021_000"), "how" (HOW_*), "run" (the date of the printer's run it was
/// flashed in), and "file" (its copy in this folder) or "ref" (a file of the printer's folder,
/// relative to it: the firmware package's).
pub fn read(printer: &Path, chip: &str) -> Value {
    let v = std::fs::read(dir(printer, chip).join(INDEX)).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok());
    match v {
        Some(v) if v["entries"].is_array() => v,
        _ => json!({"chip": chip, "entries": []}),
    }
}

fn save(printer: &Path, chip: &str, index: &Value) -> Result<()> {
    let d = dir(printer, chip);
    std::fs::create_dir_all(&d)?;
    let tmp = d.join(format!("{INDEX}.new"));
    std::fs::write(&tmp, serde_json::to_vec_pretty(index)?)?;
    std::fs::rename(&tmp, d.join(INDEX)).context("the chip's history index")?;
    Ok(())
}

fn entries(index: &Value) -> &[Value] {
    index["entries"].as_array().map(Vec::as_slice).unwrap_or(&[])
}

fn sha256(data: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

fn unix(t: SystemTime) -> f64 {
    t.duration_since(UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0)
}

fn now() -> f64 {
    unix(SystemTime::now())
}

/// A moment in UTC: ("2026-12-05 07:41:12 UTC", "2026-12-05T07-41-12"), the second fit for a file name everywhere.
fn date(t: f64) -> (String, String) {
    let secs = t.max(0.0) as i64;
    let (days, rest) = (secs.div_euclid(86400), secs.rem_euclid(86400));
    // the civil date of a day count (H. Hinnant's algorithm)
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + i64::from(m <= 2);
    let (h, mi, s) = (rest / 3600, rest % 3600 / 60, rest % 60);
    (format!("{y:04}-{m:02}-{d:02} {h:02}:{mi:02}:{s:02} UTC"), format!("{y:04}-{m:02}-{d:02}T{h:02}-{mi:02}-{s:02}"))
}

/// What a program says it is: its Klipper dictionary's app and version, and - for a chip whose
/// loader is Creality's (`loader` its half: "mcu0_001_G32") - the version the loader reports with
/// it (the program's own half is the 12 characters at 0x200, gd32f303.c).
fn says(data: &[u8], loader: &str) -> (Option<String>, Option<String>) {
    let version = dictionary(data).and_then(|d| {
        let v = d["version"].as_str()?.to_string();
        Some(format!("{} {v}", d["app"].as_str().unwrap_or("Klipper")))
    });
    let own = data.get(0x200..0x20c).filter(|b| b.iter().all(|c| c.is_ascii_graphic()));
    let reports = (!loader.is_empty()).then_some(()).and(own).map(|b| format!("{loader}-{}", String::from_utf8_lossy(b)));
    (version, reports)
}

/// A Klipper dictionary in a program's bytes (as `firmware::dictionary` reads a file).
fn dictionary(b: &[u8]) -> Option<Value> {
    use std::io::Read;
    for i in 0..b.len().saturating_sub(2) {
        if b[i] == 0x78 && matches!(b[i + 1], 0x01 | 0x9c | 0xda) {
            let mut out = Vec::new();
            let _ = flate2::read::ZlibDecoder::new(&b[i..]).read_to_end(&mut out);
            if let Ok(v) = serde_json::from_slice::<Value>(&out) {
                if v.get("config").is_some() {
                    return Some(v);
                }
            }
        }
    }
    None
}

/// An entry's file in the printer's folder, and whether its contents are still the entry's.
fn entry_file(printer: &Path, chip: &str, e: &Value) -> Option<PathBuf> {
    let f = match (e["file"].as_str(), e["ref"].as_str()) {
        (Some(f), _) if !f.contains(['/', '\\']) => dir(printer, chip).join(f),
        (_, Some(r)) if !r.split(['/', '\\']).any(|p| p == "..") => printer.join(r),
        _ => return None,
    };
    let data = image(&f)?;
    (sha256(&data) == e["sha256"].as_str().unwrap_or("")).then_some(f)
}

/// A program file's bytes as the chip's flash holds them: an Intel HEX file (the Creator 5's
/// packages: eBoard.hex ...) as the binary image from its lowest address, gaps 0xFF - so that
/// the package's program and the same program flashed (kept as a binary) have one SHA-256.
fn image(path: &Path) -> Option<Vec<u8>> {
    let raw = std::fs::read(path).ok()?;
    if !path.extension().is_some_and(|e| e.eq_ignore_ascii_case("hex")) {
        return Some(raw);
    }
    let hex = |b: &[u8]| std::str::from_utf8(b).ok().and_then(|t| u8::from_str_radix(t, 16).ok());
    let (mut base, mut parts): (u32, Vec<(u32, Vec<u8>)>) = (0, Vec::new());
    for line in raw.split(|&b| b == b'\n') {
        let Some(rec) = line.trim_ascii().strip_prefix(b":").and_then(|h| h.chunks_exact(2).map(hex).collect::<Option<Vec<u8>>>()) else { continue };
        if rec.len() < 5 || rec.len() != rec[0] as usize + 5 {
            continue;
        }
        let (at, data) = (u16::from_be_bytes([rec[1], rec[2]]) as u32, &rec[4..4 + rec[0] as usize]);
        match rec[3] {
            0 => parts.push((base.wrapping_add(at), data.to_vec())),
            2 if data.len() == 2 => base = (u16::from_be_bytes([data[0], data[1]]) as u32) << 4,
            4 if data.len() == 2 => base = (u16::from_be_bytes([data[0], data[1]]) as u32) << 16,
            _ => {}
        }
    }
    let low = parts.iter().map(|p| p.0).min()?;
    let high = parts.iter().map(|p| p.0 as u64 + p.1.len() as u64).max()?;
    if high - low as u64 > 64 << 20 {
        return None;
    }
    let mut out = vec![0xffu8; (high - low as u64) as usize];
    for (at, d) in parts {
        out[(at - low) as usize..(at - low) as usize + d.len()].copy_from_slice(&d);
    }
    Some(out)
}

/// The facts of a program, as an entry, without its stamp and place.
fn facts(data: &[u8], sha: &str, loader: &str, time: f64, how: &str, run: Option<f64>) -> Value {
    let (version, reports) = says(data, loader);
    let mut e = json!({"time": time, "date": date(time).0, "sha256": sha, "size": data.len(), "version": version, "reports": reports, "how": how});
    if let Some(r) = run {
        e["run"] = json!(date(r).0);
    }
    e
}

/// The rule: the chip's program as it is now (its chip-flash file, complete; or - once the chip
/// has a history and no such file - its firmware package's `package`) becomes the newest entry
/// if it is not that already. A chip never flashed has no history: nothing. `loader`: the half of
/// the version Creality's loader reports ("" where not that loader); `how` for an entry of a
/// flashed program, `run` the run's start. The entry added, if one was.
pub fn look(printer: &Path, chip: &str, package: Option<&Path>, loader: &str, how: &str, run: Option<f64>) -> Result<Option<Value>> {
    let (file, partial) = program(printer, chip);
    if partial.exists() {
        return Ok(None); // a program half-written: not one the chip will run whole
    }
    let mut index = read(printer, chip);
    if !loader.is_empty() {
        index["loader"] = json!(loader);
    }
    let loader = index["loader"].as_str().unwrap_or("").to_string();
    let flashed = std::fs::read(&file).ok();
    if flashed.is_none() && entries(&index).is_empty() {
        return Ok(None);
    }
    let rel = |p: &Path| p.strip_prefix(printer).map(|r| r.to_string_lossy().replace('\\', "/")).unwrap_or_else(|_| p.to_string_lossy().to_string());
    let pkg = package.and_then(|p| image(p).map(|d| (p.to_path_buf(), d)));
    if entries(&index).is_empty() {
        // the starting point: what the chip ran before its first flash, by reference
        if let Some((p, data)) = &pkg {
            let t = std::fs::metadata(p).and_then(|m| m.modified()).map(unix).unwrap_or_else(|_| now());
            let mut e = facts(data, &sha256(data), &loader, t, HOW_FACTORY, None);
            e["stamp"] = json!(FACTORY);
            e["ref"] = json!(rel(p));
            index["entries"] = json!([e]);
        }
    }
    let (data, how, time, is_package) = match (&flashed, &pkg) {
        (Some(d), _) => (d.as_slice(), how, std::fs::metadata(&file).and_then(|m| m.modified()).map(unix).unwrap_or_else(|_| now()), false),
        // (no flashed program: the package's runs - chosen with `use`, or an update installed in its place)
        (None, Some((_, d))) => (d.as_slice(), if how == HOW_USE { HOW_USE } else { HOW_FACTORY }, now(), true),
        (None, None) => return Ok(None),
    };
    if data.is_empty() {
        return Ok(None); // an erased chip: no program to keep
    }
    let sha = sha256(data);
    if entries(&index).last().is_some_and(|e| e["sha256"] == sha.as_str()) {
        if index != read(printer, chip) {
            save(printer, chip, &index)?;
        }
        return Ok(None);
    }
    let mut e = facts(data, &sha, &loader, time, how, run);
    let mut stamp = format!("{}_{}", date(time).1, &sha[..8]);
    while entries(&index).iter().any(|e| e["stamp"] == stamp.as_str()) {
        stamp.push('+');
    }
    e["stamp"] = json!(stamp);
    // the same program already in the history: its file named again, no second copy
    let known = entries(&index).iter().rev().find(|k| k["sha256"] == sha.as_str() && entry_file(printer, chip, k).is_some()).cloned();
    if let Some(k) = known {
        for key in ["file", "ref"] {
            if !k[key].is_null() {
                e[key] = k[key].clone();
            }
        }
    } else if is_package {
        e["ref"] = json!(rel(&pkg.as_ref().unwrap().0));
    } else {
        let name = format!("{stamp}.bin");
        let d = dir(printer, chip);
        std::fs::create_dir_all(&d)?;
        let tmp = d.join(format!("{name}.new"));
        std::fs::write(&tmp, data)?;
        std::fs::rename(&tmp, d.join(&name))?;
        e["file"] = json!(name);
    }
    index["entries"].as_array_mut().unwrap().push(e.clone());
    save(printer, chip, &index)?;
    Ok(Some(e))
}

/// The chips with a history or a flashed program in the printer's folder.
pub fn chips(printer: &Path) -> Vec<String> {
    let mut out: Vec<String> = std::fs::read_dir(flash_dir(printer).join(HISTORY)).into_iter().flatten().flatten()
        .filter(|e| e.path().is_dir()).map(|e| e.file_name().to_string_lossy().to_string()).collect();
    for e in std::fs::read_dir(flash_dir(printer)).into_iter().flatten().flatten() {
        let n = e.file_name().to_string_lossy().to_string();
        if let Some(c) = n.strip_suffix(".bin") {
            if !out.iter().any(|o| o == c) {
                out.push(c.to_string());
            }
        }
    }
    out.sort();
    out
}

/// An entry by its stamp, a beginning of one that only it has, "factory" (the first), or "current" (the newest).
fn find<'a>(index: &'a Value, which: &str) -> Result<&'a Value> {
    let all = entries(index);
    if which == "current" {
        return all.last().ok_or_else(|| anyhow!("no history yet"));
    }
    if let Some(e) = all.iter().find(|e| e["stamp"] == which) {
        return Ok(e);
    }
    let hits: Vec<&Value> = all.iter().filter(|e| e["stamp"].as_str().is_some_and(|s| s.starts_with(which)) || e["sha256"].as_str().is_some_and(|s| which.len() >= 6 && s.starts_with(which))).collect();
    match hits.len() {
        1 => Ok(hits[0]),
        0 => bail!("no entry \"{which}\" in the chip's history (scribbler chips ID history CHIP)"),
        _ => bail!("\"{which}\" fits {} entries; say more of the stamp", hits.len()),
    }
}

/// Makes an entry the chip's program from its next start: its file becomes the chip-flash file
/// (for the package's own program: the chip-flash file goes, and the chip runs the package's
/// file as before its first flash). Only while the printer is off. Recorded as an entry itself
/// if it differs from the newest. What to say.
pub fn use_version(printer: &Path, chip: &str, which: &str) -> Result<String> {
    let index = read(printer, chip);
    if entries(&index).is_empty() {
        bail!("chip \"{chip}\" has no history: it has not been flashed since it was made");
    }
    let e = find(&index, which)?.clone();
    let package = entries(&index).first().and_then(|f| f["ref"].as_str()).map(|r| printer.join(r));
    let (file, partial) = program(printer, chip);
    let package_now = package.as_deref().and_then(image).map(|d| sha256(&d));
    if package_now.as_deref() == e["sha256"].as_str() {
        // the package's own program: as before the first flash
        if file.exists() {
            std::fs::remove_file(&file)?;
        }
    } else {
        let from = entry_file(printer, chip, &e).ok_or_else(|| anyhow!("the program of {} is gone (its file is missing or changed)", e["stamp"].as_str().unwrap_or("?")))?;
        let tmp = PathBuf::from(format!("{}.new", file.display()));
        std::fs::write(&tmp, image(&from).unwrap_or_default())?;
        std::fs::rename(&tmp, &file)?;
    }
    let _ = std::fs::remove_file(&partial);
    let added = look(printer, chip, package.as_deref(), "", HOW_USE, None)?;
    let name = label(&e);
    Ok(match added {
        Some(_) => format!("chip \"{chip}\" runs {} ({name}) from its next start", e["stamp"].as_str().unwrap_or("")),
        None => format!("chip \"{chip}\" runs {} ({name}) already: nothing changed", e["stamp"].as_str().unwrap_or("")),
    })
}

/// Deletes entries (stamps, or "old": all but the factory's and the newest), never the newest;
/// a copy goes with the last entry that names it. What was deleted.
pub fn forget(printer: &Path, chip: &str, which: &[String]) -> Result<Vec<String>> {
    let mut index = read(printer, chip);
    let all = entries(&index).to_vec();
    let Some(newest) = all.last().and_then(|e| e["stamp"].as_str()).map(str::to_string) else { bail!("chip \"{chip}\" has no history") };
    let mut gone: Vec<String> = Vec::new();
    for w in which {
        if w == "old" {
            gone.extend(all.iter().filter_map(|e| e["stamp"].as_str()).filter(|s| *s != newest && *s != FACTORY).map(str::to_string));
            continue;
        }
        let s = find(&index, w)?["stamp"].as_str().unwrap_or("").to_string();
        if s == newest {
            bail!("{s} is the chip's program now (the newest entry): `use` another first");
        }
        gone.push(s);
    }
    gone.sort();
    gone.dedup();
    let (left, out): (Vec<Value>, Vec<Value>) = all.into_iter().partition(|e| !gone.iter().any(|g| e["stamp"] == g.as_str()));
    for e in &out {
        if let Some(f) = e["file"].as_str() {
            if !left.iter().any(|l| l["file"] == f) && !f.contains(['/', '\\']) {
                let _ = std::fs::remove_file(dir(printer, chip).join(f));
            }
        }
    }
    index["entries"] = json!(left);
    save(printer, chip, &index)?;
    Ok(gone)
}

/// Before the printer's firmware package files change (an update installed): every entry that
/// refers to one of them gets a copy of its own, so that no program of the history is lost.
pub fn keep_factory(printer: &Path) {
    for chip in chips(printer) {
        let mut index = read(printer, &chip);
        let mut changed = false;
        let mut copied: Vec<(String, String)> = Vec::new(); // (sha256, file): one copy for each program
        for e in index["entries"].as_array_mut().into_iter().flatten() {
            let (Some(r), Some(f)) = (e["ref"].as_str().map(str::to_string), entry_file(printer, &chip, &e.clone())) else { continue };
            let sha = e["sha256"].as_str().unwrap_or("").to_string();
            let name = match copied.iter().find(|(s, _)| *s == sha) {
                Some((_, n)) => n.clone(),
                None if e["stamp"] == FACTORY => format!("{FACTORY}_{}.bin", sha.get(..8).unwrap_or("")),
                None => format!("{}.bin", e["stamp"].as_str().unwrap_or("")),
            };
            let there = dir(printer, &chip).join(&name);
            if there.is_file() || image(&f).is_some_and(|d| std::fs::write(&there, d).is_ok()) {
                copied.push((sha, name.clone()));
                let o = e.as_object_mut().unwrap();
                o.remove("ref");
                o.insert("file".into(), json!(name));
                o.insert("was".into(), json!(r));
                changed = true;
            }
        }
        if changed {
            let _ = save(printer, &chip, &index);
        }
    }
}

fn off(m: &crate::machine::Machine) -> Result<()> {
    if m.running() {
        bail!("Switch the printer off first (scribbler stop {}): a chip's program is chosen for its next start.", m.id);
    }
    if !crate::runner::wait_gone(&m.dir, Duration::from_secs(10)) {
        bail!("The printer's run has not ended yet; try again in a moment.");
    }
    Ok(())
}

/// `use_version` on a printer that is off.
pub fn use_on(m: &crate::machine::Machine, chip: &str, which: &str) -> Result<String> {
    off(m)?;
    use_version(&m.dir, chip, which)
}

/// `forget` on a printer that is off.
pub fn forget_on(m: &crate::machine::Machine, chip: &str, which: &[String]) -> Result<Vec<String>> {
    off(m)?;
    forget(&m.dir, chip, which)
}

/// An entry in a few words: its version, else what the loader reports, else its size.
pub fn label(e: &Value) -> String {
    e["version"].as_str().or(e["reports"].as_str()).map(str::to_string).unwrap_or_else(|| format!("{} bytes", e["size"]))
}

/// For the window: each chip with a history - {"chip", "program" (the newest entry's label),
/// "date", "how", "versions" (entries), "entries" (newest first, each with "current" and "gone")}.
pub fn summary(printer: &Path) -> Value {
    let mut out = Vec::new();
    for chip in chips(printer) {
        let index = read(printer, &chip);
        let all = entries(&index);
        let Some(newest) = all.last() else { continue };
        let list: Vec<Value> = all.iter().rev().enumerate().map(|(i, e)| {
            let mut e = e.clone();
            e["label"] = json!(label(&e));
            e["current"] = json!(i == 0);
            e["gone"] = json!(entry_file(printer, &chip, &e).is_none());
            e
        }).collect();
        out.push(json!({"chip": chip, "program": label(newest), "date": newest["date"], "time": newest["time"], "how": newest["how"], "versions": all.len(), "entries": list}));
    }
    json!(out)
}

/// The runner's watch over a running printer's chips: looks at each one's program at the start,
/// every second, and at the end (when dropped), adding what is new (`look`).
pub struct Watch {
    printer: PathBuf,
    chips: Vec<(String, PathBuf, String)>,
    run: f64,
    seen: Vec<Option<(u64, Option<SystemTime>, bool)>>,
    last: Instant,
}

impl Watch {
    /// `chips`: each chip whose loader takes a program - its name, its firmware package's file,
    /// the half of the version its loader reports ("" where not Creality's).
    pub fn new(printer: &Path, chips: Vec<(String, PathBuf, String)>) -> Watch {
        let mut w = Watch { printer: printer.to_path_buf(), seen: vec![None; chips.len()], chips, run: now(), last: Instant::now() };
        w.look_all(HOW_FOUND);
        w
    }

    fn look_all(&mut self, how: &str) {
        for (i, (chip, package, loader)) in self.chips.iter().enumerate() {
            let (file, partial) = program(&self.printer, chip);
            let md = std::fs::metadata(&file).ok();
            let now = (md.as_ref().map_or(0, |m| m.len()), md.and_then(|m| m.modified().ok()), partial.exists());
            if self.seen[i] == Some(now) {
                continue;
            }
            self.seen[i] = Some(now);
            match look(&self.printer, chip, Some(package), loader, how, Some(self.run)) {
                Ok(Some(e)) => println!("chip \"{chip}\": a new program, {} ({}), kept in its history as {}", label(&e), e["sha256"].as_str().map_or("", |s| &s[..12]), e["stamp"].as_str().unwrap_or("")),
                Ok(None) => {}
                Err(e) => eprintln!("chip \"{chip}\": its program's history could not be written: {e:#}"),
            }
        }
    }

    /// Called often (the runner's loop): looks once a second.
    pub fn tick(&mut self) {
        if self.last.elapsed() >= Duration::from_secs(1) {
            self.last = Instant::now();
            self.look_all(HOW_FLASHED);
        }
    }
}

impl Drop for Watch {
    fn drop(&mut self) {
        self.look_all(HOW_FLASHED);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn printer(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("scribbler-flashhist-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("fw")).unwrap();
        std::fs::create_dir_all(d.join(crate::runner::CHIP_FLASH)).unwrap();
        d
    }

    fn prog(tag: &[u8]) -> Vec<u8> {
        let mut p = vec![0u8; 0x300];
        p[0x200..0x20c].copy_from_slice(tag);
        p
    }

    fn flash(d: &Path, data: &[u8]) {
        std::fs::write(d.join("chip-flash/mcu.bin"), data).unwrap();
    }

    #[test]
    fn a_chip_never_flashed_has_no_history() {
        let d = printer("never");
        std::fs::write(d.join("fw/mcu.bin"), prog(b"mcu0_005_000")).unwrap();
        assert!(look(&d, "mcu", Some(&d.join("fw/mcu.bin")), "mcu0_001_G32", HOW_FLASHED, None).unwrap().is_none());
        assert!(!dir(&d, "mcu").exists() && entries(&read(&d, "mcu")).is_empty());
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn only_a_different_complete_program_is_added() {
        let d = printer("rule");
        let pkg = d.join("fw/mcu0_001_G32-mcu0_005_000.bin");
        std::fs::write(&pkg, prog(b"mcu0_005_000")).unwrap();
        let look = |how| look(&d, "mcu", Some(&pkg), "mcu0_001_G32", how, Some(0.0)).unwrap();
        // the first flash: the factory's program by reference, then the new one, copied
        flash(&d, &prog(b"mcu0_021_000"));
        let e = look(HOW_FLASHED).expect("the first flash is an entry");
        let index = read(&d, "mcu");
        let all = entries(&index);
        assert_eq!(all.len(), 2);
        assert_eq!((all[0]["stamp"].as_str(), all[0]["ref"].as_str(), all[0]["file"].is_null()), (Some(FACTORY), Some("fw/mcu0_001_G32-mcu0_005_000.bin"), true));
        assert_eq!(all[0]["reports"], "mcu0_001_G32-mcu0_005_000");
        assert_eq!(e["reports"], "mcu0_001_G32-mcu0_021_000");
        let copy = dir(&d, "mcu").join(e["file"].as_str().unwrap());
        assert_eq!(std::fs::read(&copy).unwrap(), prog(b"mcu0_021_000"));
        assert!(e["stamp"].as_str().unwrap().ends_with(&e["sha256"].as_str().unwrap()[..8]));
        // the same program again (a power cycle, a re-flash of the same build): nothing
        flash(&d, &prog(b"mcu0_021_000"));
        assert!(look(HOW_FLASHED).is_none());
        // half-written: not looked at; complete again and different: added
        std::fs::write(d.join("chip-flash/mcu.bin.partial"), b"").unwrap();
        flash(&d, &prog(b"mcu0_022_000"));
        assert!(look(HOW_FLASHED).is_none());
        std::fs::remove_file(d.join("chip-flash/mcu.bin.partial")).unwrap();
        assert!(look(HOW_FLASHED).is_some());
        // back to an earlier program: an entry, naming the earlier copy again
        flash(&d, &prog(b"mcu0_021_000"));
        let again = look(HOW_FLASHED).unwrap();
        assert_eq!(again["file"], e["file"]);
        assert_eq!(std::fs::read_dir(dir(&d, "mcu")).unwrap().count(), 3, "two copies and the index");
        // an erased chip (an empty file): no entry
        flash(&d, b"");
        assert!(look(HOW_FLASHED).is_none());
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn use_and_forget() {
        let d = printer("use");
        let pkg = d.join("fw/mcu.bin");
        std::fs::write(&pkg, prog(b"mcu0_005_000")).unwrap();
        flash(&d, &prog(b"mcu0_021_000"));
        // a printer from before the history: its flashed program found at the first start
        let found = look(&d, "mcu", Some(&pkg), "", HOW_FOUND, None).unwrap().unwrap();
        assert_eq!(found["how"], HOW_FOUND);
        // back to the factory's: the chip-flash file goes, and that is an entry (by reference)
        use_version(&d, "mcu", "factory").unwrap();
        assert!(!d.join("chip-flash/mcu.bin").exists());
        let index = read(&d, "mcu");
        let newest = entries(&index).last().unwrap();
        assert_eq!((newest["how"].as_str(), newest["ref"].as_str()), (Some(HOW_USE), Some("fw/mcu.bin")));
        // the factory's again: nothing new
        assert!(use_version(&d, "mcu", "factory").unwrap().contains("already"));
        assert_eq!(entries(&read(&d, "mcu")).len(), 3);
        // the flashed one back, by its stamp (a beginning of one that fits two entries is refused)
        assert!(use_version(&d, "mcu", "20").is_err());
        use_version(&d, "mcu", found["stamp"].as_str().unwrap()).unwrap();
        assert_eq!(std::fs::read(d.join("chip-flash/mcu.bin")).unwrap(), prog(b"mcu0_021_000"));
        assert_eq!(entries(&read(&d, "mcu")).len(), 4);
        // forget: never the newest; the copy stays while an entry names it
        let newest = entries(&read(&d, "mcu")).last().unwrap()["stamp"].as_str().unwrap().to_string();
        assert!(forget(&d, "mcu", &[newest]).is_err());
        let gone = forget(&d, "mcu", &["old".to_string()]).unwrap();
        assert_eq!(gone.len(), 2);
        let index = read(&d, "mcu");
        assert_eq!(entries(&index).len(), 2);
        assert!(entry_file(&d, "mcu", entries(&index).last().unwrap()).is_some(), "the newest's copy is kept");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_factory_program_is_copied_before_the_package_changes() {
        let d = printer("keep");
        let pkg = d.join("fw/at32f415.bin");
        std::fs::write(&pkg, b"old package program").unwrap();
        flash(&d, b"a flashed program");
        look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap();
        keep_factory(&d);
        std::fs::write(&pkg, b"the update's program").unwrap();
        let index = read(&d, "mcu");
        let f = &entries(&index)[0];
        assert!(f["ref"].is_null() && f["was"] == "fw/at32f415.bin");
        assert_eq!(std::fs::read(entry_file(&d, "mcu", f).unwrap()).unwrap(), b"old package program");
        // the update's program, once the chip runs it (no chip-flash file): an entry by reference
        std::fs::remove_file(d.join("chip-flash/mcu.bin")).unwrap();
        let e = look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().unwrap();
        assert_eq!((e["how"].as_str(), e["ref"].as_str()), (Some(HOW_FACTORY), Some("fw/at32f415.bin")));
        assert!(summary(&d)[0]["versions"] == 3);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_hex_package_and_the_same_program_flashed_are_one_program() {
        let d = printer("hex");
        // two data records at 0x08008000 with a gap, then the end
        let hex = ":020000040800F2\n:0480000001020304F2\n:02800600AABBF7\n:00000001FF\n";
        std::fs::write(d.join("fw/eBoard.hex"), hex).unwrap();
        assert_eq!(image(&d.join("fw/eBoard.hex")).unwrap(), [1, 2, 3, 4, 0xff, 0xff, 0xaa, 0xbb]);
        let pkg = d.join("fw/eBoard.hex");
        flash(&d, &[1, 2, 3, 4, 0xff, 0xff, 0xaa, 0xbb]);
        assert!(look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_none(), "the package's own program flashed: no second entry");
        assert_eq!(entries(&read(&d, "mcu")).len(), 1);
        flash(&d, &[9, 9]);
        assert!(look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_some());
        use_version(&d, "mcu", "factory").unwrap();
        assert!(!d.join("chip-flash/mcu.bin").exists());
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn dates() {
        assert_eq!(date(1796456472.0), ("2026-12-05 07:41:12 UTC".to_string(), "2026-12-05T07-41-12".to_string()));
    }
}
