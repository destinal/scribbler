//! A disk image put together from parts: a partition table of our own (GPT) and, in each
//! partition, a file, a line of text, or a file system made here from trees of files - a
//! read-only squashfs (as vendors' root file systems are) or an ext4 (`ext4fs`). For a printer
//! whose maker publishes no image but whose system can be had as files: a kernel, a root file
//! system's tree, an update's folders.
//!
//! The trees come out of `.tar.gz` archives (`Tar`) and never touch this computer's file system:
//! names this computer cannot hold (case, `:`), symbolic links and modes stay what they are, and
//! nothing of the archive can be run here by accident. What is read is not trusted: paths that
//! leave the tree are refused, sizes are bounded.
//!
//! The description (`image`), JSON:
//!
//! ```json
//! {"first_mib": 8, "partitions": [
//!   {"name": "kernel", "mib": 8, "member": {"archive": "a.tar.gz", "path": "*/kernel/xImage*", "sha256": "..."}},
//!   {"name": "rootfs", "mib": 100, "squashfs": [{"archive": "a.tar.gz", "under": "*/rootfs", "dirs": ["proc", "sys"],
//!                                                "without": ["etc/x"], "modes": {"bin/busybox": "4755"}}]},
//!   {"name": "ota", "mib": 1, "text": "ota:kernel\n"},
//!   {"name": "usershare", "mib": 1024, "ext4": [{"archive": "a.tar.gz", "under": "*/software", "into": "PROGRAM/software"}], "label": "prog"},
//!   {"name": "userdata", "rest": true, "ext4": []}]}
//! ```
//!
//! "under": the folder of the archive whose content is taken (`*` stands for any one name: the
//! top folder a forge puts round a commit's files); "into": where it goes in the file system
//! (where "under" is one file: the file's own path there);
//! "without": paths under it that are left out; "dirs": empty directories added (mount points,
//! which archives of a version-control system do not keep); "modes": octal modes for paths
//! (archives of a version-control system keep only "runs" or "does not"). Everything is root's.

use crate::disk;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

const SECTOR: u64 = 512;
const MIB: u64 = 1 << 20;
/// one file of an archive: more is not a printer's file
const FILE_MAX: u64 = 512 * MIB;
/// all the files of one file system
const TREE_MAX: u64 = 4096 * MIB;
/// a disk larger than this is a mistake in the description
const DISK_MAX: u64 = 64 * 1024 * MIB;

/// What an archive's entry is.
#[derive(Debug, Clone, PartialEq)]
pub enum Kind {
    Dir,
    File(Vec<u8>),
    Link(String),
}

/// A path of a tree (no leading `/`, no `.` or `..`), its mode (permission bits) and what it is.
#[derive(Debug, Clone)]
pub struct Node {
    pub mode: u16,
    pub kind: Kind,
}

pub type Tree = BTreeMap<String, Node>;

/// A path as the tree keeps it, or None for one that would leave it.
fn clean(path: &str) -> Option<String> {
    let mut out: Vec<&str> = Vec::new();
    for c in path.split('/') {
        match c {
            "" | "." => {}
            ".." => return None,
            c if c.contains('\0') || c.contains('\\') => return None,
            c => out.push(c),
        }
    }
    Some(out.join("/"))
}

fn octal(field: &[u8]) -> u64 {
    field.iter().take_while(|b| **b != 0 && **b != b' ').fold(0u64, |n, b| {
        if (b'0'..=b'7').contains(b) {
            n.saturating_mul(8) + (*b - b'0') as u64
        } else {
            n
        }
    })
}

fn text(field: &[u8]) -> String {
    String::from_utf8_lossy(&field[..field.iter().position(|b| *b == 0).unwrap_or(field.len())]).to_string()
}

/// The entries of a `.tar.gz` (ustar, with pax and GNU long names), given to `each` in the
/// archive's order: (path, mode, kind). `want` says whether a path's data is to be read (else
/// its bytes are passed over). Hard links, devices and the like are passed over.
pub fn tar_gz(archive: &Path, want: &dyn Fn(&str) -> bool, each: &mut dyn FnMut(String, u16, Kind) -> Result<()>) -> Result<()> {
    let f = File::open(archive).with_context(|| format!("reading {}", archive.display()))?;
    let mut r = flate2::read::MultiGzDecoder::new(std::io::BufReader::new(f));
    let mut head = [0u8; 512];
    let (mut long_name, mut long_link): (Option<String>, Option<String>) = (None, None);
    let mut total = 0u64;
    loop {
        if r.read_exact(&mut head).is_err() || head.iter().all(|b| *b == 0) {
            return Ok(());
        }
        let size = octal(&head[124..136]);
        let kind = head[156];
        let padded = size.div_ceil(512) * 512;
        let data = |r: &mut dyn Read, keep: bool| -> Result<Vec<u8>> {
            if keep && size > FILE_MAX {
                bail!("{}: an entry of {size} bytes", archive.display());
            }
            let mut buf = Vec::new();
            if keep {
                r.take(size).read_to_end(&mut buf)?;
                if buf.len() as u64 != size {
                    bail!("{}: the archive ends in the middle of a file", archive.display());
                }
                std::io::copy(&mut r.take(padded - size), &mut std::io::sink())?;
            } else if std::io::copy(&mut r.take(padded), &mut std::io::sink())? != padded {
                bail!("{}: the archive ends in the middle of a file", archive.display());
            }
            Ok(buf)
        };
        match kind {
            b'x' => {
                // pax: "LEN key=value\n" records
                let d = data(&mut r, true)?;
                let mut rest = &d[..];
                while let Some(sp) = rest.iter().position(|b| *b == b' ') {
                    let Some(len) =
                        std::str::from_utf8(&rest[..sp]).ok().and_then(|s| s.parse::<usize>().ok()).filter(|l| *l > sp && *l <= rest.len())
                    else {
                        break;
                    };
                    let rec = String::from_utf8_lossy(&rest[sp + 1..len]).trim_end_matches('\n').to_string();
                    if let Some(v) = rec.strip_prefix("path=") {
                        long_name = Some(v.to_string());
                    } else if let Some(v) = rec.strip_prefix("linkpath=") {
                        long_link = Some(v.to_string());
                    }
                    rest = &rest[len..];
                }
                continue;
            }
            b'L' => {
                long_name = Some(text(&data(&mut r, true)?));
                continue;
            }
            b'K' => {
                long_link = Some(text(&data(&mut r, true)?));
                continue;
            }
            b'g' => {
                data(&mut r, false)?;
                continue;
            }
            _ => {}
        }
        let name = long_name.take().unwrap_or_else(|| {
            let (prefix, name) = (text(&head[345..500]), text(&head[0..100]));
            if &head[257..262] == b"ustar" && !prefix.is_empty() {
                format!("{prefix}/{name}")
            } else {
                name
            }
        });
        let link = long_link.take().unwrap_or_else(|| text(&head[157..257]));
        let mode = (octal(&head[100..108]) & 0o7777) as u16;
        let Some(path) = clean(&name) else { bail!("{}: an entry's path leaves the archive ({name})", archive.display()) };
        match kind {
            b'5' => {
                data(&mut r, false)?;
                each(path, mode, Kind::Dir)?;
            }
            b'2' => {
                data(&mut r, false)?;
                each(path, mode, Kind::Link(link))?;
            }
            b'0' | 0 => {
                let keep = want(&path);
                let d = data(&mut r, keep)?;
                if keep {
                    total += size;
                    if total > TREE_MAX {
                        bail!("{}: more than {} MiB of files", archive.display(), TREE_MAX / MIB);
                    }
                    each(path, mode, Kind::File(d))?;
                }
            }
            _ => {
                data(&mut r, false)?;
            }
        }
    }
}

/// Whether `path` is `pattern` (name by name; `*` in a name stands for any run of characters),
/// or lies under it: what is left of the path then ("" for the pattern itself).
fn under<'a>(pattern: &str, path: &'a str) -> Option<&'a str> {
    let pats: Vec<&str> = pattern.split('/').filter(|c| !c.is_empty()).collect();
    let mut rest = path;
    for p in &pats {
        let (name, after) = rest.split_once('/').unwrap_or((rest, ""));
        if name.is_empty() || !glob(p, name) {
            return None;
        }
        rest = after;
    }
    Some(rest)
}

fn glob(pattern: &str, s: &str) -> bool {
    match pattern.split_once('*') {
        None => pattern == s,
        Some((a, b)) => {
            s.len() >= a.len()
                && s.starts_with(a)
                && (0..=s.len() - a.len()).any(|i| s.is_char_boundary(a.len() + i) && glob(b, &s[a.len() + i..]))
        }
    }
}

fn mode_of(v: &Value) -> Result<u16> {
    v.as_str()
        .and_then(|s| u16::from_str_radix(s, 8).ok())
        .filter(|m| *m <= 0o7777)
        .ok_or_else(|| anyhow!("a mode is octal digits in a string (\"4755\"), not {v}"))
}

/// A file system's tree from its sources (the description's list under "squashfs" or "ext4").
pub fn tree(sources: &Value) -> Result<Tree> {
    let mut t = Tree::new();
    for s in sources.as_array().ok_or_else(|| anyhow!("a file system's sources are a list"))? {
        for k in s.as_object().ok_or_else(|| anyhow!("a source is an object"))?.keys() {
            if !["archive", "under", "into", "without", "dirs", "modes", "comment"].contains(&k.as_str()) {
                bail!("a source: unknown key \"{k}\"");
            }
        }
        let into = clean(s["into"].as_str().unwrap_or("")).ok_or_else(|| anyhow!("\"into\" leaves the file system"))?;
        let at = |rest: &str| {
            if into.is_empty() {
                rest.to_string()
            } else if rest.is_empty() {
                into.clone()
            } else {
                format!("{into}/{rest}")
            }
        };
        // the folders the content goes into
        let mut dir = String::new();
        for c in into.split('/').filter(|c| !c.is_empty()) {
            dir = if dir.is_empty() { c.to_string() } else { format!("{dir}/{c}") };
            t.entry(dir.clone()).or_insert(Node { mode: 0o755, kind: Kind::Dir });
        }
        if let Some(archive) = s["archive"].as_str() {
            let pattern = s["under"].as_str().unwrap_or("");
            let without: Vec<String> = s["without"].as_array().into_iter().flatten().filter_map(|w| w.as_str().and_then(clean)).collect();
            let take = |path: &str| -> Option<String> {
                let rest = under(pattern, path)?;
                if without.iter().any(|w| rest == w || rest.strip_prefix(w.as_str()).is_some_and(|r| r.starts_with('/'))) {
                    return None;
                }
                // ("under" itself: taken where it is one file, which "into" then names)
                (!rest.is_empty() || !into.is_empty()).then(|| at(rest))
            };
            let mut n = 0usize;
            tar_gz(Path::new(archive), &|p| take(p).is_some(), &mut |path, mode, kind| {
                if let Some(to) = take(&path).filter(|to| *to != into || matches!(kind, Kind::File(_))) {
                    let mode = match kind {
                        Kind::Dir => 0o755,
                        Kind::Link(_) => 0o777,
                        Kind::File(_) => {
                            if mode & 0o111 != 0 {
                                0o755
                            } else {
                                0o644
                            }
                        }
                    };
                    t.insert(to, Node { mode, kind });
                    n += 1;
                }
                Ok(())
            })?;
            if n == 0 {
                bail!("{archive} has nothing under {pattern}");
            }
        }
        for d in s["dirs"].as_array().into_iter().flatten() {
            let d = d.as_str().and_then(clean).filter(|d| !d.is_empty()).ok_or_else(|| anyhow!("\"dirs\" are paths in the file system"))?;
            t.entry(at(&d)).or_insert(Node { mode: 0o755, kind: Kind::Dir });
        }
        for (p, m) in s["modes"].as_object().into_iter().flatten() {
            let p = at(&clean(p).ok_or_else(|| anyhow!("\"modes\": {p} leaves the file system"))?);
            t.get_mut(&p).ok_or_else(|| anyhow!("\"modes\": there is no {p}"))?.mode = mode_of(m)?;
        }
    }
    // every path's folders are there, and are folders
    let paths: Vec<String> = t.keys().cloned().collect();
    for p in paths {
        let mut at = 0;
        while let Some(i) = p[at..].find('/') {
            let parent = &p[..at + i];
            match t.get(parent) {
                None => {
                    t.insert(parent.to_string(), Node { mode: 0o755, kind: Kind::Dir });
                }
                Some(n) if n.kind != Kind::Dir => bail!("{p} lies under {parent}, which is not a folder"),
                _ => {}
            }
            at += i + 1;
        }
    }
    Ok(t)
}

/// A squashfs (LZO, as Linux reads it) of the tree, everything root's.
pub fn squashfs(t: &Tree, time: u32) -> Result<Vec<u8>> {
    use backhand::{compression::Compressor, FilesystemCompressor, FilesystemWriter, NodeHeader};
    let mut w = FilesystemWriter::default();
    w.set_compressor(FilesystemCompressor::new(Compressor::Lzo, None).map_err(|e| anyhow!("squashfs: {e}"))?);
    w.set_time(time);
    w.set_root_mode(0o755);
    w.set_only_root_id();
    for (path, n) in t {
        let h = NodeHeader::new(n.mode, 0, 0, time);
        let at = format!("/{path}");
        match &n.kind {
            Kind::Dir => w.push_dir(&at, h),
            Kind::File(d) => w.push_file(std::io::Cursor::new(d.clone()), &at, h),
            Kind::Link(to) => w.push_symlink(to, &at, h),
        }
        .map_err(|e| anyhow!("squashfs: {path}: {e}"))?;
    }
    let mut out = std::io::Cursor::new(Vec::new());
    w.write(&mut out).map_err(|e| anyhow!("squashfs: {e}"))?;
    Ok(out.into_inner())
}

/// An ext4 with the tree in `bytes` of `image` from `offset` on, everything root's.
pub fn ext4(t: &Tree, image: &Path, offset: u64, bytes: u64, label: &str, time: u32) -> Result<()> {
    let mut f = std::fs::OpenOptions::new().read(true).write(true).open(image)?;
    ext4fs::mkfs::make(&mut f, offset, bytes, label).map_err(|e| anyhow!("making the ext4 file system: {e}"))?;
    drop(f);
    let part = ext4fs::Part::open(image, offset, Some(bytes), true)?;
    let mut fs = ext4fs::Fs::open_rw(Box::new(part)).map_err(|e| anyhow!("the new ext4 file system: {e}"))?;
    fs.set_now(time);
    for (path, n) in t {
        let at = format!("/{path}");
        match &n.kind {
            Kind::Dir => fs.mkdir(&at, n.mode, 0, 0).map(|_| ()),
            Kind::File(d) => fs.write_file(&at, &mut &d[..], n.mode, 0, 0).map(|_| ()),
            Kind::Link(to) => fs.symlink(&at, to.as_bytes(), 0, 0).map(|_| ()),
        }
        .map_err(|e| anyhow!("ext4: {path}: {e}"))?;
    }
    fs.sync().map_err(|e| anyhow!("ext4: {e}"))?;
    Ok(())
}

/// One file of an archive, by a pattern of its path; its SHA-256 as named, where one is.
fn member(m: &Value) -> Result<Vec<u8>> {
    let (archive, pattern) = (
        m["archive"].as_str().ok_or_else(|| anyhow!("\"member\" names its archive"))?,
        m["path"].as_str().ok_or_else(|| anyhow!("\"member\" names its path"))?,
    );
    let is = |p: &str| under(pattern, p) == Some("");
    let mut found: Option<Vec<u8>> = None;
    tar_gz(Path::new(archive), &is, &mut |p, _, kind| {
        if let (true, Kind::File(d)) = (is(&p), kind) {
            if found.is_some() {
                bail!("{archive} has more than one file {pattern}");
            }
            found = Some(d);
        }
        Ok(())
    })?;
    let d = found.ok_or_else(|| anyhow!("{archive} has no file {pattern}"))?;
    if let Some(want) = m["sha256"].as_str() {
        let got = crate::fat::hex(&Sha256::digest(&d));
        if !got.eq_ignore_ascii_case(want) {
            bail!("{pattern} of {archive} is not the file the description names (SHA-256 {got})");
        }
    }
    Ok(d)
}

fn crc32(data: &[u8]) -> u32 {
    let mut c = 0xffff_ffffu32;
    for &b in data {
        c ^= b as u32;
        for _ in 0..8 {
            c = if c & 1 != 0 { (c >> 1) ^ 0xedb8_8320 } else { c >> 1 };
        }
    }
    !c
}

/// A GUID that is the same every time for the same words (an image made twice is the same).
fn guid(words: &str) -> [u8; 16] {
    let mut g: [u8; 16] = Sha256::digest(words.as_bytes())[..16].try_into().unwrap();
    g[7] = (g[7] & 0x0f) | 0x40;
    g[8] = (g[8] & 0x3f) | 0x80;
    g
}

/// The GPT of a disk of `disk` bytes: (name, first sector, last sector) each. Written at both ends.
fn write_gpt(f: &mut File, disk: u64, parts: &[(String, u64, u64)]) -> Result<()> {
    const ENTRIES: u64 = 128;
    // "Linux filesystem data", as stored
    const LINUX: [u8; 16] = [0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4];
    let last_lba = disk / SECTOR - 1;
    let mut entries = vec![0u8; (ENTRIES * 128) as usize];
    for (i, (name, first, last)) in parts.iter().enumerate() {
        let e = &mut entries[i * 128..(i + 1) * 128];
        e[..16].copy_from_slice(&LINUX);
        e[16..32].copy_from_slice(&guid(&format!("partition {i} {name}")));
        e[32..40].copy_from_slice(&first.to_le_bytes());
        e[40..48].copy_from_slice(&last.to_le_bytes());
        for (k, u) in name.encode_utf16().take(35).enumerate() {
            e[56 + 2 * k..58 + 2 * k].copy_from_slice(&u.to_le_bytes());
        }
    }
    let header = |my: u64, other: u64, entries_lba: u64| {
        let mut h = vec![0u8; SECTOR as usize];
        h[..8].copy_from_slice(b"EFI PART");
        h[8..12].copy_from_slice(&0x0001_0000u32.to_le_bytes());
        h[12..16].copy_from_slice(&92u32.to_le_bytes());
        h[24..32].copy_from_slice(&my.to_le_bytes());
        h[32..40].copy_from_slice(&other.to_le_bytes());
        h[40..48].copy_from_slice(&34u64.to_le_bytes());
        h[48..56].copy_from_slice(&(last_lba - 33).to_le_bytes());
        h[56..72].copy_from_slice(&guid(&format!("disk {}", parts.iter().map(|p| p.0.as_str()).collect::<Vec<_>>().join(" "))));
        h[72..80].copy_from_slice(&entries_lba.to_le_bytes());
        h[80..84].copy_from_slice(&(ENTRIES as u32).to_le_bytes());
        h[84..88].copy_from_slice(&128u32.to_le_bytes());
        h[88..92].copy_from_slice(&crc32(&entries).to_le_bytes());
        let c = crc32(&h[..92]);
        h[16..20].copy_from_slice(&c.to_le_bytes());
        h
    };
    // the protective MBR: one partition of type 0xEE over the disk
    let mut mbr = vec![0u8; SECTOR as usize];
    mbr[446 + 4] = 0xee;
    mbr[446 + 8..446 + 12].copy_from_slice(&1u32.to_le_bytes());
    mbr[446 + 12..446 + 16].copy_from_slice(&(last_lba.min(u32::MAX as u64) as u32).to_le_bytes());
    mbr[510] = 0x55;
    mbr[511] = 0xaa;
    f.seek(SeekFrom::Start(0))?;
    f.write_all(&mbr)?;
    f.write_all(&header(1, last_lba, 2))?;
    f.write_all(&entries)?;
    f.seek(SeekFrom::Start((last_lba - 32) * SECTOR))?;
    f.write_all(&entries)?;
    f.write_all(&header(last_lba, 1, last_lba - 32))?;
    Ok(())
}

/// The image `out` (sparse) as the description says; `bytes`: the disk's size where the
/// description has a partition that takes the rest ("rest": true, the last one).
pub fn image(description: &Value, bytes: Option<u64>, out: &Path, say: &dyn Fn(&str)) -> Result<()> {
    let list = description["partitions"]
        .as_array()
        .filter(|l| !l.is_empty() && l.len() <= 128)
        .ok_or_else(|| anyhow!("the description has \"partitions\""))?;
    let time = description["time"].as_u64().unwrap_or(1_700_000_000) as u32;
    let mut at = description["first_mib"].as_u64().unwrap_or(1).max(1) * MIB;
    let mut parts: Vec<(String, u64, u64)> = Vec::new();
    for (i, p) in list.iter().enumerate() {
        for k in p.as_object().ok_or_else(|| anyhow!("a partition is an object"))?.keys() {
            if !["name", "mib", "rest", "file", "member", "text", "squashfs", "ext4", "label", "comment"].contains(&k.as_str()) {
                bail!("partition {}: unknown key \"{k}\"", i + 1);
            }
        }
        let name = p["name"]
            .as_str()
            .filter(|n| !n.is_empty() && n.len() <= 35)
            .ok_or_else(|| anyhow!("partition {}: its \"name\"", i + 1))?
            .to_string();
        let size = match (p["mib"].as_u64(), p["rest"] == true, bytes) {
            (Some(m), false, _) if m > 0 => m * MIB,
            (None, true, Some(b)) if i + 1 == list.len() && b > at + 2 * MIB => (b - at - MIB) / MIB * MIB,
            (None, true, None) => bail!("partition {name} takes the rest of a disk whose size was not given"),
            _ => bail!("partition {name}: \"mib\" (its size), or \"rest\": true for the last one on a disk large enough"),
        };
        if at + size + MIB > DISK_MAX {
            bail!("the disk would be larger than {} GiB", DISK_MAX >> 30);
        }
        parts.push((name, at / SECTOR, (at + size) / SECTOR - 1));
        at += size;
    }
    let disk = bytes.unwrap_or(at + MIB);
    if disk < at + MIB {
        bail!("the partitions need {} MiB, the disk has {}", (at + MIB) / MIB, disk / MIB);
    }
    let mut f = File::create(out)?;
    disk::make_sparse(&f);
    f.set_len(disk)?;
    write_gpt(&mut f, disk, &parts)?;
    drop(f);
    for (p, (name, first, last)) in list.iter().zip(&parts) {
        let (offset, size) = (first * SECTOR, (last + 1 - first) * SECTOR);
        let put = |data: &[u8], what: &str| -> Result<()> {
            if data.len() as u64 > size {
                bail!("partition {name}: {what} of {} bytes does not fit its {} MiB", data.len(), size / MIB);
            }
            let mut f = std::fs::OpenOptions::new().write(true).open(out)?;
            f.seek(SeekFrom::Start(offset))?;
            f.write_all(data)?;
            say(&format!("{name}: {what}, {} KiB of {} MiB", data.len().div_ceil(1024), size / MIB));
            Ok(())
        };
        if let Some(file) = p["file"].as_str() {
            let n = std::fs::metadata(file).with_context(|| format!("partition {name}: {file}"))?.len();
            if n > size {
                bail!("partition {name}: {file} ({n} bytes) does not fit its {} MiB", size / MIB);
            }
            put(&std::fs::read(file)?, "a file")?;
        } else if p["member"].is_object() {
            put(&member(&p["member"]).with_context(|| format!("partition {name}"))?, "a file of an archive")?;
        } else if let Some(t) = p["text"].as_str() {
            put(t.as_bytes(), "text")?;
        } else if !p["squashfs"].is_null() {
            let t = tree(&p["squashfs"]).with_context(|| format!("partition {name}"))?;
            put(&squashfs(&t, time)?, &format!("a squashfs of {} files and folders", t.len()))?;
        } else if !p["ext4"].is_null() {
            let t = tree(&p["ext4"]).with_context(|| format!("partition {name}"))?;
            ext4(&t, out, offset, size, p["label"].as_str().unwrap_or(""), time).with_context(|| format!("partition {name}"))?;
            say(&format!("{name}: an ext4 of {} files and folders, {} MiB", t.len(), size / MIB));
        } else {
            say(&format!("{name}: empty, {} MiB", size / MIB));
        }
    }
    say(&format!("the disk: {:.2} GiB", disk as f64 / (1u64 << 30) as f64));
    Ok(())
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use serde_json::json;

    /// A `.tar.gz` of made-up entries: (path, 'd' | 'f' | 'l', mode, data or link target).
    pub(crate) fn tar_gz_of(entries: &[(&str, char, u32, &[u8])]) -> Vec<u8> {
        let mut tar = Vec::new();
        let header = |name: &str, kind: u8, mode: u32, size: usize, link: &str| {
            let mut h = [0u8; 512];
            h[..name.len()].copy_from_slice(name.as_bytes());
            h[100..108].copy_from_slice(format!("{mode:07o}\0").as_bytes());
            h[124..136].copy_from_slice(format!("{size:011o}\0").as_bytes());
            h[156] = kind;
            h[157..157 + link.len()].copy_from_slice(link.as_bytes());
            h[257..263].copy_from_slice(b"ustar\0");
            h[148..156].copy_from_slice(b"        ");
            let sum: u32 = h.iter().map(|b| *b as u32).sum();
            h[148..156].copy_from_slice(format!("{sum:06o}\0 ").as_bytes());
            h
        };
        for (path, kind, mode, data) in entries {
            // a long path as pax writes it, as a forge's archives have them
            let short = if path.len() > 99 {
                let rec = format!("path={path}\n");
                let mut len = rec.len() + 3;
                len = format!("{len} {rec}").len();
                let rec = format!("{len} {rec}");
                tar.extend_from_slice(&header("pax", b'x', 0o644, rec.len(), ""));
                tar.extend_from_slice(rec.as_bytes());
                tar.resize(tar.len().div_ceil(512) * 512, 0);
                "long"
            } else {
                path
            };
            match kind {
                'd' => tar.extend_from_slice(&header(short, b'5', *mode, 0, "")),
                'l' => tar.extend_from_slice(&header(short, b'2', *mode, 0, std::str::from_utf8(data).unwrap())),
                _ => {
                    tar.extend_from_slice(&header(short, b'0', *mode, data.len(), ""));
                    tar.extend_from_slice(data);
                    tar.resize(tar.len().div_ceil(512) * 512, 0);
                }
            }
        }
        tar.resize(tar.len() + 1024, 0);
        let mut gz = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
        gz.write_all(&tar).unwrap();
        gz.finish().unwrap()
    }

    fn made_up(dir: &Path) -> std::path::PathBuf {
        let long = format!("top-1234/sw/{}/deep.txt", "d".repeat(120));
        let big: Vec<u8> = (0..300_000u32).map(|i| (i * 7 % 251) as u8).collect();
        let a = dir.join("a.tar.gz");
        std::fs::write(
            &a,
            tar_gz_of(&[
                ("top-1234/", 'd', 0o755, b""),
                ("top-1234/kernel/boot.bin", 'f', 0o644, b"KERNEL-BYTES"),
                ("top-1234/root/", 'd', 0o755, b""),
                ("top-1234/root/bin/", 'd', 0o755, b""),
                ("top-1234/root/bin/tool", 'f', 0o755, b"#!/bin/sh\necho hi\n"),
                ("top-1234/root/bin/sh", 'l', 0o777, b"tool"),
                ("top-1234/root/etc/name", 'f', 0o644, b"made up\n"),
                ("top-1234/root/etc/secret/key", 'f', 0o644, b"not taken"),
                ("top-1234/root/Big:File", 'f', 0o644, &big),
                ("top-1234/sw/run.sh", 'f', 0o755, b"exit 0\n"),
                (&long, 'f', 0o644, b"deep"),
            ]),
        )
        .unwrap();
        a
    }

    #[test]
    fn a_tree_from_an_archive() {
        let dir = std::env::temp_dir().join(format!("scribbler-parts-tree-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let a = made_up(&dir);
        let t = tree(&json!([{"archive": a, "under": "*/root", "without": ["etc/secret"], "dirs": ["proc", "usr/prog"], "modes": {"bin/tool": "4755"}},
                             {"archive": a, "under": "top-*/sw", "into": "opt/sw"},
                             {"archive": a, "under": "*/kernel/boot.bin", "into": "boot/k.bin"}])).unwrap();
        assert_eq!(t["boot/k.bin"].kind, Kind::File(b"KERNEL-BYTES".to_vec()));
        assert_eq!(t["boot"].kind, Kind::Dir);
        assert_eq!(t["bin/tool"].mode, 0o4755);
        assert_eq!(t["bin/sh"].kind, Kind::Link("tool".into()));
        assert_eq!(t["etc/name"].kind, Kind::File(b"made up\n".to_vec()));
        assert!(!t.keys().any(|k| k.starts_with("etc/secret")));
        assert_eq!(t["proc"].kind, Kind::Dir);
        assert_eq!(t["usr"].kind, Kind::Dir);
        assert_eq!(t["opt/sw/run.sh"].mode, 0o755);
        assert_eq!(t[&format!("opt/sw/{}/deep.txt", "d".repeat(120))].kind, Kind::File(b"deep".to_vec()));
        assert!(!t.contains_key("kernel") && t.contains_key("Big:File"));
        // what is not understood, or not there, is said
        assert!(tree(&json!([{"archive": a, "under": "*/nothing"}])).is_err());
        assert!(tree(&json!([{"archive": a, "under": "*/root", "modes": {"bin/none": "755"}}])).is_err());
        assert!(tree(&json!([{"archive": a, "undr": "x"}])).is_err());
        assert!(tree(&json!([{"into": "../x"}])).is_err());
        // a path that leaves the archive
        let bad = dir.join("bad.tar.gz");
        std::fs::write(&bad, tar_gz_of(&[("top/../../x", 'f', 0o644, b"x")])).unwrap();
        assert!(tree(&json!([{"archive": bad, "under": "top"}])).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn an_image_from_parts() {
        let dir = std::env::temp_dir().join(format!("scribbler-parts-image-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let a = made_up(&dir);
        let out = dir.join("disk.img");
        let sha = crate::fat::hex(&Sha256::digest(b"KERNEL-BYTES"));
        let d = json!({"first_mib": 2, "partitions": [
            {"name": "kernel", "mib": 1, "member": {"archive": a, "path": "*/kernel/boot*", "sha256": sha}},
            {"name": "rootfs", "mib": 4, "squashfs": [{"archive": a, "under": "*/root", "dirs": ["proc"], "modes": {"bin/tool": "4755"}}]},
            {"name": "ota", "mib": 1, "text": "ota:kernel\n"},
            {"name": "prog", "mib": 16, "ext4": [{"archive": a, "under": "*/sw", "into": "PROGRAM/sw"}], "label": "prog"},
            {"name": "data", "rest": true, "ext4": []}]});
        let lines = std::cell::RefCell::new(Vec::new());
        image(&d, Some(64 * MIB), &out, &|l| lines.borrow_mut().push(l.to_string())).unwrap();
        assert_eq!(std::fs::metadata(&out).unwrap().len(), 64 * MIB);
        // the table, as the rest of this program reads it
        assert_eq!(disk::partition_range(&out, "kernel"), Some((2 * MIB, MIB)));
        assert_eq!(disk::partition_range(&out, "data"), Some((24 * MIB, 39 * MIB)));
        let mut all = Vec::new();
        File::open(&out).unwrap().read_to_end(&mut all).unwrap();
        assert_eq!(&all[2 * MIB as usize..2 * MIB as usize + 12], b"KERNEL-BYTES");
        assert_eq!(&all[7 * MIB as usize..7 * MIB as usize + 11], b"ota:kernel\n");
        // the backup table at the end says the same
        assert_eq!(&all[all.len() - 512..all.len() - 504], b"EFI PART");
        // the squashfs, read back
        let (at, len) = disk::partition_range(&out, "rootfs").unwrap();
        let sq = all[at as usize..(at + len) as usize].to_vec();
        let fs = backhand::FilesystemReader::from_reader(std::io::Cursor::new(sq)).unwrap();
        let mut seen = std::collections::HashMap::new();
        for n in fs.files() {
            let what = match &n.inner {
                backhand::InnerNode::File(f) => {
                    let mut d = Vec::new();
                    fs.file(f).reader().read_to_end(&mut d).unwrap();
                    format!("file {} {:o}", d.len(), n.header.permissions)
                }
                backhand::InnerNode::Symlink(l) => format!("link {}", l.link.display()),
                backhand::InnerNode::Dir(_) => "dir".into(),
                _ => "other".into(),
            };
            seen.insert(n.fullpath.to_string_lossy().replace('\\', "/"), what);
        }
        assert_eq!(seen["/bin/tool"], "file 18 4755");
        assert_eq!(seen["/bin/sh"], "link tool");
        assert_eq!(seen["/proc"], "dir");
        assert_eq!(seen["/Big:File"], "file 300000 644");
        // the ext4 file systems, as the rest of this program reads them
        let prog = disk::Fs::open(&out, "prog").unwrap();
        assert_eq!(prog.read("/PROGRAM/sw/run.sh"), b"exit 0\n");
        assert_eq!(prog.read(&format!("/PROGRAM/sw/{}/deep.txt", "d".repeat(120))), b"deep");
        prog.check().unwrap();
        let data = disk::Fs::open(&out, "data").unwrap();
        assert!(data.usable());
        // made again, it is the same disk
        let again = dir.join("again.img");
        image(&d, Some(64 * MIB), &again, &|_| {}).unwrap();
        let mut b = Vec::new();
        File::open(&again).unwrap().read_to_end(&mut b).unwrap();
        assert!(all[..3 * MIB as usize] == b[..3 * MIB as usize], "the table and the kernel are the same bytes each time");
        // what cannot be
        assert!(image(&json!({"partitions": [{"name": "a", "rest": true}]}), None, &again, &|_| {}).is_err());
        assert!(image(&json!({"partitions": [{"name": "a", "mib": 1, "text": "x".repeat(2 << 20)}]}), None, &again, &|_| {}).is_err());
        assert!(image(
            &json!({"partitions": [{"name": "k", "mib": 1, "member": {"archive": a, "path": "*/kernel/boot.bin", "sha256": "00"}}]}),
            None,
            &again,
            &|_| {}
        )
        .is_err());
        assert!(image(&json!({"partitions": [{"name": "a", "mib": 1, "txt": "x"}]}), None, &again, &|_| {}).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
