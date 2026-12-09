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
//! the rule does not depend on which tool flashed or how: the runner looks at its start, at its
//! end, and while the printer runs whenever the operating system says something changed in
//! `chip-flash` (`Watch`).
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

pub(crate) fn sha256(data: &[u8]) -> String {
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
pub(crate) fn date(t: f64) -> (String, String) {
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
pub(crate) fn entry_file(printer: &Path, chip: &str, e: &Value) -> Option<PathBuf> {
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
pub(crate) fn image(path: &Path) -> Option<Vec<u8>> {
    image_at(path).map(|(_, d)| d)
}

/// The same, with the address the file says its first byte is at (an Intel HEX file's lowest
/// address; None for a binary, which says nothing of where it goes).
pub(crate) fn image_at(path: &Path) -> Option<(Option<u32>, Vec<u8>)> {
    let raw = std::fs::read(path).ok()?;
    if !path.extension().is_some_and(|e| e.eq_ignore_ascii_case("hex")) {
        return Some((None, raw));
    }
    let hex = |b: &[u8]| std::str::from_utf8(b).ok().and_then(|t| u8::from_str_radix(t, 16).ok());
    let (mut base, mut parts): (u32, Vec<(u32, Vec<u8>)>) = (0, Vec::new());
    for line in raw.split(|&b| b == b'\n') {
        let Some(rec) = line.trim_ascii().strip_prefix(b":").and_then(|h| h.chunks_exact(2).map(hex).collect::<Option<Vec<u8>>>()) else {
            continue;
        };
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
    Some((Some(low), out))
}

/// The facts of a program, as an entry, without its stamp and place.
fn facts(data: &[u8], sha: &str, loader: &str, time: f64, how: &str, run: Option<f64>) -> Value {
    let (version, reports) = says(data, loader);
    let mut e =
        json!({"time": time, "date": date(time).0, "sha256": sha, "size": data.len(), "version": version, "reports": reports, "how": how});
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
    let rel = |p: &Path| {
        p.strip_prefix(printer).map(|r| r.to_string_lossy().replace('\\', "/")).unwrap_or_else(|_| p.to_string_lossy().to_string())
    };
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
    // (the flash as it is - a program flashed over a longer one keeps the older one's end after it - and the program
    // in it; a package's file is the program itself, its SHA-256 the factory entry's)
    let (raw, data) = (data, if is_package { data } else { program_of(data) });
    if data.is_empty() {
        return Ok(None); // an erased chip: no program to keep
    }
    let sha = sha256(data);
    // the first part of a program the history knows, the rest erased: a flash cut off half-way whose `.partial`
    // mark was lost (an emulator build from before the GD32H737's fix dropped it at the chip's reset): no entry
    if !is_package && !entries(&index).iter().any(|e| e["sha256"] == sha.as_str()) {
        let others =
            entries(&index).iter().rev().filter_map(|e| entry_file(printer, chip, e).and_then(|f| image(&f)).map(|d| (label(e), d)));
        if let Some((of, _)) = others
            .chain(pkg.iter().map(|(_, d)| ("the firmware package's own program".to_string(), d.clone())))
            .find(|(_, whole)| strict_prefix(raw, whole))
        {
            println!("chip \"{chip}\": its program is the first {} bytes of {of}, the rest erased: a flash cut off, not kept as a new program in its history", written_len(raw));
            return Ok(None);
        }
    }
    // (the newest entry, kept by a version that took the flash's stale end along: the same program all the same)
    let same = |e: &Value| {
        e["sha256"] == sha.as_str() || entry_file(printer, chip, e).and_then(|f| image(&f)).is_some_and(|d| sha256(program_of(&d)) == sha)
    };
    if entries(&index).last().is_some_and(same) {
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
    let previous = entries(&index).last().cloned();
    index["entries"].as_array_mut().unwrap().push(e.clone());
    save(printer, chip, &index)?;
    // the user is told of a flash (flashnote.rs: not of the factory's entry, nor of one found)
    crate::flashnote::added(printer, chip, &e, previous.as_ref());
    Ok(Some(e))
}

/// The length a Creality program says it has: the upper half of the 32-bit word at +0x20C, after its version at
/// +0x200 ("mcu0_005_000"; 25 of 25 of Creality's GD32 programs checked say their exact length there, some others
/// 0). None where that is not plausible: no such version, below 0x210, not a multiple of 4, or longer than the image.
pub fn stated_len(data: &[u8]) -> Option<usize> {
    let version = data.get(0x200..0x20c)?;
    if !(version.iter().all(u8::is_ascii_graphic) && version[4] == b'_' && version[8] == b'_') {
        return None;
    }
    let n = (u32::from_le_bytes(data.get(0x20c..0x210)?.try_into().ok()?) >> 16) as usize;
    (n >= 0x210 && n.is_multiple_of(4) && n <= data.len()).then_some(n)
}

/// The program in an image of a chip's program area: as long as it says it is (`stated_len`), else up to its last
/// byte that is not erased. (Cut at the erased end, a program flashed over a longer one would keep the end of the
/// older one: real flash is erased only where the loader writes.)
pub fn program_of(data: &[u8]) -> &[u8] {
    &data[..stated_len(data).unwrap_or_else(|| written_len(data))]
}

/// How much of a program's image is written: up to its last byte that is not 0xFF (erased flash).
pub fn written_len(data: &[u8]) -> usize {
    data.iter().rposition(|&b| b != 0xff).map_or(0, |i| i + 1)
}

/// `part` is the beginning of `whole` and less than it, the rest of `part` erased: what a flash
/// cut off half-way leaves.
pub fn strict_prefix(part: &[u8], whole: &[u8]) -> bool {
    let n = written_len(part);
    n < written_len(whole) && whole.len() >= n && part[..n] == whole[..n]
}

/// The chips with a history or a flashed program in the printer's folder.
pub fn chips(printer: &Path) -> Vec<String> {
    let mut out: Vec<String> = std::fs::read_dir(flash_dir(printer).join(HISTORY))
        .into_iter()
        .flatten()
        .flatten()
        .filter(|e| e.path().is_dir())
        .map(|e| e.file_name().to_string_lossy().to_string())
        .collect();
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
    let hits: Vec<&Value> = all
        .iter()
        .filter(|e| {
            e["stamp"].as_str().is_some_and(|s| s.starts_with(which))
                || e["sha256"].as_str().is_some_and(|s| which.len() >= 6 && s.starts_with(which))
        })
        .collect();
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
        let from = entry_file(printer, chip, &e)
            .ok_or_else(|| anyhow!("the program of {} is gone (its file is missing or changed)", e["stamp"].as_str().unwrap_or("?")))?;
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
        let list: Vec<Value> = all
            .iter()
            .rev()
            .enumerate()
            .map(|(i, e)| {
                let mut e = e.clone();
                e["label"] = json!(label(&e));
                e["current"] = json!(i == 0);
                e["gone"] = json!(entry_file(printer, &chip, &e).is_none());
                e
            })
            .collect();
        out.push(json!({"chip": chip, "program": label(newest), "date": newest["date"], "time": newest["time"], "how": newest["how"], "versions": all.len(), "entries": list}));
    }
    json!(out)
}

/// The runner's watch over a running printer's chips: looks at each one's program at the start
/// and at the end (when dropped), and in between whenever the operating system reports a change
/// to a chip's files in `chip-flash` (inotify, FSEvents, ReadDirectoryChangesW: the `notify`
/// crate), once that chip's changes have settled (`SETTLE`); while nothing changes, nothing is
/// looked at. The folder is watched, not the files, so a program written as a temporary file
/// and renamed over the old one is seen like one written in place. Where the system cannot watch
/// the folder (no watches left, some network file systems) or loses track of it (its queue
/// overflowed), the watch says so once in the printer's log and looks once a second instead for
/// the rest of the run, as before.
pub struct Watch {
    printer: PathBuf,
    chips: Vec<(String, PathBuf, String)>,
    run: f64,
    seen: Vec<Option<(u64, Option<SystemTime>, bool)>>,
    mode: Mode,
    /// how often each chip's program was looked at (`look`), for the tests
    looks: Vec<usize>,
}

/// A chip's changes have settled when none came for this long (a flash writes a temporary file,
/// renames it and removes the `.partial` mark: a burst of events, one look).
const SETTLE: Duration = Duration::from_millis(100);

type Events = std::sync::mpsc::Receiver<notify::Result<notify::Event>>;

enum Mode {
    /// The system's watch over `chip-flash`: its events, and for each chip when its last one came.
    Events { _watcher: notify::RecommendedWatcher, events: Events, due: Vec<Option<Instant>> },
    /// Once a second, each chip's file looked at (size, time, mark); `None`: at once.
    Poll { last: Option<Instant> },
}

/// The system's watch over the folder: its events arrive on the receiver.
fn watch_folder(folder: &Path) -> notify::Result<(notify::RecommendedWatcher, Events)> {
    use notify::Watcher;
    let (tx, rx) = std::sync::mpsc::channel();
    let mut w = notify::recommended_watcher(move |ev| {
        let _ = tx.send(ev);
    })?;
    w.watch(folder, notify::RecursiveMode::NonRecursive)?;
    Ok((w, rx))
}

impl Watch {
    /// `chips`: each chip whose loader takes a program - its name, its firmware package's file,
    /// the half of the version its loader reports ("" where not Creality's).
    pub fn new(printer: &Path, chips: Vec<(String, PathBuf, String)>) -> Watch {
        Watch::start(printer, chips, watch_folder)
    }

    fn start(
        printer: &Path,
        chips: Vec<(String, PathBuf, String)>,
        watch: impl FnOnce(&Path) -> notify::Result<(notify::RecommendedWatcher, Events)>,
    ) -> Watch {
        let n = chips.len();
        let mut w = Watch {
            printer: printer.to_path_buf(),
            seen: vec![None; n],
            chips,
            run: now(),
            mode: Mode::Poll { last: Some(Instant::now()) },
            looks: vec![0; n],
        };
        if n > 0 {
            // the watch first, then the first look: nothing written in between is missed
            let folder = flash_dir(printer);
            match std::fs::create_dir_all(&folder).map_err(notify::Error::io).and_then(|_| watch(&folder)) {
                Ok((watcher, events)) => w.mode = Mode::Events { _watcher: watcher, events, due: vec![None; n] },
                Err(e) => w.fall_back_to_polling(&format!("the system cannot watch it ({e})")),
            }
        }
        w.poll(HOW_FOUND);
        w
    }

    fn look_one(&mut self, i: usize, how: &str) {
        let (chip, package, loader) = &self.chips[i];
        self.looks[i] += 1;
        match look(&self.printer, chip, Some(package), loader, how, Some(self.run)) {
            Ok(Some(e)) => println!(
                "chip \"{chip}\": a new program, {} ({}), kept in its history as {}",
                label(&e),
                e["sha256"].as_str().map_or("", |s| &s[..12]),
                e["stamp"].as_str().unwrap_or("")
            ),
            Ok(None) => {}
            Err(e) => eprintln!("chip \"{chip}\": its program's history could not be written: {e:#}"),
        }
    }

    /// Each chip whose file, or its mark, changed since the last poll (size, time, mark).
    fn poll(&mut self, how: &str) {
        for i in 0..self.chips.len() {
            let (file, partial) = program(&self.printer, &self.chips[i].0);
            let md = std::fs::metadata(&file).ok();
            let now = (md.as_ref().map_or(0, |m| m.len()), md.and_then(|m| m.modified().ok()), partial.exists());
            if self.seen[i] != Some(now) {
                self.seen[i] = Some(now);
                self.look_one(i, how);
            }
        }
    }

    /// From now on until the run ends: once a second, starting at once (what changed meanwhile is found).
    fn fall_back_to_polling(&mut self, why: &str) {
        println!(
            "the chips' program history: {} - {why}; looking at it once a second for the rest of this run instead",
            flash_dir(&self.printer).display()
        );
        self.seen = vec![None; self.chips.len()];
        self.mode = Mode::Poll { last: None };
    }

    /// One event of the system's watch: the chips whose files it names are due for a look once
    /// their events settle.
    fn take(&mut self, ev: notify::Result<notify::Event>) {
        use notify::event::{AccessKind, AccessMode, EventKind, ModifyKind};
        if !matches!(self.mode, Mode::Events { .. }) {
            return; // (the rest of a batch after the watch gave up)
        }
        let ev = match ev {
            Ok(ev) if ev.need_rescan() => return self.fall_back_to_polling("the system lost track of its changes (its queue overflowed)"),
            Ok(ev) => ev,
            Err(e) => return self.fall_back_to_polling(&format!("the system's watch over it failed ({e})")),
        };
        // a file opened or read (a look of ours, a chip's emulator loading its program): no change
        if matches!(ev.kind, EventKind::Access(a) if a != AccessKind::Close(AccessMode::Write)) {
            return;
        }
        let folder = flash_dir(&self.printer);
        if ev.paths.contains(&folder) && matches!(ev.kind, EventKind::Remove(_) | EventKind::Modify(ModifyKind::Name(_))) {
            return self.fall_back_to_polling("the folder itself was moved or removed");
        }
        let Mode::Events { due, .. } = &mut self.mode else { return };
        let at = Instant::now();
        for (i, (chip, _, _)) in self.chips.iter().enumerate() {
            let own = format!("{chip}.bin");
            // <chip>.bin, <chip>.bin.partial, and the temporary files a program is written as (<chip>.bin.new, .XXXXXX)
            let named = ev.paths.iter().any(|p| {
                p.file_name()
                    .and_then(|n| n.to_str())
                    .is_some_and(|n| n == own || n.strip_prefix(own.as_str()).is_some_and(|r| r.starts_with('.')))
            });
            if named || ev.paths.is_empty() {
                due[i] = Some(at);
            }
        }
    }

    /// Called often (the runner's loop): takes the system's events and looks at each chip whose
    /// changes have settled (or, without the system's watch, at all once a second).
    pub fn tick(&mut self) {
        let mut got = Vec::new();
        let mut ended = false;
        if let Mode::Events { events, .. } = &self.mode {
            loop {
                match events.try_recv() {
                    Ok(ev) => got.push(ev),
                    Err(std::sync::mpsc::TryRecvError::Empty) => break,
                    Err(std::sync::mpsc::TryRecvError::Disconnected) => {
                        ended = true;
                        break;
                    }
                }
            }
        }
        for ev in got {
            self.take(ev);
        }
        if ended && matches!(self.mode, Mode::Events { .. }) {
            self.fall_back_to_polling("the system's watch over it ended");
        }
        match &mut self.mode {
            Mode::Poll { last } => {
                if last.is_none_or(|l| l.elapsed() >= Duration::from_secs(1)) {
                    *last = Some(Instant::now());
                    self.poll(HOW_FLASHED);
                }
            }
            Mode::Events { due, .. } => {
                let settled: Vec<usize> = (0..due.len()).filter(|&i| due[i].is_some_and(|t| t.elapsed() >= SETTLE)).collect();
                for &i in &settled {
                    due[i] = None;
                }
                for i in settled {
                    self.look_one(i, HOW_FLASHED);
                }
            }
        }
    }
}

impl Drop for Watch {
    /// The run's end: every chip looked at once more, whatever the watch saw (a safety net).
    fn drop(&mut self) {
        for i in 0..self.chips.len() {
            self.look_one(i, HOW_FLASHED);
        }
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
        assert_eq!(
            (all[0]["stamp"].as_str(), all[0]["ref"].as_str(), all[0]["file"].is_null()),
            (Some(FACTORY), Some("fw/mcu0_001_G32-mcu0_005_000.bin"), true)
        );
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
        assert!(
            look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_none(),
            "the package's own program flashed: no second entry"
        );
        assert_eq!(entries(&read(&d, "mcu")).len(), 1);
        flash(&d, &[9, 9]);
        assert!(look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_some());
        use_version(&d, "mcu", "factory").unwrap();
        assert!(!d.join("chip-flash/mcu.bin").exists());
        let _ = std::fs::remove_dir_all(&d);
    }

    // --- the watch: real files in a folder, the system's notice of them ---

    fn chip(d: &Path, name: &str) -> (String, PathBuf, String) {
        let pkg = d.join(format!("fw/{name}.bin"));
        std::fs::write(&pkg, prog(b"mcu0_005_000")).unwrap();
        (name.to_string(), pkg, String::new())
    }

    fn count(d: &Path, chip: &str) -> usize {
        entries(&read(d, chip)).len()
    }

    /// The runner's loop, for at most `secs`, until the chip's history has `n` entries.
    fn until(w: &mut Watch, d: &Path, chip: &str, n: usize, secs: f64) -> bool {
        let t = Instant::now();
        while t.elapsed().as_secs_f64() < secs {
            w.tick();
            if count(d, chip) == n {
                return true;
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        false
    }

    /// The runner's loop for a while, whatever happens.
    fn idle(w: &mut Watch, ms: u64) {
        let t = Instant::now();
        while t.elapsed() < Duration::from_millis(ms) {
            w.tick();
            std::thread::sleep(Duration::from_millis(20));
        }
    }

    /// As a loader writes a whole program: a temporary file, renamed over the program's.
    fn flash_whole(d: &Path, chip: &str, data: &[u8]) {
        let tmp = d.join(format!("chip-flash/{chip}.bin.Q7XK2Z"));
        std::fs::write(&tmp, data).unwrap();
        std::fs::rename(&tmp, d.join(format!("chip-flash/{chip}.bin"))).unwrap();
    }

    #[test]
    fn the_watch_sees_a_program_written_whole() {
        let d = printer("w-whole");
        // a printer from before the folder existed: the watch makes it
        std::fs::remove_dir_all(d.join("chip-flash")).unwrap();
        let mut w = Watch::new(&d, vec![chip(&d, "mcu")]);
        assert!(matches!(w.mode, Mode::Events { .. }), "the system's watch is set up");
        assert_eq!(w.looks, [1], "one look at the start");
        // nothing changes: nothing looked at
        idle(&mut w, 300);
        assert_eq!(w.looks, [1]);
        flash(&d, &prog(b"mcu0_021_000"));
        let t = Instant::now();
        assert!(until(&mut w, &d, "mcu", 2, 5.0), "the factory's and the flashed program");
        assert!(t.elapsed() < Duration::from_millis(1500), "seen within a moment ({:?})", t.elapsed());
        drop(w);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_watch_waits_for_the_partial_mark_to_go() {
        let d = printer("w-partial");
        let mut w = Watch::new(&d, vec![chip(&d, "mcu")]);
        std::fs::write(d.join("chip-flash/mcu.bin.partial"), b"").unwrap();
        flash(&d, b"half a program"); // in place
        idle(&mut w, 400);
        assert!(w.looks[0] >= 2, "looked at");
        assert_eq!(count(&d, "mcu"), 0, "a half-written program is no entry");
        flash_whole(&d, "mcu", &prog(b"mcu0_021_000"));
        std::fs::remove_file(d.join("chip-flash/mcu.bin.partial")).unwrap();
        assert!(until(&mut w, &d, "mcu", 2, 5.0));
        assert_eq!(
            std::fs::read(entry_file(&d, "mcu", entries(&read(&d, "mcu")).last().unwrap()).unwrap()).unwrap(),
            prog(b"mcu0_021_000")
        );
        drop(w);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_watch_sees_renames_over_and_several_flashes_in_a_run() {
        let d = printer("w-rename");
        flash(&d, &prog(b"mcu0_021_000"));
        // a program there at the start: found
        let mut w = Watch::new(&d, vec![chip(&d, "mcu")]);
        assert_eq!(count(&d, "mcu"), 2);
        assert_eq!(entries(&read(&d, "mcu"))[1]["how"], HOW_FOUND);
        flash_whole(&d, "mcu", &prog(b"mcu0_022_000"));
        assert!(until(&mut w, &d, "mcu", 3, 5.0));
        flash_whole(&d, "mcu", &prog(b"mcu0_023_000"));
        assert!(until(&mut w, &d, "mcu", 4, 5.0));
        // as `use` writes it (<chip>.bin.new, renamed): back to the first, naming its copy again
        let tmp = d.join("chip-flash/mcu.bin.new");
        std::fs::write(&tmp, prog(b"mcu0_021_000")).unwrap();
        std::fs::rename(&tmp, d.join("chip-flash/mcu.bin")).unwrap();
        assert!(until(&mut w, &d, "mcu", 5, 5.0));
        let index = read(&d, "mcu");
        assert_eq!(entries(&index)[4]["file"], entries(&index)[1]["file"]);
        assert!(entries(&index)[2..].iter().all(|e| e["how"] == HOW_FLASHED));
        drop(w);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_watch_looks_only_at_the_chip_that_changed() {
        let d = printer("w-two");
        let mut w = Watch::new(&d, vec![chip(&d, "mcu"), chip(&d, "nozzle_mcu")]);
        flash_whole(&d, "nozzle_mcu", &prog(b"noz0_021_000"));
        assert!(until(&mut w, &d, "nozzle_mcu", 2, 5.0));
        idle(&mut w, 300);
        assert_eq!(w.looks[0], 1, "mcu's files did not change: not looked at");
        assert_eq!(count(&d, "mcu"), 0);
        flash_whole(&d, "mcu", &prog(b"mcu0_021_000"));
        flash_whole(&d, "nozzle_mcu", &prog(b"noz0_022_000"));
        assert!(until(&mut w, &d, "mcu", 2, 5.0));
        assert!(until(&mut w, &d, "nozzle_mcu", 3, 5.0));
        // a file of another name in the folder: nobody's
        std::fs::write(d.join("chip-flash/mcu-option-bytes.dat"), b"x").unwrap();
        let before = w.looks.clone();
        idle(&mut w, 300);
        assert_eq!(w.looks, before);
        drop(w);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_burst_of_events_is_one_look() {
        let d = printer("w-burst");
        let mut w = Watch::new(&d, vec![chip(&d, "mcu")]);
        // a program written in many small pieces into a temporary file, then renamed, then the mark removed
        std::fs::write(d.join("chip-flash/mcu.bin.partial"), b"").unwrap();
        let tmp = d.join("chip-flash/mcu.bin.tmp");
        {
            use std::io::Write;
            let mut f = std::fs::File::create(&tmp).unwrap();
            for piece in prog(b"mcu0_021_000").chunks(16) {
                f.write_all(piece).unwrap();
                f.flush().unwrap();
            }
        }
        std::fs::rename(&tmp, d.join("chip-flash/mcu.bin")).unwrap();
        std::fs::remove_file(d.join("chip-flash/mcu.bin.partial")).unwrap();
        assert!(until(&mut w, &d, "mcu", 2, 5.0));
        idle(&mut w, 300);
        assert_eq!(w.looks, [2], "the start's look and one for the whole burst");
        drop(w);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn without_the_systems_watch_it_looks_once_a_second() {
        // the watch cannot be set up (no inotify watches left, a network file system ...)
        let d = printer("w-poll");
        let mut w = Watch::start(&d, vec![chip(&d, "mcu")], |_| Err(notify::Error::generic("no watches left")));
        assert!(matches!(w.mode, Mode::Poll { .. }));
        flash(&d, &prog(b"mcu0_021_000"));
        assert!(until(&mut w, &d, "mcu", 2, 5.0));
        drop(w);
        // the system loses track of the folder (its queue overflowed) after a change it did not report
        let d2 = printer("w-overflow");
        let mut w = Watch::new(&d2, vec![chip(&d2, "mcu")]);
        assert!(matches!(w.mode, Mode::Events { .. }));
        w.take(Ok(notify::Event::new(notify::EventKind::Other).set_flag(notify::event::Flag::Rescan)));
        assert!(matches!(w.mode, Mode::Poll { .. }));
        w.take(Err(notify::Error::generic("and then some"))); // said once: still polling, nothing else
        flash(&d2, &prog(b"mcu0_021_000"));
        assert!(until(&mut w, &d2, "mcu", 2, 5.0));
        drop(w);
        // and the run's end looks, whatever the watch saw
        let w = Watch::start(&d2, vec![chip(&d2, "mcu")], |_| Err(notify::Error::generic("no watches left")));
        flash(&d2, &prog(b"mcu0_022_000"));
        drop(w);
        assert_eq!(count(&d2, "mcu"), 3);
        let _ = std::fs::remove_dir_all(&d);
        let _ = std::fs::remove_dir_all(&d2);
    }

    #[test]
    fn a_program_cut_off_is_no_new_entry() {
        let d = printer("prefix");
        let pkg = d.join("fw/mcu.bin");
        std::fs::write(&pkg, prog(b"mcu0_005_000")).unwrap();
        let mut whole: Vec<u8> = (0..4096u32).map(|i| (i * 7 % 251) as u8).collect();
        whole[100] = 0x55;
        flash(&d, &whole);
        assert!(look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_some());
        // its first 1 KiB, the rest erased (as a flasher killed half-way leaves it), without the .partial mark
        let mut cut = whole[..1024].to_vec();
        cut.extend(std::iter::repeat_n(0xffu8, 3072));
        flash(&d, &cut);
        assert!(
            look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_none(),
            "a strict prefix of a known program is not an entry"
        );
        assert_eq!(entries(&read(&d, "mcu")).len(), 2);
        // ... nor of the package's own
        flash(&d, &prog(b"mcu0_005_000")[..0x210]);
        assert!(look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_none());
        // a program that differs is one, also a shorter one
        let mut other = whole[..1024].to_vec();
        other[10] ^= 1;
        flash(&d, &other);
        assert!(look(&d, "mcu", Some(&pkg), "", HOW_FLASHED, None).unwrap().is_some());
        assert!(strict_prefix(&[1, 2, 0xff], &[1, 2, 3]) && !strict_prefix(&[1, 2, 3], &[1, 2, 3]) && !strict_prefix(&[1, 3], &[1, 2, 3]));
        assert_eq!(written_len(&[1, 0xff, 2, 0xff, 0xff]), 3);
        let _ = std::fs::remove_dir_all(&d);
    }

    /// A program flashed over a longer one: the flash keeps the older one's end after it (the loader erases only the
    /// pages it writes). The program is as long as it says at +0x20C, so it is the package's program again - its
    /// entry names the package, with the program's size - and an entry an older version kept with that end is the
    /// same program, not a new one.
    #[test]
    fn a_program_is_as_long_as_it_says() {
        let d = printer("length");
        let sized = |tag: &[u8], n: usize, fill: u8| {
            let mut p = vec![fill; n];
            p[0x200..0x20c].copy_from_slice(tag);
            p[0x20c..0x210].copy_from_slice(&(((n as u32) << 16) | 0x5a3c).to_le_bytes());
            p
        };
        let stock = sized(b"mcu0_005_000", 0x400, 0x11);
        let longer = sized(b"mcu0_021_000", 0x800, 0x22);
        let pkg = d.join("fw/mcu0_001_G32-mcu0_005_000.bin");
        std::fs::write(&pkg, &stock).unwrap();
        let look = |how| look(&d, "mcu", Some(&pkg), "mcu0_001_G32", how, Some(0.0)).unwrap();
        flash(&d, &longer);
        assert!(look(HOW_FLASHED).is_some());
        let mut over = longer.clone();
        over[..0x400].copy_from_slice(&stock);
        flash(&d, &over);
        let back = look(HOW_FLASHED).expect("the stock program back is an entry");
        assert_eq!((back["ref"].as_str(), back["size"].as_u64()), (Some("fw/mcu0_001_G32-mcu0_005_000.bin"), Some(0x400)));
        assert_eq!(back["sha256"], sha256(&stock));
        // the same flash again: nothing
        assert!(look(HOW_FLASHED).is_none());
        // a newest entry kept whole by an older version (the stale end in its copy and its SHA-256): the same program
        let mut index = read(&d, "mcu");
        std::fs::write(dir(&d, "mcu").join("older.bin"), &over).unwrap();
        index["entries"]
            .as_array_mut()
            .unwrap()
            .push(json!({"stamp": "older", "file": "older.bin", "sha256": sha256(&over), "how": HOW_FLASHED}));
        save(&d, "mcu", &index).unwrap();
        assert!(look(HOW_FLASHED).is_none());
        // what is plausible: a version at +0x200, at least 0x210 bytes, whole words, within the image
        assert_eq!((stated_len(&stock), program_of(&over)), (Some(0x400), &stock[..]));
        let said = |n: u32, tag: &[u8]| {
            let mut p = stock.clone();
            p[0x200..0x20c].copy_from_slice(tag);
            p[0x20e..0x210].copy_from_slice(&(n as u16).to_le_bytes());
            stated_len(&p)
        };
        assert_eq!(said(0x3fc, b"mcu0_005_000"), Some(0x3fc));
        assert_eq!(
            [said(0x401, b"mcu0_005_000"), said(0x20c, b"mcu0_005_000"), said(0x404, b"mcu0_005_000"), said(0x400, b"mcu0x005_000")],
            [None, None, None, None]
        );
        // none said (some of Creality's programs have 0 there, others' programs no version): to the last byte not erased
        let mut erased = stock.clone();
        erased[0x20e..0x210].copy_from_slice(&[0, 0]);
        erased.extend([0xff; 64]);
        assert_eq!(program_of(&erased).len(), 0x400);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn dates() {
        assert_eq!(date(1796456472.0), ("2026-12-05 07:41:12 UTC".to_string(), "2026-12-05T07-41-12".to_string()));
    }
}
