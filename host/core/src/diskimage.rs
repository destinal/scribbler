//! The printer's disk image (its eMMC, SD card or flash chip as a file), chosen as a virtual
//! machine's hard-disk file is: the setting `disk` holds its path, wherever the file is, and the
//! printer's system reads and writes that file in place. A new printer's is the file in its folder
//! (disk.img, no setting); choosing another file makes that file its disk. Nothing is copied
//! unless asked (`copy_into_folder`). Only while the printer is off.
//!
//! - `disk_changes` = keep (the default) | discard: discard starts the emulator on the image with a
//!   temporary overlay (QEMU's snapshot=on), so the file is left as it was when the printer stops.
//! - A file another running printer uses is refused at the start: a lock per file (`hold`), in a
//!   folder of this user's that every work folder shares (the system's temporary folder), named
//!   after the file's full path. The emulator's own image lock is a second guard where QEMU has one.
//! - The chips' flash (fw/, chip-flash) is the printer's own and does not change with the disk.
//! - Stored relative to the printer's folder when the file is inside it (a copy of the folder keeps
//!   working), else as a full path. Snapshots and copies of a printer take the disk's contents into
//!   their own folder (`take_along`): a file outside a printer's folder is never shared by two.

use crate::machine::Machine;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

/// The setting: the disk image's path (absent: the printer's folder's disk.img).
pub const KEY: &str = "disk";
/// The setting: keep (the default) or discard the changes a run makes to the disk image.
pub const CHANGES: &str = "disk_changes";
/// A printer's disk image in its folder, as every printer is made with.
pub const IN_FOLDER: &str = "disk.img";
/// In the run's folder: how this run uses its disk ("keep" or "discard") and which file.
const RUN_FILE: &str = "disk-run.json";

/// The disk image of a printer in `dir` with these settings.
pub fn path(dir: &Path, settings: &Value) -> PathBuf {
    match settings[KEY].as_str().filter(|p| !p.is_empty()) {
        Some(p) => dir.join(p), // (a full path replaces dir)
        None => dir.join(IN_FOLDER),
    }
}

/// Whether a run discards what it writes to the disk image.
pub fn discards(settings: &Value) -> bool {
    settings[CHANGES].as_str() == Some("discard")
}

/// What is stored for a chosen file: nothing for the folder's disk.img, a name relative to the
/// folder for a file inside it, else the full path. `file` and `dir` are canonical.
fn stored(dir: &Path, file: &Path) -> Value {
    match file.strip_prefix(dir) {
        Ok(rel) if rel == Path::new(IN_FOLDER) => Value::Null,
        Ok(rel) if !rel.as_os_str().is_empty() => json!(rel.to_string_lossy()),
        _ => json!(file.to_string_lossy()),
    }
}

/// Whether the disk image is a file of the printer's folder (copies of the folder take it along).
pub fn in_folder(settings: &Value) -> bool {
    settings[KEY].as_str().is_none_or(|p| p.is_empty() || Path::new(p).is_relative())
}

// ---- what a disk image of this printer looks like

/// The names of a GPT's partitions (none: no GPT), as disk::partition_range reads them.
pub fn gpt_names(image: &Path) -> Vec<String> {
    let read = || -> Option<Vec<String>> {
        let mut f = std::fs::File::open(image).ok()?;
        let mut h = [0u8; 92];
        f.seek(SeekFrom::Start(512)).ok()?;
        f.read_exact(&mut h).ok()?;
        if &h[..8] != b"EFI PART" {
            return None;
        }
        let lba = u64::from_le_bytes(h[72..80].try_into().ok()?);
        let count = u32::from_le_bytes(h[80..84].try_into().ok()?);
        let size = u32::from_le_bytes(h[84..88].try_into().ok()?) as usize;
        if !(128..=4096).contains(&size) || count > 1024 {
            return None;
        }
        f.seek(SeekFrom::Start(lba * 512)).ok()?;
        let mut e = vec![0u8; size];
        let mut names = Vec::new();
        for _ in 0..count {
            f.read_exact(&mut e).ok()?;
            let first = u64::from_le_bytes(e[32..40].try_into().ok()?);
            let units: Vec<u16> = e[56..128].chunks(2).map(|c| u16::from_le_bytes([c[0], c[1]])).take_while(|&c| c != 0).collect();
            if first != 0 {
                names.push(String::from_utf16_lossy(&units));
            }
        }
        Some(names)
    };
    read().unwrap_or_default()
}

fn has_mbr(image: &Path) -> bool {
    let mut s = [0u8; 512];
    std::fs::File::open(image).and_then(|mut f| f.read_exact(&mut s)).is_ok() && s[510] == 0x55 && s[511] == 0xaa
}

/// Whether `candidate` is a disk image of the same kind as `reference` (the printer's disk now,
/// made for its model): the same GPT partitions by name; a flash chip's image (`nand`) of the same
/// size; else a partition table. The error completes "FILE ...".
pub fn check_fits(reference: Option<&Path>, candidate: &Path, nand: bool, model: &str) -> std::result::Result<(), String> {
    let len = std::fs::metadata(candidate).map(|m| m.len()).unwrap_or(0);
    if len < 1 << 20 {
        return Err("is too small to be a disk image".into());
    }
    let reference = reference.filter(|r| r.is_file());
    if nand {
        return match reference.and_then(|r| std::fs::metadata(r).ok()).map(|m| m.len()) {
            Some(want) if want != len => Err(format!(
                "is not a flash image for the {model}: it is {}, the printer's flash chip holds {}",
                crate::snapshot::human_bytes(len),
                crate::snapshot::human_bytes(want)
            )),
            _ => Ok(()),
        };
    }
    let want = reference.map(gpt_names).unwrap_or_default();
    let got = gpt_names(candidate);
    if !want.is_empty() {
        let (mut w, mut g) = (want.clone(), got.clone());
        w.sort();
        g.sort();
        if got.is_empty() {
            return Err(format!(
                "is not an eMMC image for the {model}: it has no GPT partition table (the {model}'s has {})",
                want.join(", ")
            ));
        }
        if w != g {
            return Err(format!(
                "is not an eMMC image for the {model}: its partitions are {} (the {model}'s are {})",
                got.join(", "),
                want.join(", ")
            ));
        }
        return Ok(());
    }
    if got.is_empty() && !has_mbr(candidate) {
        return Err(format!("is not a disk image for the {model}: it has no partition table"));
    }
    Ok(())
}

// ---- the setting

/// `set ID disk=FILE` and `disk_changes=keep|discard` (machine.rs set_settings). None: not one of these.
pub fn set(m: &mut Machine, k: &str, v: &Value) -> Option<Result<()>> {
    match k {
        KEY => Some(set_disk(m, v)),
        CHANGES => Some(match v.as_str() {
            Some("keep") => {
                if let Some(o) = m.meta["settings"].as_object_mut() {
                    o.remove(CHANGES);
                }
                Ok(())
            }
            Some("discard") => {
                m.meta["settings"][CHANGES] = json!("discard");
                Ok(())
            }
            _ => Err(anyhow!("disk_changes: keep (the default: the printer writes to its disk image) or discard (each start begins from the image as it is; what the printer writes is thrown away when it stops)")),
        }),
        _ => None,
    }
}

fn set_disk(m: &mut Machine, v: &Value) -> Result<()> {
    if m.running() {
        bail!("disk: switch the printer off first (scribbler stop {}); its disk image is changed only while it is off", m.id);
    }
    let Some(file) = v.as_str().filter(|f| !f.trim().is_empty()) else {
        bail!("disk: the path of a disk image file (an eMMC image of this model)");
    };
    let file = Path::new(file.trim());
    let full = file.canonicalize().with_context(|| format!("disk: cannot find {}", file.display()))?;
    if !full.is_file() {
        bail!("disk: {} is not a file", file.display());
    }
    std::fs::File::open(&full).and_then(|f| f.metadata()).with_context(|| format!("disk: cannot read {}", file.display()))?;
    let dir = m.dir.canonicalize().unwrap_or_else(|_| m.dir.clone());
    let now = path(&m.dir, &m.meta["settings"]);
    let reference = if now.is_file() { now } else { m.dir.join(IN_FOLDER) };
    let nand = m.board().map(|b| b.nand()).unwrap_or(false);
    let model = m.model()["name"].as_str().unwrap_or("printer").to_string();
    if reference.canonicalize().ok().as_deref() != Some(full.as_path()) {
        check_fits(Some(&reference), &full, nand, &model).map_err(|e| anyhow!("disk: {} {e}", file.display()))?;
    }
    match stored(&dir, &full) {
        Value::Null => {
            if let Some(o) = m.meta["settings"].as_object_mut() {
                o.remove(KEY);
            }
        }
        s => m.meta["settings"][KEY] = s,
    }
    Ok(())
}

// ---- what the launcher is shown

/// status's "disk": {"path", "bytes", "missing", "changes": the next start's (keep|discard),
/// "in_folder", while running "run": {"changes"} as this run started}.
pub fn status(m: &Machine, running: bool) -> Value {
    let p = path(&m.dir, &m.meta["settings"]);
    let meta = std::fs::metadata(&p).ok();
    let mut s = json!({
        "path": p.display().to_string(),
        "bytes": meta.as_ref().map(|x| x.len()),
        "missing": meta.is_none(),
        "changes": if discards(&m.meta["settings"]) { "discard" } else { "keep" },
        "in_folder": in_folder(&m.meta["settings"]),
    });
    if running {
        if let Ok(r) = std::fs::read(m.run_dir().join(RUN_FILE)) {
            s["run"] = serde_json::from_slice(&r).unwrap_or(Value::Null);
        }
    }
    s
}

/// The emulator's option for the disk: a temporary overlay where changes are discarded.
pub fn drive_options(settings: &Value) -> &'static str {
    if discards(settings) {
        ",snapshot=on"
    } else {
        ""
    }
}

// ---- one printer at a time on a file

/// The folder of the disks' locks: the same for every work folder of this user.
fn lock_dir() -> PathBuf {
    let user = std::env::var("USER").or_else(|_| std::env::var("USERNAME")).unwrap_or_default();
    std::env::temp_dir().join(if user.is_empty() { "scribbler-disk-locks".to_string() } else { format!("scribbler-disk-locks-{user}") })
}

/// FNV-1a of the file's full path: a lock's name the same in every build.
fn key(file: &Path) -> String {
    let full = file.canonicalize().unwrap_or_else(|_| file.to_path_buf());
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for b in full.to_string_lossy().as_bytes() {
        h ^= *b as u64;
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    format!("{h:016x}")
}

/// Who holds the lock of a disk image now: the words of its holder ("printer NAME (ID)"), None: nobody.
pub fn holder(file: &Path) -> Option<String> {
    let lock = lock_dir().join(format!("{}.lock", key(file)));
    let f = std::fs::File::open(&lock).ok()?;
    match f.try_lock_shared() {
        Err(std::fs::TryLockError::WouldBlock) => {
            Some(std::fs::read_to_string(lock_dir().join(format!("{}.who", key(file)))).unwrap_or_else(|_| "another printer".into()))
        }
        _ => None,
    }
}

/// Takes the lock of the printer's disk image for its run (held while the file lives). Err: another
/// printer holds it.
pub fn hold(m: &Machine) -> Result<Option<std::fs::File>> {
    let file = path(&m.dir, &m.meta["settings"]);
    let dir = lock_dir();
    if std::fs::create_dir_all(&dir).is_err() {
        return Ok(None);
    }
    let lock = dir.join(format!("{}.lock", key(&file)));
    let Ok(f) = std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(&lock) else { return Ok(None) };
    match f.try_lock() {
        Ok(()) => {
            let _ = std::fs::write(dir.join(format!("{}.who", key(&file))), format!("printer {} ({})", m.name(), m.id));
            Ok(Some(f))
        }
        Err(std::fs::TryLockError::WouldBlock) => bail!("{}", in_use(&file, holder(&file))),
        Err(std::fs::TryLockError::Error(_)) => Ok(None),
    }
}

fn in_use(file: &Path, by: Option<String>) -> String {
    format!(
        "the disk image {} is in use by {}: a disk image can be used by one running printer at a time",
        file.display(),
        by.unwrap_or_else(|| "another printer".into())
    )
}

/// Before a start: the disk image is there, and no other running printer uses it.
pub fn before_start(m: &Machine) -> Result<()> {
    let file = path(&m.dir, &m.meta["settings"]);
    if !file.is_file() {
        bail!(
            "The printer's disk image is missing: {}. Put the file back, or choose another one in Settings (scribbler set {} disk=FILE).",
            file.display(),
            m.id
        );
    }
    if let Some(by) = holder(&file) {
        bail!("{}", in_use(&file, Some(by)).replacen("the disk", "The disk", 1));
    }
    Ok(())
}

/// A K1-family or Nebula Pad disk image made by scribbler 0.1.24 or earlier ends at the factory
/// partition table's last sector, with no room for a backup table after it, and readers that check
/// for that room (nocry-fbd) refuse the table. Such a file - exactly `firmware::OLD_IMAGE_BYTES`
/// long, its table's backup header and last usable sector on its last sector - is given the chip's
/// size (`firmware::IMAGE_BYTES`) by appending zeros, wherever the file is (`disk=`); nothing else
/// in it changes. Any other size (a board's own eMMC read off it, an image of another size) is
/// left alone, and so is a run that discards its changes (disk_changes=discard keeps the file as it
/// is: the line says so). Some(line) when there is something to say.
pub fn grow_old_ingenic(m: &Machine) -> Result<Option<String>> {
    if !m.board().is_ok_and(|b| b.image_kind() == "creality-ingenic") {
        return Ok(None);
    }
    grow_file(&path(&m.dir, &m.meta["settings"]), discards(&m.meta["settings"]))
}

/// `grow_old_ingenic` on the file itself.
fn grow_file(file: &Path, discard: bool) -> Result<Option<String>> {
    if std::fs::metadata(file).map(|md| md.len()).unwrap_or(0) != crate::firmware::OLD_IMAGE_BYTES || !old_table(file) {
        return Ok(None);
    }
    if discard {
        return Ok(Some(format!(
            "The disk image is the size earlier versions made ({}): with disk_changes=discard it is left so; \
             nocry and other tools that check the partition table may not read it. Start once with disk_changes=keep to give it the board's size.",
            crate::snapshot::human_bytes(crate::firmware::OLD_IMAGE_BYTES)
        )));
    }
    let f = std::fs::OpenOptions::new().write(true).open(file).with_context(|| format!("opening {}", file.display()))?;
    f.set_len(crate::firmware::IMAGE_BYTES).with_context(|| format!("growing {}", file.display()))?;
    Ok(Some(format!(
        "Disk image grown to the board's eMMC size ({} more at its end, after the partitions; nothing in them changed): {}",
        crate::snapshot::human_bytes(crate::firmware::IMAGE_BYTES - crate::firmware::OLD_IMAGE_BYTES),
        file.display()
    )))
}

/// Whether the file's GPT is the factory table as earlier versions left it: its backup header and
/// last usable sector on the file's last sector.
fn old_table(file: &Path) -> bool {
    let last = crate::firmware::OLD_IMAGE_BYTES / 512 - 1;
    let mut h = [0u8; 92];
    let ok = std::fs::File::open(file).and_then(|mut f| {
        f.seek(SeekFrom::Start(512))?;
        f.read_exact(&mut h)
    });
    let q = |at: usize| u64::from_le_bytes(h[at..at + 8].try_into().unwrap());
    ok.is_ok() && &h[..8] == b"EFI PART" && q(32) == last && q(48) == last
}

/// Written by the run as it starts: how it uses its disk, for status's "run".
pub fn record_start(m: &Machine, run: &Path) {
    let s = &m.meta["settings"];
    let _ = std::fs::write(
        run.join(RUN_FILE),
        json!({"path": path(&m.dir, s).display().to_string(), "changes": if discards(s) { "discard" } else { "keep" }}).to_string(),
    );
}

// ---- copies

/// Copies the disk image into the printer's folder (copy-on-write where the file system can) and
/// makes the copy its disk. The file it came from is left as it is. The copy's name: the file's own,
/// or with -2, -3 ... where the folder has one of that name. Only while the printer is off.
pub fn copy_into_folder(m: &mut Machine, say: &dyn Fn(&str)) -> Result<String> {
    if m.running() {
        bail!("Switch the printer off first (scribbler stop {}).", m.id);
    }
    if in_folder(&m.meta["settings"]) {
        bail!("The disk image is in the printer's folder already.");
    }
    let from = path(&m.dir, &m.meta["settings"]);
    let bytes = std::fs::metadata(&from).with_context(|| format!("The disk image is missing: {}", from.display()))?.len();
    let name = from.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_else(|| IN_FOLDER.into());
    let to = free_name(&m.dir, &name);
    let partial = m.dir.join(format!(".{}.partial", to.file_name().unwrap_or_default().to_string_lossy()));
    let _ = std::fs::remove_file(&partial);
    let how = if crate::snapshot::clone_only(&from, &partial) {
        "copy-on-write"
    } else {
        // a whole copy: room for it and 1 GB beside it
        if let Some(free) = crate::doctor::disk_free(&m.dir) {
            if free < bytes + (1 << 30) {
                bail!(
                    "Not enough free space in the printer's folder: the copy needs {} and 1 GB to spare, there is {} free.",
                    crate::snapshot::human_bytes(bytes),
                    crate::snapshot::human_bytes(free)
                );
            }
        }
        say(&format!("copying {} ({})", from.display(), crate::snapshot::human_bytes(bytes)));
        if let Err(e) = crate::snapshot::copy_image(&from, &partial) {
            let _ = std::fs::remove_file(&partial);
            return Err(e);
        }
        "copied"
    };
    std::fs::rename(&partial, &to)?;
    let rel = to.file_name().unwrap_or_default().to_string_lossy().to_string();
    if rel == IN_FOLDER {
        if let Some(o) = m.meta["settings"].as_object_mut() {
            o.remove(KEY);
        }
    } else {
        m.meta["settings"][KEY] = json!(rel);
    }
    m.save()?;
    say(&format!("{how}: {} is now the printer's disk image ({})", to.display(), crate::snapshot::human_bytes(bytes)));
    Ok(to.display().to_string())
}

/// `name` in `dir`, or name-2.ext, name-3.ext ... where that is taken.
fn free_name(dir: &Path, name: &str) -> PathBuf {
    let first = dir.join(name);
    if !first.exists() {
        return first;
    }
    let p = Path::new(name);
    let stem = p.file_stem().map(|s| s.to_string_lossy().to_string()).unwrap_or_default();
    let ext = p.extension().map(|e| format!(".{}", e.to_string_lossy())).unwrap_or_default();
    (2..).map(|n| dir.join(format!("{stem}-{n}{ext}"))).find(|p| !p.exists()).unwrap_or(first)
}

/// A copy of a printer's folder (`from` into `to`: a snapshot's files, a duplicate) whose disk image
/// is outside that folder: the image's contents copied in as disk.img, and the setting dropped from
/// `settings` (the copy's), so that two printers never share one file. Whether it did.
pub fn take_along(from: &Path, to: &Path, settings: &mut Value, say: &dyn Fn(&str)) -> Result<bool> {
    if in_folder(settings) {
        return Ok(false);
    }
    let disk = path(from, settings);
    say(&format!("the disk image {} copied in as {IN_FOLDER}", disk.display()));
    let target = to.join(IN_FOLDER);
    let _ = std::fs::remove_file(&target);
    crate::snapshot::copy_image(&disk, &target).with_context(|| format!("copying the disk image {}", disk.display()))?;
    if let Some(o) = settings.as_object_mut() {
        o.remove(KEY);
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("scribbler-diskimage-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d.canonicalize().unwrap()
    }

    /// A disk image of `mib` MiB with a GPT of these partitions.
    fn gpt(file: &Path, names: &[&str], mib: u64) {
        let mut b = vec![0u8; (mib << 20) as usize];
        b[510] = 0x55;
        b[511] = 0xaa;
        b[512..520].copy_from_slice(b"EFI PART");
        b[512 + 72..512 + 80].copy_from_slice(&2u64.to_le_bytes());
        b[512 + 80..512 + 84].copy_from_slice(&(names.len() as u32).to_le_bytes());
        b[512 + 84..512 + 88].copy_from_slice(&128u32.to_le_bytes());
        for (i, n) in names.iter().enumerate() {
            let e = 1024 + i * 128;
            b[e + 32..e + 40].copy_from_slice(&(34 + i as u64).to_le_bytes());
            b[e + 40..e + 48].copy_from_slice(&(34 + i as u64).to_le_bytes());
            for (j, u) in n.encode_utf16().enumerate() {
                b[e + 56 + 2 * j..e + 58 + 2 * j].copy_from_slice(&u.to_le_bytes());
            }
        }
        std::fs::write(file, b).unwrap();
    }

    #[test]
    fn the_disk_is_the_folders_unless_a_file_is_chosen() {
        let d = Path::new("/p/k1c");
        assert_eq!(path(d, &json!({})), d.join("disk.img"));
        assert_eq!(path(d, &json!({"disk": "nocry.img"})), d.join("nocry.img"), "in the folder: by its name");
        let elsewhere = std::env::temp_dir().join("x.img");
        assert_eq!(path(d, &json!({"disk": elsewhere.to_string_lossy()})), elsewhere, "elsewhere: its full path");
        assert!(in_folder(&json!({})) && in_folder(&json!({"disk": "nocry.img"})));
        assert!(!in_folder(&json!({"disk": elsewhere.to_string_lossy()})));
    }

    #[test]
    fn a_chosen_file_is_stored_by_its_name_in_the_folder_and_by_its_path_elsewhere() {
        let d = std::env::temp_dir().join("p");
        assert_eq!(stored(&d, &d.join("disk.img")), Value::Null);
        assert_eq!(stored(&d, &d.join("nocry.img")), json!("nocry.img"));
        let other = std::env::temp_dir().join("q").join("disk.img");
        assert_eq!(stored(&d, &other), json!(other.to_string_lossy()));
    }

    #[test]
    fn changes_are_kept_unless_discard_is_chosen() {
        assert!(!discards(&json!({})) && !discards(&json!({"disk_changes": "keep"})));
        assert!(discards(&json!({"disk_changes": "discard"})));
        assert_eq!(drive_options(&json!({"disk_changes": "discard"})), ",snapshot=on");
        assert_eq!(drive_options(&json!({})), "");
    }

    #[test]
    fn only_a_disk_image_of_the_same_kind_is_taken() {
        let d = tmp("fits");
        let (own, same, other, plain) = (d.join("own.img"), d.join("same.img"), d.join("other.img"), d.join("plain.img"));
        gpt(&own, &["ota", "kernel", "rootfs", "userdata"], 2);
        gpt(&same, &["userdata", "rootfs", "kernel", "ota"], 3);
        gpt(&other, &["boot", "rootfs"], 2);
        std::fs::write(&plain, vec![0u8; 2 << 20]).unwrap();
        assert_eq!(gpt_names(&own), ["ota", "kernel", "rootfs", "userdata"]);
        assert!(check_fits(Some(&own), &same, false, "K1C").is_ok(), "the same partitions in another order and size");
        let e = check_fits(Some(&own), &other, false, "K1C").unwrap_err();
        assert!(e.contains("boot, rootfs") && e.contains("K1C"), "{e}");
        assert!(check_fits(Some(&own), &plain, false, "K1C").unwrap_err().contains("no GPT"));
        assert!(check_fits(None, &plain, false, "K1C").unwrap_err().contains("no partition table"));
        assert!(check_fits(None, &other, false, "K1C").is_ok(), "nothing to compare with: a partition table");
        std::fs::write(d.join("tiny.img"), b"x").unwrap();
        assert!(check_fits(Some(&own), &d.join("tiny.img"), false, "K1C").unwrap_err().contains("too small"));
        // a flash chip's image: its size
        assert!(check_fits(Some(&own), &plain, true, "Hi").is_ok());
        assert!(check_fits(Some(&own), &same, true, "Hi").unwrap_err().contains("flash"));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_copy_gets_a_name_the_folder_has_not() {
        let d = tmp("names");
        assert_eq!(free_name(&d, "nocry.img"), d.join("nocry.img"));
        std::fs::write(d.join("nocry.img"), b"").unwrap();
        std::fs::write(d.join("nocry-2.img"), b"").unwrap();
        assert_eq!(free_name(&d, "nocry.img"), d.join("nocry-3.img"));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_copy_of_a_printer_takes_an_outside_disk_along() {
        let d = tmp("along");
        let (from, to) = (d.join("printer"), d.join("copy"));
        std::fs::create_dir_all(&from).unwrap();
        std::fs::create_dir_all(&to).unwrap();
        std::fs::write(d.join("outside.img"), b"the disk").unwrap();
        let mut s = json!({"disk": d.join("outside.img").to_string_lossy(), "disk_changes": "discard"});
        assert!(take_along(&from, &to, &mut s, &|_| {}).unwrap());
        assert_eq!(std::fs::read(to.join("disk.img")).unwrap(), b"the disk");
        assert_eq!(s, json!({"disk_changes": "discard"}), "the copy's disk is its own disk.img");
        let mut inside = json!({"disk": "nocry.img"});
        assert!(!take_along(&from, &to, &mut inside, &|_| {}).unwrap(), "a file in the folder goes with the folder");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_disk_is_locked_for_one_run_at_a_time() {
        let d = tmp("lock");
        let f = d.join("disk.img");
        std::fs::write(&f, b"").unwrap();
        assert_eq!(holder(&f), None);
        let lock = lock_dir().join(format!("{}.lock", key(&f)));
        std::fs::create_dir_all(lock_dir()).unwrap();
        let held = std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(&lock).unwrap();
        held.try_lock().unwrap();
        std::fs::write(lock_dir().join(format!("{}.who", key(&f))), "printer A (a)").unwrap();
        assert_eq!(holder(&f).as_deref(), Some("printer A (a)"));
        assert!(in_use(&f, holder(&f)).contains("printer A (a)"));
        drop(held);
        assert_eq!(holder(&f), None);
        assert_eq!(key(&f), key(&d.join(".").join("disk.img")), "one file, one lock, however its path is written");
        let _ = std::fs::remove_dir_all(&d);
    }

    /// A sparse file of `len` bytes with a GPT header whose backup header and last usable sector are `last`.
    fn sized(file: &Path, len: u64, last: u64) {
        use std::io::Write;
        let mut f = std::fs::File::create(file).unwrap();
        f.set_len(len).unwrap();
        let mut h = [0u8; 92];
        h[..8].copy_from_slice(b"EFI PART");
        h[24..32].copy_from_slice(&1u64.to_le_bytes());
        h[32..40].copy_from_slice(&last.to_le_bytes());
        h[40..48].copy_from_slice(&34u64.to_le_bytes());
        h[48..56].copy_from_slice(&last.to_le_bytes());
        f.seek(SeekFrom::Start(512)).unwrap();
        f.write_all(&h).unwrap();
    }

    #[test]
    fn old_ingenic_images_grow_and_nothing_else_does() {
        use crate::firmware::{IMAGE_BYTES, OLD_IMAGE_BYTES};
        let d = tmp("grow");
        let last = OLD_IMAGE_BYTES / 512 - 1;
        let len = |f: &Path| std::fs::metadata(f).unwrap().len();
        // made by an earlier version: grown, its table as it was
        let old = d.join("old.img");
        sized(&old, OLD_IMAGE_BYTES, last);
        let line = grow_file(&old, false).unwrap().expect("a line about it");
        assert!(line.contains("grown") && line.contains("old.img"), "{line}");
        assert_eq!(len(&old), IMAGE_BYTES);
        assert_eq!(grow_file(&old, false).unwrap(), None, "once");
        let mut h = [0u8; 92];
        let mut f = std::fs::File::open(&old).unwrap();
        f.seek(SeekFrom::Start(512)).unwrap();
        f.read_exact(&mut h).unwrap();
        assert_eq!(u64::from_le_bytes(h[32..40].try_into().unwrap()), last, "the factory table is not rewritten");
        // discarded changes: left as it is, said so
        let kept = d.join("kept.img");
        sized(&kept, OLD_IMAGE_BYTES, last);
        assert!(grow_file(&kept, true).unwrap().unwrap().contains("disk_changes=discard"));
        assert_eq!(len(&kept), OLD_IMAGE_BYTES);
        // the old size with another table (not one we made), and another size (a board's own eMMC): untouched
        let other_table = d.join("other-table.img");
        sized(&other_table, OLD_IMAGE_BYTES, last - 33);
        assert_eq!(grow_file(&other_table, false).unwrap(), None);
        assert_eq!(len(&other_table), OLD_IMAGE_BYTES);
        let dump = d.join("dump.img");
        sized(&dump, OLD_IMAGE_BYTES + 512, last);
        assert_eq!(grow_file(&dump, false).unwrap(), None);
        assert_eq!(len(&dump), OLD_IMAGE_BYTES + 512);
        let _ = std::fs::remove_dir_all(&d);
    }
}
