//! The dictionary a simulated chip (`simchips`) speaks by. Found in a firmware file as the chip's
//! emulator finds it (qemu/hw/arm/klipper_sim_board.c.inc: sim_find_dictionary, an Intel HEX file
//! as its image, a UF2 file as the flash it writes), so that what is said here up front is what
//! the start would find.
//!
//! A chip may be simulated with the dictionary of a firmware file the user chooses (`dict=FILE`)
//! in place of its own flash's: the file is checked up front - a Klipper dictionary the simulated
//! chip can speak by, for this chip's family (and, on the Creator 5 and the K3, for the board the
//! chip model is of) - and a copy is kept in the printer's folder (`chip-dict/NAME/`), which the
//! chip's emulator is given as `sim=`. The printer's disk and the chip's flash are not touched;
//! setting the chip emulated (or simulated without `dict=`) takes the choice and the copy away.
use serde_json::Value;
use std::borrow::Cow;
use std::path::{Path, PathBuf};

/// The printer's folder for the chosen files, one folder per chip.
pub const DIR: &str = "chip-dict";
/// A chip's program, not a whole update package: what is larger is not looked through.
const MAX_FILE: u64 = 64 << 20;
/// The emulator unpacks a dictionary into this much and no more (sim_find_dictionary's `cap`).
const MAX_TEXT: usize = 256 * 1024;

/// A dictionary found: its JSON, and where its compressed stream begins in the image.
#[derive(Debug, Clone)]
pub struct Found {
    pub dict: Value,
    pub at: usize,
}

/// An Intel HEX file's image as the emulator makes it (klipper_sim_c5_board.c.inc sim_c5_hex):
/// from the lowest address on, gaps 0xff. None: not one.
fn hex_image(raw: &[u8]) -> Option<Vec<u8>> {
    let digit = |c: u8| (c as char).to_digit(16).map(|d| d as u8);
    let records = || {
        raw.split(|&b| b == b'\n').filter_map(move |line| {
            let line = line.strip_prefix(b"\r").unwrap_or(line);
            let start = line.iter().position(|&b| b != b' ' && b != b'\r')?;
            let line = line[start..].strip_prefix(b":")?;
            let mut rec = Vec::new();
            for pair in line.chunks(2).take(300) {
                match (pair.first().copied().and_then(digit), pair.get(1).copied().and_then(digit)) {
                    (Some(h), Some(l)) => rec.push(h << 4 | l),
                    _ => break,
                }
            }
            (rec.len() >= 5 && rec.len() >= 5 + rec[0] as usize).then_some(rec)
        })
    };
    let mut lowest = u32::MAX;
    let mut base = 0u32;
    for rec in records() {
        match rec[3] {
            4 => base = u32::from(rec[4]) << 24 | u32::from(rec[5]) << 16,
            2 => base = (u32::from(rec[4]) << 8 | u32::from(rec[5])) << 4,
            0 => lowest = lowest.min(base.wrapping_add(u32::from(rec[1]) << 8 | u32::from(rec[2]))),
            _ => {}
        }
    }
    if lowest == u32::MAX {
        return None;
    }
    let mut img: Vec<u8> = Vec::new();
    base = 0;
    for rec in records() {
        match rec[3] {
            4 => base = u32::from(rec[4]) << 24 | u32::from(rec[5]) << 16,
            2 => base = (u32::from(rec[4]) << 8 | u32::from(rec[5])) << 4,
            0 => {
                let at = base.wrapping_add(u32::from(rec[1]) << 8 | u32::from(rec[2])).wrapping_sub(lowest) as usize;
                let n = rec[0] as usize;
                if at + n > 16 << 20 {
                    continue; // (not one chip's flash)
                }
                if img.len() < at + n {
                    img.resize(at + n, 0xff);
                }
                img[at..at + n].copy_from_slice(&rec[4..4 + n]);
            }
            _ => {}
        }
    }
    (!img.is_empty()).then_some(img)
}

/// A UF2 file (an RP2040's) as the flash it writes (klipper_sim_board.c.inc sim_uf2_image). None: not one.
fn uf2_image(raw: &[u8]) -> Option<Vec<u8>> {
    let le = |b: &[u8], at: usize| u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]);
    let block =
        |b: &[u8]| le(b, 0) == 0x0a32_4655 && le(b, 4) == 0x9e5d_5157 && le(b, 508) == 0x0ab1_6f30 && le(b, 16) <= 476 && le(b, 8) & 1 == 0;
    if raw.len() < 512 || !raw.len().is_multiple_of(512) || !block(&raw[..512]) {
        return None;
    }
    let (mut lo, mut hi) = (u32::MAX, 0u32);
    for b in raw.chunks_exact(512).filter(|b| block(b)) {
        lo = lo.min(le(b, 12));
        hi = hi.max(le(b, 12).saturating_add(le(b, 16)));
    }
    if lo >= hi || hi - lo > 16 << 20 {
        return None;
    }
    let mut img = vec![0xffu8; (hi - lo) as usize];
    for b in raw.chunks_exact(512).filter(|b| block(b)) {
        let (at, n) = ((le(b, 12) - lo) as usize, le(b, 16) as usize);
        img[at..at + n].copy_from_slice(&b[32..32 + n]);
    }
    Some(img)
}

/// The bytes the emulator looks through: a .hex file's image, a .uf2 file's flash, else the file.
pub fn image(raw: &[u8]) -> Cow<'_, [u8]> {
    if raw.first() == Some(&b':') {
        if let Some(img) = hex_image(raw) {
            return Cow::Owned(img);
        }
    }
    uf2_image(raw).map(Cow::Owned).unwrap_or(Cow::Borrowed(raw))
}

/// The first Klipper dictionary in the image, as the emulator finds it: a whole zlib stream that
/// unpacks to at most 256 KiB of JSON text beginning with "{" and having "commands" and "responses".
pub fn find(img: &[u8]) -> Option<Found> {
    let mut out = vec![0u8; MAX_TEXT];
    for i in 0..img.len().saturating_sub(2) {
        if img[i] != 0x78 || (u16::from(img[i]) << 8 | u16::from(img[i + 1])) % 31 != 0 {
            continue;
        }
        let mut z = flate2::Decompress::new(true);
        let end = matches!(z.decompress(&img[i..], &mut out, flate2::FlushDecompress::Finish), Ok(flate2::Status::StreamEnd));
        let n = z.total_out() as usize;
        if !end || n <= 64 || out[0] != b'{' {
            continue;
        }
        let text = &out[..n];
        let has = |w: &[u8]| text.windows(w.len()).any(|x| x == w);
        if !has(b"\"commands\"") || !has(b"\"responses\"") {
            continue;
        }
        // (the emulator reads what JSON it needs; text that is not JSON at all is no dictionary here)
        if let Ok(dict) = serde_json::from_slice::<Value>(text) {
            return Some(Found { dict, at: i });
        }
    }
    None
}

/// The file's dictionary (None: it has none); Err: it cannot be read, or is too large to be one chip's program.
pub fn in_file(path: &Path) -> Result<Option<Found>, String> {
    let meta = std::fs::metadata(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if !meta.is_file() {
        return Err(format!("{}: not a file", path.display()));
    }
    if meta.len() > MAX_FILE {
        return Err(format!(
            "{}: {} MB is more than one chip's program (a whole update package?): choose the chip's own file from it",
            path.display(),
            meta.len() >> 20
        ));
    }
    let raw = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    Ok(find(&image(&raw)))
}

/// The dictionary's MCU ("gd32f303xe"), as its "config" says it.
pub fn mcu(d: &Value) -> &str {
    d["config"]["MCU"].as_str().unwrap_or("")
}

pub fn version(d: &Value) -> &str {
    d["version"].as_str().unwrap_or("")
}

/// A command (or response) of the dictionary by its name, with its format.
fn named<'a>(d: &'a Value, list: &str, name: &str) -> Option<&'a str> {
    d[list].as_object()?.keys().map(String::as_str).find(|f| f.split_whitespace().next() == Some(name))
}

/// Which of the Creator 5's boards a dictionary is, as the simulated chip tells it
/// (klipper_sim_c5.c.inc ks_c5_constant, ks_c5_init): by Kalico's build constants, or an N32G430
/// with the eddy detector's commands. The heaterBoard's needs nothing of that model: None.
#[derive(Debug, Clone, Copy, PartialEq)]
enum C5 {
    Mainboard,
    Eboard,
    Levelboard,
    Heaterboard,
}

impl C5 {
    fn name(self) -> &'static str {
        match self {
            C5::Mainboard => "mainboard (mainBoardGD)",
            C5::Eboard => "eBoard",
            C5::Levelboard => "levelBoard",
            C5::Heaterboard => "heaterBoard",
        }
    }
}

fn c5_kind(d: &Value) -> Option<C5> {
    if !d["config"]["C5_MAINBOARD_STEP_BOTH_EDGE"].is_null() {
        Some(C5::Mainboard)
    } else if !d["config"]["C5_EBOARD_TMC_UART"].is_null() {
        Some(C5::Eboard)
    } else if mcu(d).starts_with("n32g430") && named(d, "commands", "get_basic_param").is_some() {
        Some(C5::Levelboard)
    } else {
        None
    }
}

/// Which of the Creator 5's boards a chip of the description is (its chip program's name, as
/// FlashForge's packages name them; the mainboard's chip also says "board": "creator5").
fn c5_board(chip: &Value) -> Option<C5> {
    let file = chip["firmware"].as_str().unwrap_or("");
    let stem = file.rsplit_once('.').map(|(s, _)| s).unwrap_or(file);
    match stem {
        "mainBoardGD" => Some(C5::Mainboard),
        "eBoard" => Some(C5::Eboard),
        "heaterBoard" => Some(C5::Heaterboard),
        "levelBoard" => Some(C5::Levelboard),
        _ if chip["board"] == "creator5" => Some(C5::Mainboard),
        _ => None,
    }
}

/// FlashForge's own firmware for the Creator 5's boards reports itself in a response of its own
/// ("... close=%hu Close_num=%hu ..."), which Kalico's builds do not have.
fn flashforge_stock(d: &Value) -> bool {
    d["responses"].as_object().is_some_and(|r| r.keys().any(|f| f.contains(" Close_num=")))
}

/// Whether the dictionary's MCU is one of the family's (the parts library's chip file, "klipper_mcu").
pub fn mcu_of_family(family: &str, mcu: &str) -> bool {
    let mcu = mcu.to_ascii_lowercase();
    crate::hw::library::chip(family).and_then(|c| c["klipper_mcu"].as_array()).into_iter().flatten().filter_map(Value::as_str).any(|p| {
        match p.strip_suffix('*') {
            Some(prefix) => mcu.starts_with(&prefix.to_ascii_lowercase()),
            None => mcu == p.to_ascii_lowercase(),
        }
    })
}

/// Whether a simulated chip can speak by dictionary `d` as chip `chip` (an entry of the
/// description's "mcus"); `own`: the dictionary of the chip's own program, where it has one.
/// Why not, in words that name `shown` (the file's name).
pub fn check(chip: &Value, own: Option<&Value>, d: &Value, shown: &str) -> Result<(), String> {
    let name = chip["name"].as_str().unwrap_or("?");
    let family = chip["family"].as_str().unwrap_or("");
    let m = mcu(d);
    // what the simulated chip needs of any dictionary (klipper_sim.c.inc ksim_new_with)
    if d["config"]["CLOCK_FREQ"].as_f64().unwrap_or(0.0) <= 0.0 || named(d, "responses", "identify_response").is_none() {
        return Err(format!("the dictionary in {shown} is not one a simulated chip can speak by (no CLOCK_FREQ, or no identify_response)"));
    }
    if let Some(want) = c5_board(chip) {
        // the Creator 5's chips: the simulated chip has a model of OpenCreator's (Kalico's) builds for them
        if flashforge_stock(d) {
            let missing = match want {
                C5::Mainboard => "the mainboard's steps would not move the axes",
                C5::Eboard => "the eBoard's eddy probe would not be there",
                C5::Levelboard => "the levelBoard's eddy detectors (the bed's end stops) would not be there",
                C5::Heaterboard => "its commands of its own (an angle sensor on SPI, software I2C) have no model",
            };
            return Err(format!("{shown} is FlashForge's own firmware for the Creator 5 (its dictionary names the chip {m}): the simulated chip has a model of \
                                OpenCreator's (Kalico's) Creator 5 builds only - with FlashForge's own, {missing}. Keep chip \"{name}\" emulated, or choose an \
                                OpenCreator build"));
        }
        let got = c5_kind(d);
        let fits = match want {
            C5::Heaterboard => got.is_none() && mcu_of_family(family, m),
            w => got == Some(w),
        };
        if !fits {
            let is = match got {
                Some(k) => format!("an OpenCreator (Kalico) build for the Creator 5's {}", k.name()),
                None => format!("no Creator 5 build the simulated chip knows (its MCU: {})", if m.is_empty() { "not said" } else { m }),
            };
            return Err(format!("chip \"{name}\" is the Creator 5's {}, and the dictionary in {shown} is {is}", want.name()));
        }
        return Ok(());
    }
    if crate::simchips::k3_mainboard(chip) {
        // the K3's mainboard chip: klipper_sim_k3.c.inc models Creality's firmware for it, told by its dictionary
        let k3 = named(d, "commands", "arm_imu_home_motion").is_some()
            && named(d, "commands", "config_mclib").is_some_and(|f| f.split_whitespace().count() == 10)
            && m.starts_with("gd32h737");
        if !k3 {
            return Err(format!("chip \"{name}\" is the K3's mainboard chip, whose simulated model is of Creality's K3 firmware, and the dictionary in {shown} is not \
                                (its MCU: {m}; Creality's has arm_imu_home_motion and its own config_mclib)"));
        }
        return Ok(());
    }
    let own_mcu = own.map(mcu).filter(|o| !o.is_empty());
    if mcu_of_family(family, m) || own_mcu.is_some_and(|o| o.eq_ignore_ascii_case(m)) {
        return Ok(());
    }
    Err(format!(
        "the dictionary in {shown} is for {}, and chip \"{name}\" is {} ({}): a dictionary for the same chip family, please",
        if m.is_empty() { "a chip it does not name".to_string() } else { format!("a {m}") },
        crate::hw::library::chip(family)
            .and_then(|c| c["name"].as_str())
            .map(|n| format!("a {n}"))
            .unwrap_or_else(|| format!("a {family}")),
        own_mcu
            .map(|o| format!("its own program's dictionary says {o}"))
            .unwrap_or_else(|| "its own program has no dictionary to compare with".to_string())
    ))
}

/// The chosen file's copy as the printer's folder has it ("chip-dict/mcu/mainBoardGD.hex"): the
/// file. Only a path inside the folder is taken.
pub fn file_of(dir: &Path, rel: &str) -> Option<PathBuf> {
    let parts: Vec<&str> = rel.split('/').collect();
    if parts.first() != Some(&DIR) || parts.iter().any(|p| p.is_empty() || *p == "." || *p == ".." || p.contains(['\\', ':'])) {
        return None;
    }
    Some(parts.iter().fold(dir.to_path_buf(), |p, c| p.join(c)))
}

/// The name the choice is shown by: the chosen file's own.
pub fn shown(rel: &str) -> &str {
    rel.rsplit('/').next().unwrap_or(rel)
}

/// "simulated with the dictionary from FILE" - what the window and `status` say of such a chip.
pub fn said(rel: &str) -> String {
    format!("simulated with the dictionary from {}", shown(rel))
}

/// `dict=FILE` for chip `chip` of the printer in `dir`: the file checked and a copy put in the
/// printer's folder (what was there for the chip before goes). The copy's path in the folder.
pub fn take(dir: &Path, chip: &Value, file: &Path) -> Result<String, String> {
    let name = chip["name"].as_str().filter(|n| crate::hw::netlist::is_id(n)).ok_or("the chip has no name")?;
    // (the copy's name: the file's own, with what a path on another system would read as a folder or a drive left out)
    let shown = file
        .file_name()
        .map(|f| f.to_string_lossy().replace([':', '\\', '/'], "_"))
        .filter(|f| !f.starts_with('.'))
        .ok_or_else(|| format!("{}: not a file", file.display()))?;
    let found = in_file(file)?.ok_or_else(|| {
        format!(
            "no Klipper dictionary in {shown}: a simulated chip speaks by its firmware's dictionary, and this file has none \
                                                      (a program that is not Klipper, an encrypted update package, or a program cut short)"
        )
    })?;
    let own = crate::simchips::firmware_file(dir, chip).and_then(|f| in_file(&f).ok().flatten());
    check(chip, own.as_ref().map(|o| &o.dict), &found.dict, &shown).map_err(|e| {
        if e.contains(&format!("chip \"{name}\"")) {
            e
        } else {
            format!("chip \"{name}\": {e}")
        }
    })?;
    let folder = dir.join(DIR).join(name);
    let _ = std::fs::remove_dir_all(&folder);
    std::fs::create_dir_all(&folder).map_err(|e| format!("{}: {e}", folder.display()))?;
    let to = folder.join(&shown);
    let tmp = folder.join(format!(".{shown}.new"));
    std::fs::copy(file, &tmp).and_then(|_| std::fs::rename(&tmp, &to)).map_err(|e| format!("{}: {e}", to.display()))?;
    // (commands said in a file beside it, not modelled in C: klipper_sim_stubs.c.inc - they go with it)
    let stubs = PathBuf::from(format!("{}.stubs.json", file.display()));
    if stubs.is_file() {
        let _ = std::fs::copy(&stubs, folder.join(format!("{shown}.stubs.json")));
    }
    Ok(format!("{DIR}/{name}/{shown}"))
}

/// The chosen files no chip uses any more go (`keep`: the chips that have one).
pub fn tidy(dir: &Path, keep: &[String]) {
    for e in std::fs::read_dir(dir.join(DIR)).into_iter().flatten().flatten() {
        if !keep.iter().any(|k| e.file_name() == k.as_str()) {
            let _ = std::fs::remove_dir_all(e.path());
        }
    }
    let _ = std::fs::remove_dir(dir.join(DIR)); // (only when empty)
}

/// Simulated without `dict=`: the chip speaks by its own program's dictionary, so its own
/// program must have one - said now, not at the start. A program that is not there yet (a printer
/// being made) is the start's to say.
pub fn own_check(dir: &Path, chip: &Value) -> Result<(), String> {
    let name = chip["name"].as_str().unwrap_or("?");
    let Some(file) = crate::simchips::firmware_file(dir, chip) else { return Ok(()) };
    match in_file(&file) {
        Ok(Some(_)) => Ok(()),
        Ok(None) => {
            let rel = file.strip_prefix(dir).map(|r| r.to_string_lossy().replace('\\', "/")).unwrap_or_else(|_| file.display().to_string());
            let size = std::fs::metadata(&file).map(|m| m.len()).unwrap_or(0);
            Err(format!("chip \"{name}\": its program ({rel}, {size} bytes) holds no Klipper dictionary, which a simulated chip speaks by - a program that is not \
                         Klipper, or one written only in part (a Klipper program keeps its dictionary after its code). Flash it again, keep it emulated, or \
                         simulate it with the dictionary of a firmware file you choose (dict=FILE)"))
        }
        Err(e) => Err(format!("chip \"{name}\": {e}")),
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use serde_json::json;
    use std::io::Write;

    /// A made-up dictionary (no firmware's): a few commands, a config with the MCU and clock.
    pub(crate) fn made_up(mcu: &str, extra_config: Value, extra_commands: &[&str], extra_responses: &[&str]) -> Value {
        let mut d = json!({"version": "made-up-1", "commands": {"identify offset=%u count=%c": 1, "get_uptime": 2},
                           "responses": {"identify_response offset=%u data=%.*s": 0, "uptime high=%u clock=%u": 3},
                           "config": {"MCU": mcu, "CLOCK_FREQ": 120000000}});
        for (k, v) in extra_config.as_object().into_iter().flatten() {
            d["config"][k] = v.clone();
        }
        for (i, c) in extra_commands.iter().enumerate() {
            d["commands"][*c] = json!(10 + i);
        }
        for (i, r) in extra_responses.iter().enumerate() {
            d["responses"][*r] = json!(40 + i);
        }
        d
    }

    /// The dictionary compressed as Klipper's build does (zlib, level 9) in a few bytes of junk before and after.
    pub(crate) fn program(d: &Value) -> Vec<u8> {
        let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::best());
        z.write_all(serde_json::to_string(d).unwrap().as_bytes()).unwrap();
        let mut out: Vec<u8> = (0..700u32).map(|i| (i * 37 % 251) as u8).collect();
        out.extend(z.finish().unwrap());
        out.extend((0..300u32).map(|i| (i * 11 % 241) as u8));
        out
    }

    fn as_hex(bytes: &[u8], base: u32) -> Vec<u8> {
        let line = |mut rec: Vec<u8>| {
            let sum = rec.iter().fold(0u8, |s, b| s.wrapping_add(*b));
            rec.push(0u8.wrapping_sub(sum));
            format!(":{}\r\n", rec.iter().map(|b| format!("{b:02X}")).collect::<String>())
        };
        let mut text = line(vec![2, 0, 0, 4, (base >> 24) as u8, (base >> 16) as u8]);
        for (n, chunk) in bytes.chunks(16).enumerate() {
            let at = (base & 0xffff) as usize + n * 16;
            let mut rec = vec![chunk.len() as u8, (at >> 8) as u8, at as u8, 0];
            rec.extend_from_slice(chunk);
            text.push_str(&line(rec));
        }
        text.push_str(":00000001FF\r\n");
        text.into_bytes()
    }

    fn as_uf2(bytes: &[u8], base: u32) -> Vec<u8> {
        let mut out = Vec::new();
        for (n, chunk) in bytes.chunks(256).enumerate() {
            let mut b = vec![0u8; 512];
            for (at, v) in [
                (0, 0x0a32_4655u32),
                (4, 0x9e5d_5157),
                (8, 0x2000),
                (12, base + n as u32 * 256),
                (16, chunk.len() as u32),
                (508, 0x0ab1_6f30),
            ] {
                b[at..at + 4].copy_from_slice(&v.to_le_bytes());
            }
            b[32..32 + chunk.len()].copy_from_slice(chunk);
            out.extend(b);
        }
        out
    }

    pub(crate) fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("scribbler-simdict-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn found_as_the_emulator_finds_it() {
        let d = made_up("gd32f303xe", json!({}), &[], &[]);
        let bin = program(&d);
        let f = find(&image(&bin)).unwrap();
        assert_eq!((f.at, mcu(&f.dict)), (700, "gd32f303xe"));
        // an Intel HEX file: its image by its addresses; a UF2 file: the flash it writes
        assert_eq!(find(&image(&as_hex(&bin, 0x0800_0000))).unwrap().dict, d);
        assert_eq!(find(&image(&as_uf2(&bin, 0x1000_0000))).unwrap().dict, d);
        // a program cut short before its dictionary's end (an upload that broke off) has none
        assert!(find(&image(&bin[..720])).is_none());
        assert!(find(&image(&bin[..700])).is_none());
        // zlib that is not a dictionary
        let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::best());
        z.write_all(&[b'x'; 500]).unwrap();
        assert!(find(&z.finish().unwrap()).is_none());
    }

    #[test]
    fn a_chosen_dictionary_is_checked_for_the_chip() {
        let k1 = json!({"name": "mcu", "family": "gd32f303", "serial": "/dev/ttyS7", "firmware": "mcu0_120_G32-mcu0_004_000.bin"});
        assert!(check(&k1, None, &made_up("gd32f303xe", json!({}), &[], &[]), "a.bin").is_ok());
        let e = check(&k1, None, &made_up("gd32e230x8", json!({}), &[], &[]), "bed.bin").unwrap_err();
        assert!(e.contains("for a gd32e230x8") && e.contains("GD32F303") && e.contains("same chip family"), "{e}");
        // a family whose dictionaries' MCU names the library does not list: the chip's own program's says it
        let head = json!({"name": "e0", "family": "at32f415", "firmware": "at32f415.bin"});
        let own = made_up("at32f415xx", json!({}), &[], &[]);
        assert!(check(&head, Some(&own), &made_up("at32f415xx", json!({}), &[], &[]), "b.bin").is_ok());
        assert!(check(&head, Some(&own), &made_up("stm32f103xe", json!({}), &[], &[]), "b.bin").is_err());
        // a dictionary the simulated chip cannot speak by
        let mut bad = made_up("gd32f303xe", json!({}), &[], &[]);
        bad["config"]["CLOCK_FREQ"] = json!(0);
        assert!(check(&k1, None, &bad, "c.bin").unwrap_err().contains("CLOCK_FREQ"));
    }

    #[test]
    fn the_creator_5s_chips_take_opencreator_builds_of_their_own_board() {
        let main = json!({"name": "mcu", "family": "gd32h737", "serial": "/dev/ttyS2", "firmware": "mainBoardGD.hex", "board": "creator5"});
        let eboard = json!({"name": "eboard", "family": "n32g455", "serial": "/dev/ttyS5", "firmware": "eBoard.hex"});
        let heater = json!({"name": "eheaterboard", "family": "n32g455", "serial": "/dev/ttyS4", "firmware": "heaterBoard.hex"});
        let level = json!({"name": "levelboard", "family": "n32g430", "serial": "/dev/ttyS7", "firmware": "levelBoard.hex"});
        let kalico_main =
            made_up("gd32h737vgt6", json!({"C5_MAINBOARD_STEP_BOTH_EDGE": 1}), &["config_mclib oid=%c stepper=%u rs=%u ls=%u km=%u"], &[]);
        let kalico_e = made_up("n32g455ccl7", json!({"C5_EBOARD_TMC_UART": 1}), &[], &[]);
        let kalico_heater = made_up("n32g455rel7", json!({}), &[], &[]);
        let kalico_level = made_up("n32g430f8s7", json!({}), &["get_basic_param num=%u"], &[]);
        assert!(check(&main, None, &kalico_main, "m.hex").is_ok());
        assert!(check(&eboard, None, &kalico_e, "e.hex").is_ok());
        assert!(check(&heater, None, &kalico_heater, "h.hex").is_ok());
        assert!(check(&level, None, &kalico_level, "l.hex").is_ok());
        // another board's build on a chip of the same family
        let e = check(&heater, None, &kalico_e, "e.hex").unwrap_err();
        assert!(e.contains("heaterBoard") && e.contains("eBoard"), "{e}");
        assert!(check(&eboard, None, &kalico_heater, "h.hex").is_err());
        // FlashForge's own firmware (its own report response; MCU names of other chips): not modelled, said so
        let stock = made_up(
            "gd32h757zg",
            json!({}),
            &["config_mclib oid=%c stepper=%u rs=%u ls=%u km=%u"],
            &["GDMainboard close=%hu Close_num=%hu Temp_waketime=%hu"],
        );
        let e = check(&main, None, &stock, "mainBoardGD.hex").unwrap_err();
        assert!(e.contains("FlashForge's own firmware") && e.contains("OpenCreator"), "{e}");
        let stock_e = made_up("stm32f103xe", json!({}), &[], &["Eboard close=%hu Close_num=%hu Temp_waketime=%hu"]);
        assert!(check(&eboard, None, &stock_e, "eBoard.hex").unwrap_err().contains("FlashForge's own firmware"));
    }

    #[test]
    fn the_k3s_mainboard_takes_creality_k3_firmware() {
        let k3 = json!({"name": "mcu", "family": "gd32h737", "serial": "/dev/ttyS2", "firmware": "mcu0_110_G41-mcu0_121_000.bin"});
        let theirs = made_up(
            "gd32h737xg",
            json!({}),
            &["arm_imu_home_motion oid=%c", "config_mclib oid=%c a=%u b=%u c=%u d=%u e=%u f=%u g=%u h=%u"],
            &[],
        );
        assert!(check(&k3, None, &theirs, "k3.bin").is_ok());
        let kalico = made_up("gd32h737vgt6", json!({"C5_MAINBOARD_STEP_BOTH_EDGE": 1}), &[], &[]);
        assert!(check(&k3, None, &kalico, "kalico.bin").unwrap_err().contains("K3's mainboard"));
    }

    #[test]
    fn a_chosen_file_is_kept_in_the_printers_folder() {
        let dir = scratch("take");
        let chip = json!({"name": "mcu", "family": "gd32f303", "serial": "/dev/ttyS7", "firmware": "mcu.bin"});
        let outside = scratch("take-outside");
        let file = outside.join("klipper, mine.bin");
        std::fs::write(&file, program(&made_up("gd32f303xe", json!({}), &[], &[]))).unwrap();
        std::fs::write(outside.join("klipper, mine.bin.stubs.json"), "{}").unwrap();
        let rel = take(&dir, &chip, &file).unwrap();
        assert_eq!(rel, "chip-dict/mcu/klipper, mine.bin");
        assert_eq!(said(&rel), "simulated with the dictionary from klipper, mine.bin");
        let copy = file_of(&dir, &rel).unwrap();
        assert_eq!(std::fs::read(&copy).unwrap(), std::fs::read(&file).unwrap());
        assert!(dir.join("chip-dict/mcu/klipper, mine.bin.stubs.json").is_file());
        // nothing outside the folder is taken from a hand-written path
        assert!(file_of(&dir, "../x.bin").is_none() && file_of(&dir, "chip-dict/../../x").is_none() && file_of(&dir, "/etc/x").is_none());
        // a file without a dictionary, a dictionary of another family: refused, nothing kept of them
        let junk = outside.join("junk.bin");
        std::fs::write(&junk, vec![0x78u8; 4000]).unwrap();
        assert!(take(&dir, &chip, &junk).unwrap_err().contains("no Klipper dictionary in junk.bin"));
        let bed = outside.join("bed.bin");
        std::fs::write(&bed, program(&made_up("gd32e230x8", json!({}), &[], &[]))).unwrap();
        assert!(take(&dir, &chip, &bed).unwrap_err().contains("same chip family"));
        assert!(copy.is_file());
        tidy(&dir, &["mcu".to_string()]);
        assert!(copy.is_file());
        tidy(&dir, &[]);
        assert!(!dir.join(DIR).exists());
        let _ = std::fs::remove_dir_all(&dir);
        let _ = std::fs::remove_dir_all(&outside);
    }

    #[test]
    fn simulated_needs_a_dictionary_in_the_chips_own_program() {
        let dir = scratch("own");
        let chip = json!({"name": "mcu", "family": "gd32f303", "serial": "/dev/ttyS7", "firmware": "mcu.bin"});
        // not there yet (a printer being made): the start says it
        assert!(own_check(&dir, &chip).is_ok());
        std::fs::create_dir_all(dir.join("fw")).unwrap();
        let bin = program(&made_up("gd32f303xe", json!({}), &[], &[]));
        std::fs::write(dir.join("fw/mcu.bin"), &bin).unwrap();
        assert!(own_check(&dir, &chip).is_ok());
        // a program written only in part into the chip's flash (what the chip runs from then on)
        std::fs::create_dir_all(dir.join(crate::runner::CHIP_FLASH)).unwrap();
        std::fs::write(dir.join(crate::runner::CHIP_FLASH).join("mcu.bin"), &bin[..600]).unwrap();
        let e = own_check(&dir, &chip).unwrap_err();
        assert!(e.contains("chip-flash/mcu.bin, 600 bytes") && e.contains("written only in part") && e.contains("dict=FILE"), "{e}");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
