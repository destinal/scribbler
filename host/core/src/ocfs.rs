//! A Creator 5 or Creator 5 Pro made from an OpenCreator from Scratch (OCFS) package, with no
//! FlashForge firmware: models.json's entries with "package": "ocfs" (`is_variant`), each a
//! variant of a Creator 5 model - the printer made is that model.
//!
//! OCFS (github.com/destinal/OpenCreator-from-Scratch) builds the printer's whole system from
//! public source and ships it as one `.ingenic` file, the form Ingenic's USB cloner writes onto
//! a board's eMMC: a zip with `configs/platforms.cfg` (which burn configuration), that
//! configuration (`configs/<soc>/<board>`: INI, one `[policyN]` an image with its byte offset)
//! and `images/`. OCFS documents the form in its docs/ingenic-format.md; `write_emmc` does what
//! the cloner does with it on an erased eMMC (and what OCFS's own `pack.py apply` does): zeros,
//! each enabled policy's image at its offset, and the backup GPT the cloner leaves out.
//!
//! The printer starts as a board that was never programmed:
//! - its eMMC holds the package and nothing else - no usershare, no userdata, so no Klipper
//!   configuration to read: its hardware comes from the model's template (hw/netlist), and what
//!   the configuration would say is read at each later start, once OCFS's first start made one;
//! - its four controller chips hold no program (`ERASED`): OCFS's first start writes its own
//!   Kalico builds through the boot stage and the ROM loader (our models of them).
//!
//! The package is a download: it is data. Nothing of it is run on this computer; every size it
//! states is bounded, its member names are taken from a fixed folder, its offsets are checked
//! against the disk its own partition table describes.

use crate::disk;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

/// models.json: "package": "ocfs" marks a model made from an OCFS package.
pub fn is_variant(model: &Value) -> bool {
    model["package"] == "ocfs" && model["variant_of"].is_string()
}

/// A configuration file of the package larger than this is not one.
const CFG_MAX: u64 = 1 << 20;
/// An image larger than this is not believed (the eMMC's partitions are far smaller).
const MEMBER_MAX: u64 = 2 << 30;
/// More policies than a cloner configuration has.
const POLICIES_MAX: usize = 64;
/// A disk larger than this is not a Creator 5's eMMC (8 GB; some room for another size).
const DISK_MAX: u64 = 64 << 30;
const SECTOR: u64 = 512;

/// One image the package writes: where, and which member of the zip.
#[derive(Debug, Clone, PartialEq)]
pub struct Policy {
    pub label: String,
    pub offset: u64,
    pub member: String,
    pub bytes: u64,
}

/// What a package says it writes (its enabled policies that name an image it holds).
#[derive(Debug)]
pub struct Package {
    pub soc: String,
    pub board: String,
    pub policies: Vec<Policy>,
}

/// An INI file as the cloner writes them: `[section]`, `key=value`, values in quotes or bare.
fn ini(text: &str) -> Vec<(String, Vec<(String, String)>)> {
    let mut out: Vec<(String, Vec<(String, String)>)> = Vec::new();
    for line in text.lines() {
        let l = line.trim();
        if let Some(name) = l.strip_prefix('[').and_then(|r| r.strip_suffix(']')) {
            out.push((name.trim().to_string(), Vec::new()));
        } else if let (Some((k, v)), Some(sec)) = (l.split_once('='), out.last_mut()) {
            let v = v.trim();
            let v = if v.len() >= 2 && v.starts_with('"') && v.ends_with('"') { &v[1..v.len() - 1] } else { v };
            sec.1.push((k.trim().to_string(), v.to_string()));
        }
    }
    out
}

fn ini_get<'a>(ini: &'a [(String, Vec<(String, String)>)], section: &str, key: &str) -> Option<&'a str> {
    ini.iter().find(|(s, _)| s == section)?.1.iter().find(|(k, _)| k == key).map(|(_, v)| v.as_str())
}

/// "0x100000" or "1048576".
fn number(s: &str) -> Option<u64> {
    let s = s.trim();
    match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        Some(h) => u64::from_str_radix(h, 16).ok(),
        None => s.parse().ok(),
    }
}

/// A name of the package's own: letters, digits, `.`, `_`, `-`; no folder, no "..".
fn plain_name(s: &str) -> bool {
    !s.is_empty() && s.len() <= 128 && !s.starts_with('.') && s.chars().all(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-'))
}

fn member_text<R: Read + Seek>(z: &mut zip::ZipArchive<R>, name: &str) -> Result<String> {
    let f = z.by_name(name).map_err(|_| anyhow!("the package has no {name}: not an Ingenic cloner package"))?;
    if f.size() > CFG_MAX {
        bail!("the package's {name} is too large to be a configuration file");
    }
    let mut text = Vec::new();
    f.take(CFG_MAX).read_to_end(&mut text)?;
    Ok(String::from_utf8_lossy(&text).to_string())
}

/// Reads what the package says it writes; nothing is unpacked.
pub fn read<R: Read + Seek>(z: &mut zip::ZipArchive<R>) -> Result<Package> {
    let plat = ini(&member_text(z, "configs/platforms.cfg")?);
    let board = ini_get(&plat, "current", "board").unwrap_or("").to_string();
    // platform="13,x2600": the cloner's index, then the SoC family's folder
    let soc = ini_get(&plat, "current", "platform").unwrap_or("").rsplit(',').next().unwrap_or("").trim().to_string();
    if !plain_name(&board) || !plain_name(&soc) {
        bail!("the package's configs/platforms.cfg names no burn configuration");
    }
    let cfg = ini(&member_text(z, &format!("configs/{soc}/{board}"))?);
    let count = ini_get(&cfg, "policy", "policy_count").and_then(number).unwrap_or(0) as usize;
    let mut policies = Vec::new();
    for i in 0..count.min(POLICIES_MAX) {
        let sec = format!("policy{i}");
        let get = |k: &str| ini_get(&cfg, &sec, k).unwrap_or("");
        if get("enabled") != "1" {
            continue;
        }
        // "PACKAGE|file" (Ingenic's packer, OCFS's), or a path on the packer's machine (older packages): the file's name
        let base = get("attribute").rsplit(['|', '/', '\\']).next().unwrap_or("").trim().to_string();
        if base.is_empty() {
            continue;
        }
        if !plain_name(&base) {
            bail!("the package's policy {} names an image this program does not take ({base:?})", get("label"));
        }
        let member = format!("images/{base}");
        let bytes =
            z.by_name(&member).map_err(|_| anyhow!("the package's policy {} names {member}, which is not in it", get("label")))?.size();
        let offset = number(get("offset")).ok_or_else(|| anyhow!("the package's policy {} has no offset", get("label")))?;
        if bytes == 0 || bytes > MEMBER_MAX {
            bail!("the package's {member} is {bytes} bytes: not an image for a Creator 5's eMMC");
        }
        policies.push(Policy { label: get("label").to_string(), offset, member, bytes });
    }
    if policies.is_empty() {
        bail!("the package writes nothing (no enabled policy with an image)");
    }
    Ok(Package { soc, board, policies })
}

/// Writes a new, erased eMMC image with the package on it, as Ingenic's cloner writes an erased
/// eMMC: zeros, every enabled policy's image at its offset - and the backup GPT at the disk's
/// end, which the cloner's policies do not write. The disk is as large as the GPT in the
/// package's boot area says. Returns what was written, one line each.
pub fn write_emmc(package: &Path, image: &Path, say: &dyn Fn(&str)) -> Result<Package> {
    let file = File::open(package).with_context(|| format!("opening {}", package.display()))?;
    let mut z =
        zip::ZipArchive::new(file).map_err(|e| anyhow!("{} is not an OCFS package (a zip of Ingenic's cloner): {e}", package.display()))?;
    let p = read(&mut z)?;
    if p.soc != "x2600" {
        bail!("this package is for the SoC family \"{}\", not the Creator 5's X2600", p.soc);
    }
    // the boot area (the policy at 0) carries the partition table: it says how large the disk is
    let boot = p.policies.iter().find(|q| q.offset == 0).ok_or_else(|| {
        anyhow!("the package writes no boot area (no image at offset 0): it is one for a printer that keeps its own, not for an empty eMMC")
    })?;
    let mut head = Vec::new();
    z.by_name(&boot.member)?.take(64 << 20).read_to_end(&mut head)?;
    let gpt = crate::flashforge::gpt(&head).context("the package's boot area")?;
    let disk_bytes = (gpt.alt_lba + 1) * SECTOR;
    if disk_bytes > DISK_MAX {
        bail!("the package's partition table describes a disk of {} GiB: not a Creator 5's eMMC", disk_bytes >> 30);
    }
    let (entries_lba, backup) = crate::flashforge::backup_gpt(&gpt);
    for q in &p.policies {
        // (inside the disk, and not over the backup GPT at its end)
        if q.offset.checked_add(q.bytes).is_none_or(|end| end > entries_lba * SECTOR) {
            bail!("the package's {} ({} bytes at {:#x}) does not fit the eMMC its partition table describes", q.member, q.bytes, q.offset);
        }
    }
    let mut out = File::create(image).with_context(|| format!("creating {}", image.display()))?;
    disk::make_sparse(&out);
    out.set_len(disk_bytes)?;
    let mut buf = vec![0u8; 1 << 20];
    for q in &p.policies {
        let mut src = z.by_name(&q.member)?;
        let mut at = 0u64;
        loop {
            // (whole buffers, so that a run of zeros stays a hole whatever the reader hands out at a time)
            let mut n = 0;
            while n < buf.len() {
                let k = src.read(&mut buf[n..]).with_context(|| format!("unpacking {}", q.member))?;
                if k == 0 {
                    break;
                }
                n += k;
            }
            if n == 0 {
                break;
            }
            if at + n as u64 > q.bytes {
                bail!("the package's {} is larger than it says", q.member);
            }
            if buf[..n].iter().any(|&b| b != 0) {
                out.seek(SeekFrom::Start(q.offset + at))?;
                out.write_all(&buf[..n])?;
            }
            at += n as u64;
        }
        if at != q.bytes {
            bail!("the package's {} is smaller than it says", q.member);
        }
        say(&format!("{:<9} at {:#011x}: {} ({} KiB)", q.label, q.offset, q.member, q.bytes.div_ceil(1024)));
    }
    out.seek(SeekFrom::Start(entries_lba * SECTOR))?;
    out.write_all(&gpt.entries)?;
    out.seek(SeekFrom::Start(gpt.alt_lba * SECTOR))?;
    out.write_all(&backup)?;
    out.flush()?;
    say(&format!(
        "the eMMC: {:.2} GiB, erased but for the package (usershare and userdata empty: the first start formats them)",
        disk_bytes as f64 / (1u64 << 30) as f64
    ));
    Ok(p)
}

/// The version in a package's file name ("OCFS-creator5-0.1.0.ingenic", "OCFS-creator5pro-0.1.1.ingenic" -> "0.1.0", "0.1.1").
pub fn version_of(file: &Path) -> Option<String> {
    let name = file.file_name()?.to_string_lossy().to_string();
    let rest = name.strip_suffix(".ingenic")?;
    let v = rest.strip_prefix("OCFS-creator5pro-").or_else(|| rest.strip_prefix("OCFS-creator5-"))?;
    (!v.is_empty()).then(|| v.to_string())
}

/// A package that leaves the board's boot area as it is ("OCFS-creator5-0.1.1-keep-spl.ingenic"): it has no partition
/// table, so a printer is never made from one.
pub fn keeps_boot_area(file: &Path) -> bool {
    file.file_name().is_some_and(|n| n.to_string_lossy().ends_with("-keep-spl.ingenic"))
}

/// The model OCFS's packages call a scribbler model by ("Creator5", "Creator5Pro"): the model it is a variant of.
fn ocfs_model(model: &Value) -> Option<&'static str> {
    match model["variant_of"].as_str()? {
        "flashforge-creator5" => Some("Creator5"),
        "flashforge-creator5-pro" => Some("Creator5Pro"),
        _ => None,
    }
}

/// "Creator 5 Pro" of "Creator5Pro".
fn model_words(ocfs: &str) -> String {
    match ocfs {
        "Creator5" => "Creator 5".to_string(),
        "Creator5Pro" => "Creator 5 Pro".to_string(),
        other => other.to_string(),
    }
}

/// Whether this version of the program can download the model's package: only one it knows the SHA-256 of
/// ("fetch": {"url", "file", "size", "sha256"}). A release named before it is published has none, and is never
/// downloaded unchecked.
pub fn published(model: &Value) -> bool {
    let f = &model["firmware"]["fetch"];
    f["url"].is_string() && f["file"].is_string() && f["sha256"].is_string()
}

/// What to do while the model's package is not published.
pub const NOT_PUBLISHED: &str = "not published yet: build it with OpenCreator from Scratch's ./build.sh and give the file";

/// The model's package in the firmware folders: the one models.json names first, else the last by name of its
/// "files" (never a package that keeps the boot area).
pub fn find_package(model: &Value) -> Option<PathBuf> {
    find_package_in(model, &crate::paths::firmware_dirs())
}

fn find_package_in(model: &Value, dirs: &[PathBuf]) -> Option<PathBuf> {
    let fw = &model["firmware"];
    let named: Vec<String> = fw["fetch"]["file"].as_str().map(str::to_string).into_iter().collect();
    let files = crate::firmware::strings(&fw["files"]);
    let find = |patterns: &[String]| {
        dirs.iter().find_map(|d| {
            patterns.iter().find_map(|p| {
                let (dir, file) = match p.rsplit_once('/') {
                    Some((sub, file)) => (d.join(sub), file),
                    None => (d.clone(), p.as_str()),
                };
                crate::cfg::matching(&dir, file).into_iter().rfind(|f| !keeps_boot_area(f))
            })
        })
    };
    find(&named).or_else(|| find(&files))
}

/// The model a package names: the second sector of its ota image, "ocfs-model=Creator5" and a newline (OCFS's
/// ingenic/pack.py). None for a package from before each model had its own (0.1.0), which names none.
pub fn model_named(package: &Path) -> Result<Option<String>> {
    let file = File::open(package).with_context(|| format!("opening {}", package.display()))?;
    let mut z =
        zip::ZipArchive::new(file).map_err(|e| anyhow!("{} is not an OCFS package (a zip of Ingenic's cloner): {e}", package.display()))?;
    let p = read(&mut z)?;
    let Some(ota) = p.policies.iter().find(|q| q.label == "ota") else { return Ok(None) };
    let mut head = Vec::new();
    z.by_name(&ota.member)?.take(2 * SECTOR).read_to_end(&mut head)?;
    let Some(second) = head.get(SECTOR as usize..) else { return Ok(None) };
    let line = second.split(|&b| b == 0).next().unwrap_or(&[]).split(|&b| b == b'\n').next().unwrap_or(&[]);
    Ok(line.strip_prefix(b"ocfs-model=").map(|m| String::from_utf8_lossy(m).to_string()).filter(|m| plain_name(m)))
}

/// The package for a model: one found in the firmware folders (the model's "files"), else the
/// one this program knows by its SHA-256, fetched from OCFS's releases ("fetch": url, file,
/// size, sha256). Without either: said, with what to do.
pub fn package_for(model: &Value, say: &dyn Fn(&str)) -> Result<PathBuf> {
    let fw = &model["firmware"];
    let fetch = &fw["fetch"];
    let files = crate::firmware::strings(&fw["files"]);
    if let Some(at_hand) = find_package(model) {
        return Ok(at_hand);
    }
    if let (true, Some(url), Some(file), Some(sha256)) =
        (published(model), fetch["url"].as_str(), fetch["file"].as_str(), fetch["sha256"].as_str())
    {
        say("fetching the OpenCreator from Scratch package from the project's GitHub releases");
        return crate::firmware::fetch_checked(
            url,
            file,
            fetch["size"].as_u64().unwrap_or(0),
            sha256,
            None,
            &crate::paths::firmware_dirs()[0],
            say,
        );
    }
    if let Some(file) = fetch["file"].as_str() {
        bail!(
            "no OpenCreator from Scratch package for the {}: {file} is {NOT_PUBLISHED} when making the printer \
             (scribbler create NAME {} FILE), or put it into {}",
            model_words(ocfs_model(model).unwrap_or("printer")),
            model["id"].as_str().unwrap_or("MODEL"),
            crate::paths::firmware_dirs()[0].display()
        );
    }
    bail!(
        "no OpenCreator from Scratch package: put one ({}) into {}, or give the file when making the printer.{}",
        files.join(", "),
        crate::paths::firmware_dirs()[0].display(),
        fw["where"].as_str().map(|w| format!(" {w}")).unwrap_or_default()
    )
}

/// A chip with nothing in it, as the file a chip's emulator is given: Intel HEX with one erased
/// byte (0xFF) where the chip's program begins - an erased flash is all 0xFF, so this adds
/// nothing to it. Ours, not a firmware: the loaders' models take OCFS's programs from there
/// (kept in chip-flash/, run from then on).
fn erased_hex(family: &str) -> Option<&'static str> {
    Some(match family {
        // the GD32H737's flash begins at 0x08000000
        "gd32h737" => ":020000040800F2\n:01000000FF00\n:00000001FF\n",
        // the N32G455's application behind the boot stage, at 0x08010000
        "n32g455" => ":020000040801F1\n:01000000FF00\n:00000001FF\n",
        // the N32G430's, at 0x08004000
        "n32g430" => ":020000040800F2\n:01400000FFC0\n:00000001FF\n",
        _ => return None,
    })
}

/// What the printer's record says its chips' firmware files are (`Made::erased`).
pub const ERASED: &str = "erased";

/// The four chips' files of a new printer: each an erased chip. Returns their names.
fn erased_chips(model: &Value, fw: &Path) -> Result<Vec<String>> {
    std::fs::create_dir_all(fw)?;
    let mut names = Vec::new();
    for (chip, c) in model["chips"].as_object().into_iter().flatten() {
        let (Some(file), Some(family)) = (c["firmware"].as_str(), c["family"].as_str()) else {
            bail!("models.json: chip {chip} of the {} names no firmware file or family", model["name"].as_str().unwrap_or("model"));
        };
        let hex = erased_hex(family).ok_or_else(|| anyhow!("no erased chip of the family {family} (chip {chip})"))?;
        std::fs::write(fw.join(file), hex)?;
        names.push(chip.clone());
    }
    Ok(names)
}

/// What `new_printer` made, for the printer's record.
pub struct Made {
    /// "OpenCreator from Scratch 0.1.0 (package 4b9896e10784)"
    pub firmware: String,
    /// machine.json's "ocfs": the package's file name, version and SHA-256, and whether it is
    /// the one this version of the program knows
    pub record: Value,
}

/// A new printer's directory from an OCFS package: its eMMC (`disk.img`) erased but for the
/// package, its chips erased, and an empty configuration folder.
pub fn new_printer(model: &Value, package: &Path, dir: &Path, say: &dyn Fn(&str)) -> Result<Made> {
    if !package.is_file() {
        bail!(
            "{} is not a file: an OpenCreator from Scratch package (OCFS-creator5-<version>.ingenic or OCFS-creator5pro-<version>.ingenic) is needed",
            package.display()
        );
    }
    let name = package.file_name().unwrap_or_default().to_string_lossy().to_string();
    if keeps_boot_area(package) {
        bail!("{name} keeps the printer's own boot area and has no partition table, so it can't make a printer: use the package without -keep-spl in its name");
    }
    // each model has its own package, which names its model (an older package names none: its first start asks)
    let want = ocfs_model(model);
    match (model_named(package)?, want) {
        (Some(named), Some(want)) if named != want => bail!(
            "{name} is OpenCreator from Scratch's package for the {}, not the {}: each model needs its own package (OCFS-{}-<version>.ingenic)",
            model_words(&named),
            model_words(want),
            want.to_ascii_lowercase()
        ),
        (Some(named), _) => say(&format!("the package is for the {}", model_words(&named))),
        (None, _) => say(
            "warning: the package names no model (it is from before each model had its own package): its first start asks for the model on the touchscreen",
        ),
    }
    let sha256 = crate::firmware::file_sha256(package)?;
    let pinned = model["firmware"]["fetch"]["sha256"].as_str();
    let known = pinned.is_some_and(|p| p.eq_ignore_ascii_case(&sha256));
    say(&format!(
        "the package: {name}, SHA-256 {sha256}{}",
        match (known, pinned) {
            (true, _) => " (the one this version of the program knows)",
            (false, Some(_)) => " - NOT the package this version of the program knows: it is used as given",
            (false, None) => " (this version of the program knows no published package to compare it with: it is used as given)",
        }
    ));
    let image = dir.join("disk.img");
    write_emmc(package, &image, say)?;
    crate::flashforge::check_image(&image)?;
    let chips = erased_chips(model, &dir.join("fw"))?;
    say(&format!(
        "the controller chips ({}): erased, as on a board that was never programmed - OCFS's first start flashes them with its own builds \
                  through their loaders (kept in the printer's chip-flash folder)",
        chips.join(", ")
    ));
    std::fs::create_dir_all(dir.join("cfg"))?;
    say("no Klipper configuration yet (the first start installs one): the machine is the model's hardware template");
    let version = version_of(package);
    let firmware =
        format!("OpenCreator from Scratch{} (package {})", version.as_deref().map(|v| format!(" {v}")).unwrap_or_default(), &sha256[..12]);
    Ok(Made { firmware, record: json!({"file": name, "version": version, "sha256": sha256, "known": known, "chips": ERASED}) })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn zip_of(members: &[(&str, &[u8])]) -> Vec<u8> {
        let mut out = std::io::Cursor::new(Vec::new());
        {
            let mut z = zip::ZipWriter::new(&mut out);
            for (name, data) in members {
                z.start_file(*name, zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated)).unwrap();
                z.write_all(data).unwrap();
            }
            z.finish().unwrap();
        }
        out.into_inner()
    }

    const PLAT: &[u8] = b"[current]\nboard=b.cfg\nburnway=0\nlock=0\nplatform=\"13,x2600\"\n\n";

    fn cfg(policies: &[(&str, &str, &str, &str)]) -> Vec<u8> {
        let mut t = format!("[mmc]\nerase_list=\"0x0,0xd9fffff;\"\n\n[policy]\npolicy_count={}\n\n", policies.len());
        for (i, (label, offset, attr, on)) in policies.iter().enumerate() {
            t.push_str(&format!("[policy{i}]\nattribute={attr}\nenabled={on}\nlabel={label}\noffset={offset}\nops=\"6,2,0\"\ntype=0\n\n"));
        }
        t.into_bytes()
    }

    /// A boot area with a GPT of a disk of `sectors`: partitions kernel, rootfs, ota.
    fn boot(sectors: u64) -> Vec<u8> {
        let mut b = vec![0u8; 34 * 512];
        b[510] = 0x55;
        b[511] = 0xaa;
        let mut entries = vec![0u8; 8 * 128];
        for (i, (name, first, last)) in [("kernel", 2048u64, 4095u64), ("rootfs", 4096, 8191), ("ota", 8192, 8193)].iter().enumerate() {
            let e = &mut entries[i * 128..(i + 1) * 128];
            e[0] = 1;
            e[32..40].copy_from_slice(&first.to_le_bytes());
            e[40..48].copy_from_slice(&last.to_le_bytes());
            for (j, u) in name.encode_utf16().enumerate() {
                e[56 + 2 * j..58 + 2 * j].copy_from_slice(&u.to_le_bytes());
            }
        }
        let h = &mut b[512..1024];
        h[..8].copy_from_slice(b"EFI PART");
        h[12..16].copy_from_slice(&92u32.to_le_bytes());
        h[24..32].copy_from_slice(&1u64.to_le_bytes());
        h[32..40].copy_from_slice(&(sectors - 1).to_le_bytes());
        h[72..80].copy_from_slice(&2u64.to_le_bytes());
        h[80..84].copy_from_slice(&8u32.to_le_bytes());
        h[84..88].copy_from_slice(&128u32.to_le_bytes());
        b[1024..1024 + entries.len()].copy_from_slice(&entries);
        b.extend_from_slice(b"SPL");
        b
    }

    /// An ota image as OCFS's ingenic/pack.py writes it: "ota:kernel", and in a second sector the model, if any.
    fn ota(model: Option<&str>) -> Vec<u8> {
        let mut b = b"ota:kernel".to_vec();
        b.resize(512, 0);
        if let Some(m) = model {
            let mut second = format!("ocfs-model={m}\n").into_bytes();
            second.resize(512, 0);
            b.extend_from_slice(&second);
        }
        b
    }

    /// A package with a boot area, a kernel and an ota image naming `model`.
    fn package(model: Option<&str>) -> Vec<u8> {
        zip_of(&[
            ("configs/platforms.cfg", PLAT),
            (
                "configs/x2600/b.cfg",
                &cfg(&[
                    ("uboot", "0x0", "\"P|boot.bin\"", "1"),
                    ("kernel", "0x100000", "\"P|xImage\"", "1"),
                    ("ota", "0x400000", "\"P|ota.bin\"", "1"),
                ]),
            ),
            ("images/boot.bin", &boot(16384)),
            ("images/xImage", b"a kernel"),
            ("images/ota.bin", &ota(model)),
        ])
    }

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("scribbler-ocfs-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_package_is_written_as_the_cloner_writes_an_erased_emmc() {
        let d = scratch("write");
        let sectors = 16384u64;
        let kernel = vec![7u8; 3000];
        // (longer than the copy's buffer, with a megabyte of zeros in it: a hole in the image)
        let mut root = vec![0u8; (1 << 20) + 5000];
        root[0] = 1;
        root[(1 << 20) + 4999] = 9;
        let pkg = zip_of(&[
            ("configs/platforms.cfg", PLAT),
            (
                "configs/x2600/b.cfg",
                &cfg(&[
                    ("uboot", "0x0", "\"P.ingenic|boot.bin\"", "1"),
                    ("kernel", "0x100000", "\"P.ingenic|xImage\"", "1"),
                    ("rootfs", "0x200000", "\"Z:/build/out/rootfs.squashfs\"", "1"),
                    ("userdata", "0x4da00000", "", "0"),
                    ("ota", "0x400000", "\"P.ingenic|ota.bin\"", "1"),
                ]),
            ),
            ("images/boot.bin", &boot(sectors)),
            ("images/xImage", &kernel),
            ("images/rootfs.squashfs", &root),
            ("images/ota.bin", b"ota:kernel"),
        ]);
        std::fs::write(d.join("p.ingenic"), &pkg).unwrap();
        let said = std::cell::RefCell::new(Vec::new());
        let p = write_emmc(&d.join("p.ingenic"), &d.join("disk.img"), &|l| said.borrow_mut().push(l.to_string())).unwrap();
        assert_eq!(
            p.policies.iter().map(|q| (q.label.as_str(), q.offset, q.member.as_str())).collect::<Vec<_>>(),
            [
                ("uboot", 0, "images/boot.bin"),
                ("kernel", 0x100000, "images/xImage"),
                ("rootfs", 0x200000, "images/rootfs.squashfs"),
                ("ota", 0x400000, "images/ota.bin")
            ]
        );
        let img = std::fs::read(d.join("disk.img")).unwrap();
        assert_eq!(img.len() as u64, sectors * 512);
        assert!(img[..boot(sectors).len()] == boot(sectors)[..], "the boot area's bytes");
        assert!(img[0x100000..0x100000 + 3000] == kernel[..], "the kernel's bytes");
        assert!(img[0x200000..0x200000 + root.len()] == root[..], "the root file system's bytes");
        assert_eq!(&img[0x400000..0x40000a], b"ota:kernel");
        // erased between and after
        assert!(
            img[0x100000 + 3000..0x200000].iter().all(|&b| b == 0) && img[0x40000a..(sectors as usize - 3) * 512].iter().all(|&b| b == 0)
        );
        // the backup GPT: the entries before the last sector, the header in it, pointing back
        let last = &img[(sectors as usize - 1) * 512..];
        assert_eq!(&last[..8], b"EFI PART");
        assert_eq!(u64::from_le_bytes(last[24..32].try_into().unwrap()), sectors - 1);
        assert_eq!(u64::from_le_bytes(last[32..40].try_into().unwrap()), 1);
        assert_eq!(u64::from_le_bytes(last[72..80].try_into().unwrap()), sectors - 3);
        assert!(img[(sectors as usize - 3) * 512..(sectors as usize - 1) * 512] == img[1024..2048], "the backup entries");
        crate::flashforge::check_image(&d.join("disk.img")).unwrap();
        assert!(said.borrow().iter().any(|l| l.starts_with("kernel") && l.contains("images/xImage")));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_package_that_does_not_make_sense_is_refused() {
        let d = scratch("refuse");
        let try_it = |members: &[(&str, &[u8])]| -> String {
            std::fs::write(d.join("p.ingenic"), zip_of(members)).unwrap();
            format!("{:#}", write_emmc(&d.join("p.ingenic"), &d.join("disk.img"), &|_| {}).unwrap_err())
        };
        // not a zip; no platforms.cfg; a configuration that is not in it
        std::fs::write(d.join("p.ingenic"), b"not a zip").unwrap();
        assert!(
            format!("{:#}", write_emmc(&d.join("p.ingenic"), &d.join("disk.img"), &|_| {}).unwrap_err()).contains("is not an OCFS package")
        );
        assert!(try_it(&[("images/x", b"1")]).contains("no configs/platforms.cfg"));
        assert!(try_it(&[("configs/platforms.cfg", PLAT)]).contains("no configs/x2600/b.cfg"));
        // a member outside images/, by a name with a folder in it: only the name's last part is taken, and that is not there
        let up = cfg(&[("uboot", "0x0", "\"P|../configs/platforms.cfg\"", "1")]);
        assert!(try_it(&[("configs/platforms.cfg", PLAT), ("configs/x2600/b.cfg", &up)])
            .contains("names images/platforms.cfg, which is not in it"));
        let odd = cfg(&[("uboot", "0x0", "\"P|a b\"", "1")]);
        assert!(try_it(&[("configs/platforms.cfg", PLAT), ("configs/x2600/b.cfg", &odd)]).contains("does not take"));
        // nothing at 0; a boot area without a partition table; an image beyond the disk; another SoC
        let no_boot = cfg(&[("kernel", "0x100000", "\"P|xImage\"", "1")]);
        assert!(try_it(&[("configs/platforms.cfg", PLAT), ("configs/x2600/b.cfg", &no_boot), ("images/xImage", b"k")])
            .contains("writes no boot area"));
        let one = cfg(&[("uboot", "0x0", "\"P|boot.bin\"", "1")]);
        assert!(
            try_it(&[("configs/platforms.cfg", PLAT), ("configs/x2600/b.cfg", &one), ("images/boot.bin", &[0u8; 2048])]).contains("no GPT")
        );
        let far = cfg(&[("uboot", "0x0", "\"P|boot.bin\"", "1"), ("kernel", "0x7ffe00", "\"P|xImage\"", "1")]);
        assert!(try_it(&[
            ("configs/platforms.cfg", PLAT),
            ("configs/x2600/b.cfg", &far),
            ("images/boot.bin", &boot(16384)),
            ("images/xImage", &[1u8; 2048])
        ])
        .contains("does not fit the eMMC"));
        assert!(try_it(&[
            ("configs/platforms.cfg", b"[current]\nboard=b.cfg\nplatform=\"9,x2000\"\n"),
            ("configs/x2000/b.cfg", &one),
            ("images/boot.bin", &boot(16384))
        ])
        .contains("not the Creator 5's X2600"));
        let _ = std::fs::remove_dir_all(&d);
    }

    /// Every file under `dir`, by its path from there (with `/`), sorted.
    fn files_under(dir: &Path, from: &Path, out: &mut Vec<String>) {
        for e in std::fs::read_dir(dir).unwrap().flatten() {
            let p = e.path();
            if p.is_dir() {
                files_under(&p, from, out);
            } else {
                out.push(p.strip_prefix(from).unwrap().to_string_lossy().replace('\\', "/"));
            }
        }
        out.sort();
    }

    #[test]
    fn a_printer_made_from_a_package_holds_the_package_and_our_own_files_only() {
        // both variants: nothing in the new printer's folder but the eMMC written from the package and the four
        // erased chips' files, which are this program's own text - no file of FlashForge's, none taken from anywhere else
        for id in ["flashforge-creator5-ocfs", "flashforge-creator5-pro-ocfs"] {
            let model = crate::machine::model(id).unwrap();
            assert!(is_variant(&model) && model["chips"].as_object().is_some_and(|c| c.len() == 4), "{id}");
            // (a variant that named a place to take chip firmware from, or needed a printer's eMMC, would not be this path)
            assert!(model["firmware"]["files"].as_array().unwrap().iter().all(|f| f.as_str().unwrap().ends_with(".ingenic")), "{id}");
            let d = scratch(id);
            let sectors = 16384u64;
            let named = ocfs_model(&model).unwrap();
            let file = d.join(format!("OCFS-{}-9.9.9.ingenic", named.to_ascii_lowercase()));
            std::fs::write(&file, package(Some(named))).unwrap();
            let dir = d.join("printer");
            std::fs::create_dir_all(&dir).unwrap();
            let said = std::cell::RefCell::new(Vec::new());
            let made = new_printer(&model, &file, &dir, &|l| said.borrow_mut().push(l.to_string())).unwrap();
            assert!(said.borrow().iter().any(|l| l == &format!("the package is for the {}", model_words(named))), "{id}");
            let mut files = Vec::new();
            files_under(&dir, &dir, &mut files);
            assert_eq!(files, ["disk.img", "fw/eBoard.hex", "fw/heaterBoard.hex", "fw/levelBoard.hex", "fw/mainBoardGD.hex"], "{id}");
            // the chips' files: the erased chip of each family, byte for byte
            for (f, family) in
                [("eBoard.hex", "n32g455"), ("heaterBoard.hex", "n32g455"), ("levelBoard.hex", "n32g430"), ("mainBoardGD.hex", "gd32h737")]
            {
                assert_eq!(std::fs::read_to_string(dir.join("fw").join(f)).unwrap(), erased_hex(family).unwrap(), "{id}: {f}");
            }
            // the eMMC: the package's three images where it says, the backup of its own partition table, zeros elsewhere
            let img = std::fs::read(dir.join("disk.img")).unwrap();
            let mut want = vec![0u8; (sectors * 512) as usize];
            want[..boot(sectors).len()].copy_from_slice(&boot(sectors));
            want[0x100000..0x100008].copy_from_slice(b"a kernel");
            want[0x400000..0x400400].copy_from_slice(&ota(Some(named)));
            let end = want.len();
            let (entries, mut header) = (want[1024..2048].to_vec(), want[512..1024].to_vec());
            want[end - 3 * 512..end - 512].copy_from_slice(&entries);
            // (the backup header differs from the primary in its own place, the other's, the entries' and its checksum: taken as written)
            header.copy_from_slice(&img[end - 512..]);
            want[end - 512..].copy_from_slice(&header);
            assert!(img == want, "{id}: the eMMC holds something that is not the package's");
            assert_eq!(
                made.firmware,
                format!("OpenCreator from Scratch 9.9.9 (package {})", &crate::firmware::file_sha256(&file).unwrap()[..12])
            );
            assert_eq!(made.record["chips"], ERASED);
            let _ = std::fs::remove_dir_all(&d);
        }
    }

    #[test]
    fn erased_chips_are_valid_hex_of_one_erased_byte() {
        for (family, at) in [("gd32h737", 0x0800_0000u32), ("n32g455", 0x0801_0000), ("n32g430", 0x0800_4000)] {
            let (mut base, mut data) = (0u32, Vec::new());
            for l in erased_hex(family).unwrap().lines() {
                let b: Vec<u8> = (1..l.len()).step_by(2).map(|i| u8::from_str_radix(&l[i..i + 2], 16).unwrap()).collect();
                assert_eq!(b.iter().fold(0u8, |a, x| a.wrapping_add(*x)), 0, "{l}: checksum");
                assert_eq!(b[0] as usize + 5, b.len(), "{l}: length");
                match b[3] {
                    0 => data.push((base + ((b[1] as u32) << 8 | b[2] as u32), b[4..b.len() - 1].to_vec())),
                    4 => base = ((b[4] as u32) << 8 | b[5] as u32) << 16,
                    _ => {}
                }
            }
            assert_eq!(data, [(at, vec![0xff])], "{family}");
        }
    }

    #[test]
    fn versions_and_packages_that_keep_the_boot_area() {
        assert_eq!(version_of(Path::new("/x/OCFS-creator5-0.1.0.ingenic")).as_deref(), Some("0.1.0"));
        assert_eq!(version_of(Path::new("/x/OCFS-creator5pro-0.1.1.ingenic")).as_deref(), Some("0.1.1"));
        assert_eq!(version_of(Path::new("other.ingenic")), None);
        assert!(keeps_boot_area(Path::new("/x/OCFS-creator5pro-0.1.1-keep-spl.ingenic")));
        assert!(!keeps_boot_area(Path::new("/x/OCFS-creator5pro-0.1.1.ingenic")));
        // in the firmware folders: the model's own package, never one that keeps the boot area, nor the other model's
        let d = scratch("find");
        let (pro, plain) =
            (crate::machine::model("flashforge-creator5-pro-ocfs").unwrap(), crate::machine::model("flashforge-creator5-ocfs").unwrap());
        std::fs::write(d.join("OCFS-creator5pro-0.1.2-keep-spl.ingenic"), b"k").unwrap();
        assert_eq!(find_package_in(&pro, std::slice::from_ref(&d)), None);
        std::fs::write(d.join("OCFS-creator5pro-0.1.1.ingenic"), b"p").unwrap();
        assert_eq!(find_package_in(&pro, std::slice::from_ref(&d)), Some(d.join("OCFS-creator5pro-0.1.1.ingenic")));
        assert_eq!(find_package_in(&plain, std::slice::from_ref(&d)), None);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_package_for_the_other_model_is_refused_and_one_that_names_none_is_taken_with_a_warning() {
        let d = scratch("models");
        let pro = crate::machine::model("flashforge-creator5-pro-ocfs").unwrap();
        let file = d.join("OCFS-creator5-9.9.9.ingenic");
        std::fs::write(&file, package(Some("Creator5"))).unwrap();
        assert_eq!(model_named(&file).unwrap().as_deref(), Some("Creator5"));
        let err = format!("{:#}", new_printer(&pro, &file, &d.join("p1"), &|_| {}).err().unwrap());
        assert!(
            err.contains("package for the Creator 5, not the Creator 5 Pro") && err.contains("OCFS-creator5pro-<version>.ingenic"),
            "{err}"
        );
        assert!(!d.join("p1").join("disk.img").exists());
        // the one-package form (0.1.0): no model named
        std::fs::write(&file, package(None)).unwrap();
        assert_eq!(model_named(&file).unwrap(), None);
        std::fs::create_dir_all(d.join("p2")).unwrap();
        let said = std::cell::RefCell::new(Vec::new());
        new_printer(&pro, &file, &d.join("p2"), &|l| said.borrow_mut().push(l.to_string())).unwrap();
        assert!(said.borrow().iter().any(|l| l.starts_with("warning: the package names no model") && l.contains("touchscreen")));
        // a package that keeps the boot area: not one to make a printer from
        let keep = d.join("OCFS-creator5pro-9.9.9-keep-spl.ingenic");
        std::fs::write(&keep, package(Some("Creator5Pro"))).unwrap();
        assert!(
            format!("{:#}", new_printer(&pro, &keep, &d.join("p3"), &|_| {}).err().unwrap()).contains("keeps the printer's own boot area")
        );
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn an_unpublished_package_is_never_downloaded() {
        // a release named before it is published: no SHA-256, so not downloadable
        let mut m = crate::machine::model("flashforge-creator5-pro-ocfs").unwrap();
        m["firmware"]["fetch"] =
            json!({"file": "OCFS-creator5pro-9.9.9.ingenic", "url": "https://example.invalid/OCFS-creator5pro-9.9.9.ingenic"});
        m["firmware"]["files"] = json!(["OCFS-nothing-here-*.ingenic"]);
        assert!(!published(&m));
        let err = format!("{:#}", package_for(&m, &|_| {}).unwrap_err());
        assert!(err.contains("not published yet") && err.contains("./build.sh"), "{err}");
        m["firmware"]["fetch"]["sha256"] = json!("00");
        assert!(published(&m));
    }
}
