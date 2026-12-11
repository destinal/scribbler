//! A maker's whole disk image that its U-Boot starts by `extlinux/extlinux.conf` on the image's
//! FAT partition - Armbian's way, and so Makerbase's MKS Pi images (the QIDI Plus 4's eMMC).
//!
//! The image is used as published: copied, given the size of the board's eMMC module, and nothing
//! in it is unpacked or built. The board's boot chain (boot ROM, DDR blob, BL31, U-Boot) is not
//! run: the emulator starts the kernel itself (boards.json "kernel"). What U-Boot does on the
//! board, the launcher does at each start (`boot_files`): it reads extlinux.conf's first entry and
//! takes the kernel, the RAM disk and the device tree it names out of the FAT partition into the
//! printer's directory, with the command line. A kernel the printer's own system replaced (an
//! update, `apt`) is therefore the one the next start runs, as on the board.

use crate::fat;
use anyhow::{anyhow, bail, Context, Result};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

/// The image kind of boards.json.
pub const KIND: &str = "extlinux-disk";

/// The files in the printer's directory (boards.json "kernel" names the first three).
pub const KERNEL: &str = "kernel.img";
pub const INITRD: &str = "initrd.img";
pub const DTB: &str = "board.dtb";
pub const APPEND: &str = "append.txt";

/// The size given to the image's copy: a 32 GB eMMC module (the Plus 4's), as a power of two.
pub const MODULE_BYTES: u64 = 32 << 30;

/// One entry of an extlinux.conf: the paths on the boot partition, and the command line.
#[derive(Debug, PartialEq, Default)]
pub struct Entry {
    pub kernel: String,
    pub initrd: Option<String>,
    pub fdt: Option<String>,
    pub append: String,
}

/// The entry U-Boot starts: the one `default` names, else the first `label`.
pub fn parse(text: &str) -> Option<Entry> {
    let mut entries: Vec<(String, Entry)> = Vec::new();
    let mut default = None;
    for line in text.lines() {
        let line = line.trim();
        let (key, value) = match line.split_once(char::is_whitespace) {
            Some((k, v)) => (k.to_ascii_lowercase(), v.trim()),
            None => continue,
        };
        match key.as_str() {
            "default" => default = Some(value.to_string()),
            "label" => entries.push((value.to_string(), Entry::default())),
            _ => {}
        }
        let Some((_, e)) = entries.last_mut() else { continue };
        match key.as_str() {
            "kernel" | "linux" => e.kernel = value.to_string(),
            "initrd" => e.initrd = Some(value.to_string()),
            "fdt" | "devicetree" => e.fdt = Some(value.to_string()),
            "append" => e.append = value.to_string(),
            _ => {}
        }
    }
    let at = default.and_then(|d| entries.iter().position(|(l, _)| *l == d)).unwrap_or(0);
    entries.into_iter().nth(at).map(|(_, e)| e).filter(|e| !e.kernel.is_empty())
}

/// Whether a file is such an image: an MBR disk whose FAT partition has extlinux/extlinux.conf.
pub fn is_image(image: &Path) -> bool {
    read_conf(image).is_ok()
}

fn find<'a>(items: &'a [fat::Item], path: &str) -> Option<&'a fat::Item> {
    let want: Vec<String> = path.split('/').filter(|p| !p.is_empty()).map(str::to_ascii_lowercase).collect();
    items.iter().find(|i| !i.dir && i.path.len() == want.len() && i.path.iter().zip(&want).all(|(a, b)| a.to_ascii_lowercase() == *b))
}

/// The boot partition, read: FAT32 by `fat` (which reads nothing else), FAT16 here (Armbian's 256 MiB /boot is FAT16).
/// (Also the Raspberry Pi's FAT32 boot partition: `rpiboot`.)
pub(crate) enum Boot {
    Fat32(fat::Volume, Vec<fat::Item>),
    Fat16(Fat16),
}

impl Boot {
    pub(crate) fn open(image: &Path) -> Result<Boot> {
        if let Some(v) = Fat16::open(image)? {
            return Ok(Boot::Fat16(v));
        }
        let mut vol = fat::Volume::open(image)?;
        let checked = vol.check();
        if let Some(p) = checked.problems.first() {
            bail!("the image's boot partition is damaged: {p}");
        }
        Ok(Boot::Fat32(vol, checked.items))
    }

    pub(crate) fn read_file(&mut self, path: &str) -> Result<Vec<u8>> {
        let none = || anyhow!("the image's boot partition has no {path}");
        match self {
            Boot::Fat32(vol, items) => {
                let item = find(items, path).ok_or_else(none)?;
                let mut out = Vec::with_capacity(item.size as usize);
                vol.read(item, &mut out)?;
                Ok(out)
            }
            Boot::Fat16(v) => v.read_file(path)?.ok_or_else(none),
        }
    }
}

/// A FAT16 volume, read only: what is needed to follow a path and read a file.
pub(crate) struct Fat16 {
    f: File,
    /// byte offsets in the image: the root directory, the first data cluster (number 2)
    root: u64,
    data: u64,
    root_bytes: u64,
    cluster_bytes: u64,
    fat: Vec<u16>,
}

struct Entry16 {
    name: String,
    dir: bool,
    first: u16,
    size: u32,
}

impl Fat16 {
    /// The image's first FAT partition if it is a FAT16 volume; None: it is not (FAT32, or no FAT at all).
    fn open(image: &Path) -> Result<Option<Fat16>> {
        let mut f = File::open(image).with_context(|| format!("{}", image.display()))?;
        let mut s = [0u8; 512];
        f.read_exact(&mut s).map_err(|_| anyhow!("too short for a disk"))?;
        if s[510] != 0x55 || s[511] != 0xAA {
            return Ok(None);
        }
        let Some(start) = (0..4)
            .map(|i| &s[446 + 16 * i..462 + 16 * i])
            .find(|p| matches!(p[4], 0x04 | 0x06 | 0x0E))
            .map(|p| u32::from_le_bytes(p[8..12].try_into().unwrap()) as u64 * 512)
        else {
            return Ok(None);
        };
        f.seek(SeekFrom::Start(start))?;
        f.read_exact(&mut s)?;
        let u16at = |o: usize| u16::from_le_bytes([s[o], s[o + 1]]) as u64;
        let (bps, spc, reserved, fats, root_entries, fat_sectors) =
            (u16at(11), s[13] as u64, u16at(14), s[16] as u64, u16at(17), u16at(22));
        let sectors = if u16at(19) != 0 { u16at(19) } else { u32::from_le_bytes(s[32..36].try_into().unwrap()) as u64 };
        if s[510] != 0x55 || bps != 512 || !spc.is_power_of_two() || fats == 0 || root_entries == 0 || fat_sectors == 0 {
            return Ok(None);
        }
        let root = start + (reserved + fats * fat_sectors) * bps;
        let root_bytes = root_entries * 32;
        let data = root + root_bytes.div_ceil(bps) * bps;
        let clusters = (sectors * bps).saturating_sub(data - start) / (spc * bps);
        if !(4085..65525).contains(&clusters) {
            return Ok(None); // FAT12 or FAT32 by the count of clusters, which is what decides
        }
        let mut raw = vec![0u8; (fat_sectors * bps) as usize];
        f.seek(SeekFrom::Start(start + reserved * bps))?;
        f.read_exact(&mut raw)?;
        let fat = raw.chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect();
        Ok(Some(Fat16 { f, root, data, root_bytes, cluster_bytes: spc * bps, fat }))
    }

    /// The bytes of a cluster chain, at most `limit` of them.
    fn chain(&mut self, first: u16, limit: u64) -> Result<Vec<u8>> {
        let mut out = Vec::new();
        let mut at = first as usize;
        let mut steps = 0;
        while (2..0xFFF0).contains(&at) && (out.len() as u64) < limit {
            let mut buf = vec![0u8; self.cluster_bytes as usize];
            self.f.seek(SeekFrom::Start(self.data + (at as u64 - 2) * self.cluster_bytes))?;
            self.f.read_exact(&mut buf)?;
            out.extend(buf);
            at = *self.fat.get(at).ok_or_else(|| anyhow!("a cluster chain leaves the volume"))? as usize;
            steps += 1;
            if steps > self.fat.len() {
                bail!("a cluster chain goes round in a circle");
            }
        }
        out.truncate(limit as usize);
        Ok(out)
    }

    /// A directory's entries, long names where it has them. `first` None: the root.
    fn list(&mut self, first: Option<u16>) -> Result<Vec<Entry16>> {
        let raw = match first {
            None => {
                let mut b = vec![0u8; self.root_bytes as usize];
                self.f.seek(SeekFrom::Start(self.root))?;
                self.f.read_exact(&mut b)?;
                b
            }
            Some(c) => self.chain(c, 4 << 20)?,
        };
        let mut out = Vec::new();
        let mut long: Vec<(u8, Vec<u16>)> = Vec::new();
        for e in raw.chunks_exact(32) {
            if e[0] == 0 {
                break;
            }
            if e[0] == 0xE5 {
                long.clear();
                continue;
            }
            if e[11] == 0x0F {
                let units = [1usize, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30].map(|o| u16::from_le_bytes([e[o], e[o + 1]]));
                long.push((e[0] & 0x1F, units.to_vec()));
                continue;
            }
            let pieces = std::mem::take(&mut long);
            if e[11] & 0x08 != 0 {
                continue; // the volume's label
            }
            let name = if pieces.is_empty() {
                let part = |b: &[u8], lower: bool| {
                    let t = String::from_utf8_lossy(b).trim_end().to_string();
                    if lower {
                        t.to_ascii_lowercase()
                    } else {
                        t
                    }
                };
                let (base, ext) = (part(&e[0..8], e[12] & 0x08 != 0), part(&e[8..11], e[12] & 0x10 != 0));
                if ext.is_empty() {
                    base
                } else {
                    format!("{base}.{ext}")
                }
            } else {
                let mut sorted = pieces;
                sorted.sort_by_key(|(n, _)| *n);
                let units: Vec<u16> = sorted.into_iter().flat_map(|(_, u)| u).take_while(|u| *u != 0 && *u != 0xFFFF).collect();
                String::from_utf16_lossy(&units)
            };
            out.push(Entry16 {
                name,
                dir: e[11] & 0x10 != 0,
                first: u16::from_le_bytes([e[26], e[27]]),
                size: u32::from_le_bytes(e[28..32].try_into().unwrap()),
            });
        }
        Ok(out)
    }

    /// A file by its path from the root (names compared without regard to case); None: not there.
    fn read_file(&mut self, path: &str) -> Result<Option<Vec<u8>>> {
        let names: Vec<&str> = path.split('/').filter(|p| !p.is_empty()).collect();
        let mut dir = None;
        for (i, name) in names.iter().enumerate() {
            let Some(e) = self.list(dir)?.into_iter().find(|e| e.name.eq_ignore_ascii_case(name)) else {
                return Ok(None);
            };
            if i + 1 == names.len() {
                return if e.dir { Ok(None) } else { self.chain(e.first, e.size as u64).map(Some) };
            }
            if !e.dir {
                return Ok(None);
            }
            dir = Some(e.first);
        }
        Ok(None)
    }
}

fn read_conf(image: &Path) -> Result<(Boot, Entry)> {
    let mut boot = Boot::open(image)?;
    let text = boot.read_file("extlinux/extlinux.conf")?;
    let entry = parse(&String::from_utf8_lossy(&text)).ok_or_else(|| anyhow!("the image's extlinux.conf names no kernel"))?;
    Ok((boot, entry))
}

/// A RAM disk as QEMU loads it: U-Boot's own wrapping ("uInitrd": a 64-byte header, magic 27 05 19 56) taken off.
fn unwrapped(data: Vec<u8>) -> Vec<u8> {
    if data.len() > 64 && data[..4] == [0x27, 0x05, 0x19, 0x56] {
        data[64..].to_vec()
    } else {
        data
    }
}

pub(crate) fn write_if_changed(path: &Path, data: &[u8]) -> Result<()> {
    if std::fs::read(path).is_ok_and(|old| old == data) {
        return Ok(());
    }
    std::fs::write(path, data).with_context(|| format!("writing {}", path.display()))
}

/// U-Boot's part, before a start: the kernel, RAM disk and device tree of the image's
/// extlinux.conf into the printer's directory, and the command line beside them.
///
/// `absent`: nodes of the device tree for parts of the board the emulator does not model, which
/// the kernel is told are not there - their "compatible" taken out, so that no driver takes them
/// (boards.json "kernel" "absent"). Only the copy in the printer's directory, which the kernel is
/// given, is changed; the image's own file stays as it is. The Plus 4: its display (VOP, HDMI) is
/// not modelled, and Linux 5.16's rockchip-drm, whose bind then fails, keeps a freed device that
/// crashes the kernel at every reboot and power-off (rockchip_drm_platform_shutdown); a real board
/// binds its display and does not crash.
pub fn boot_files(image: &Path, dir: &Path, absent: &[&str]) -> Result<()> {
    let (mut boot, entry) = read_conf(image).with_context(|| format!("{}", image.display()))?;
    write_if_changed(&dir.join(KERNEL), &boot.read_file(&entry.kernel)?)?;
    let fdt = entry.fdt.as_deref().ok_or_else(|| anyhow!("the image's extlinux.conf names no device tree (fdt)"))?;
    let mut tree = boot.read_file(fdt)?;
    for node in absent {
        // (a tree without the node: nothing to tell)
        crate::fdt::take_out_properties(&mut tree, node, &["compatible"]);
    }
    write_if_changed(&dir.join(DTB), &tree)?;
    match &entry.initrd {
        Some(initrd) => write_if_changed(&dir.join(INITRD), &unwrapped(boot.read_file(initrd)?))?,
        None => {
            let _ = std::fs::remove_file(dir.join(INITRD));
        }
    }
    write_if_changed(&dir.join(APPEND), entry.append.as_bytes())
}

/// The kernel's command line `boot_files` left in the printer's directory.
pub fn append(dir: &Path) -> String {
    std::fs::read_to_string(dir.join(APPEND)).map(|s| s.trim().to_string()).unwrap_or_default()
}

/// Gives the image's copy the size of the board's eMMC module, if it is smaller (the image's own
/// first start grows its file system into the rest, as on a new module).
pub fn fit_module(image: &Path) -> Result<()> {
    if let Err(e) = read_conf(image) {
        bail!("{} is not a disk image that starts by extlinux/extlinux.conf on a FAT partition: {e}", image.display());
    }
    let f = std::fs::OpenOptions::new().write(true).open(image)?;
    if f.metadata()?.len() < MODULE_BYTES {
        f.set_len(MODULE_BYTES)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_entry_u_boot_starts() {
        // (the QIDI Plus 4's own file, its UUID shortened)
        let plus4 = "label Armbian\n  kernel /Image\n  initrd /uInitrd\n  fdt /dtb/rockchip/rk3328-roc-cc.dtb\n  append root=UUID=5dca rw net.ifnames=0\n";
        assert_eq!(
            parse(plus4),
            Some(Entry {
                kernel: "/Image".into(),
                initrd: Some("/uInitrd".into()),
                fdt: Some("/dtb/rockchip/rk3328-roc-cc.dtb".into()),
                append: "root=UUID=5dca rw net.ifnames=0".into()
            })
        );
        let two = "default second\nlabel first\n linux /a\nlabel second\n linux /b\n append x\n";
        assert_eq!(parse(two).map(|e| (e.kernel, e.append)), Some(("/b".into(), "x".into())));
        assert_eq!(parse("label empty\n"), None);
        assert_eq!(parse(""), None);
    }

    #[test]
    fn u_boots_wrapping_comes_off_a_ram_disk() {
        let mut wrapped = vec![0x27, 0x05, 0x19, 0x56];
        wrapped.extend(std::iter::repeat_n(0u8, 60));
        wrapped.extend(b"\x1f\x8bRAMDISK");
        assert_eq!(unwrapped(wrapped), b"\x1f\x8bRAMDISK");
        assert_eq!(unwrapped(b"\x1f\x8bplain".to_vec()), b"\x1f\x8bplain");
    }

    #[test]
    fn boot_files_of_an_image() {
        let dir = std::env::temp_dir().join(format!("scribbler-extlinux-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let boot = dir.join("boot");
        std::fs::create_dir_all(boot.join("extlinux")).unwrap();
        std::fs::create_dir_all(boot.join("dtb")).unwrap();
        std::fs::write(
            boot.join("extlinux/extlinux.conf"),
            "label a\n kernel /Image\n initrd /uInitrd\n fdt /dtb/b.dtb\n append root=x rw\n",
        )
        .unwrap();
        std::fs::write(boot.join("Image"), b"KERNEL").unwrap();
        let mut rd = vec![0x27, 0x05, 0x19, 0x56];
        rd.extend([0u8; 60]);
        rd.extend(b"RD");
        std::fs::write(boot.join("uInitrd"), rd).unwrap();
        let tree = crate::fdt::tests::tree();
        std::fs::write(boot.join("dtb/b.dtb"), &tree).unwrap();
        let image = dir.join("disk.img");
        fat::build(Some(&boot), &image, 64 << 20, "BOOT").unwrap();
        assert!(is_image(&image));
        let disk = std::fs::read(&image).unwrap();
        // a part not modelled: its node's "compatible" out of the copy the kernel gets, and only that; a node not in the tree ignored
        boot_files(&image, &dir, &["/soc@3000000/other", "/display-subsystem"]).unwrap();
        assert_eq!(std::fs::read(dir.join(KERNEL)).unwrap(), b"KERNEL");
        assert_eq!(std::fs::read(dir.join(INITRD)).unwrap(), b"RD");
        let mut cut = tree.clone();
        assert!(crate::fdt::take_out_properties(&mut cut, "/soc@3000000/other", &["compatible"]));
        assert_ne!(cut, tree);
        assert_eq!(std::fs::read(dir.join(DTB)).unwrap(), cut);
        assert_eq!(std::fs::read(&image).unwrap(), disk, "the image itself is never changed");
        // none told absent: the image's tree as it is
        boot_files(&image, &dir, &[]).unwrap();
        assert_eq!(std::fs::read(dir.join(DTB)).unwrap(), tree);
        assert_eq!(append(&dir), "root=x rw");
        assert!(!is_image(&dir.join(KERNEL)));
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// A FAT16 volume made by hand: 512-byte clusters, a root file under a short name with lower-case flags ("image"),
    /// a directory "extlinux" with "extlinux.conf" under a long name.
    #[test]
    fn a_fat16_boot_partition() {
        let dir = std::env::temp_dir().join(format!("scribbler-extlinux16-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let (start, reserved, fat_sectors, root_entries, clusters) = (2048u64, 1u64, 20u64, 16u64, 5000u64);
        let data_at = start + reserved + fat_sectors + 1;
        let mut img = vec![0u8; ((data_at + clusters) * 512) as usize];
        img[446 + 4] = 0x0E;
        img[446 + 8..446 + 12].copy_from_slice(&(start as u32).to_le_bytes());
        img[446 + 12..446 + 16].copy_from_slice(&((reserved + fat_sectors + 1 + clusters) as u32).to_le_bytes());
        img[510] = 0x55;
        img[511] = 0xAA;
        let b = (start * 512) as usize;
        img[b] = 0xEB;
        img[b + 11..b + 13].copy_from_slice(&512u16.to_le_bytes());
        img[b + 13] = 1;
        img[b + 14..b + 16].copy_from_slice(&(reserved as u16).to_le_bytes());
        img[b + 16] = 1;
        img[b + 17..b + 19].copy_from_slice(&(root_entries as u16).to_le_bytes());
        img[b + 19..b + 21].copy_from_slice(&((reserved + fat_sectors + 1 + clusters) as u16).to_le_bytes());
        img[b + 22..b + 24].copy_from_slice(&(fat_sectors as u16).to_le_bytes());
        img[b + 510] = 0x55;
        img[b + 511] = 0xAA;
        let fat = ((start + reserved) * 512) as usize;
        let mut set = |cluster: usize, next: u16| img[fat + 2 * cluster..fat + 2 * cluster + 2].copy_from_slice(&next.to_le_bytes());
        // cluster 2, 3: "image" (600 bytes); 4: the directory; 5: extlinux.conf; 6: b.dtb
        for (c, next) in [(2, 3u16), (3, 0xFFFF), (4, 0xFFFF), (5, 0xFFFF), (6, 0xFFFF)] {
            set(c, next);
        }
        let short = |name: &[u8; 11], attr: u8, case: u8, first: u16, size: u32| {
            let mut e = [0u8; 32];
            e[..11].copy_from_slice(name);
            e[11] = attr;
            e[12] = case;
            e[26..28].copy_from_slice(&first.to_le_bytes());
            e[28..32].copy_from_slice(&size.to_le_bytes());
            e
        };
        let long = |name: &str| {
            let mut e = [0xFFu8; 32];
            e[0] = 0x41;
            e[11] = 0x0F;
            e[12] = 0;
            e[13] = 0;
            e[26] = 0;
            e[27] = 0;
            let mut units: Vec<u16> = name.encode_utf16().collect();
            units.push(0);
            for (o, u) in [1usize, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30].iter().zip(units) {
                e[*o..*o + 2].copy_from_slice(&u.to_le_bytes());
            }
            e
        };
        let root = ((start + reserved + fat_sectors) * 512) as usize;
        img[root..root + 32].copy_from_slice(&short(b"BOOT       ", 0x08, 0, 0, 0));
        img[root + 32..root + 64].copy_from_slice(&short(b"IMAGE      ", 0x20, 0x08, 2, 600));
        img[root + 64..root + 96].copy_from_slice(&short(b"EXTLINUX   ", 0x10, 0, 4, 0));
        img[root + 96..root + 128].copy_from_slice(&short(b"B       DTB", 0x20, 0x18, 6, 3));
        let cluster = |n: u64| ((data_at + n - 2) * 512) as usize;
        let kernel: Vec<u8> = (0..600u32).map(|i| (i % 251) as u8).collect();
        img[cluster(2)..cluster(2) + 600].copy_from_slice(&kernel);
        img[cluster(4)..cluster(4) + 32].copy_from_slice(&long("extlinux.conf"));
        img[cluster(4) + 32..cluster(4) + 64].copy_from_slice(&short(b"EXTLIN~1CON", 0x20, 0, 5, 46));
        let conf = b"label a\n kernel /Image\n fdt /b.dtb\n append q\n\n";
        assert_eq!(conf.len(), 46);
        img[cluster(5)..cluster(5) + 46].copy_from_slice(conf);
        img[cluster(6)..cluster(6) + 3].copy_from_slice(b"DTB");
        let image = dir.join("disk.img");
        std::fs::write(&image, img).unwrap();
        boot_files(&image, &dir, &["/display-subsystem"]).unwrap();
        assert_eq!(std::fs::read(dir.join(KERNEL)).unwrap(), kernel);
        assert_eq!(std::fs::read(dir.join(DTB)).unwrap(), b"DTB");
        assert!(!dir.join(INITRD).exists());
        assert_eq!(append(&dir), "q");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
