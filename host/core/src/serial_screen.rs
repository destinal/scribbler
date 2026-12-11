//! A printer's serial touch screen that has a processor of its own: the QIDI Plus 4's TJC panel
//! on the main board's second UART (ttyS1), which QIDI's screen program on the board (xindi)
//! drives with TJC's text commands. The panel is an emulator of its own (qemu-system-arm -M
//! tjc-x2, qemu/hw/arm/tjc_x2.c) running the panel firmware and the screen program that QIDI
//! ships for it - never ones of ours: the person puts the screen program (the .tft file QIDI's
//! updates carry, "QD_Plus4_UI") beside the printer's image.
//!
//! The board says where the screen is (boards.json "serial_screen": {"uart", "machine",
//! "programs"}). At a start, the panel's emulator comes up before the board's: the board's UART
//! is a socket to it ("screen"), the panel's display is the printer's screen (the endpoint "vnc";
//! the board's own goes to "pad-vnc"), and the window's touches reach the panel's touch screen.
//! The panel keeps its flash in the printer's directory (screen-flash.bin): made from the screen
//! program at the first start, then what the panel runs, so a program downloaded into the panel
//! (QIDI's /root/uart) stays as it would on a real one.
//!
//! The setting screen says how the panel runs (`MODES`): simulated (`-M tjc-x2,sim=on`: no processor and no panel
//! firmware; our own code reads the screen program in the panel's flash and runs it - our model of the panel, as the
//! simulated chips are of theirs), emulated (its processor runs the panel firmware: the most faithful) or off (the
//! panel left out: the line then goes nowhere, as before there was a panel). `create` gives a new printer simulated
//! (`NEW_DEFAULT`), written into its settings; a printer without the setting, one made before that, stays emulated.
//! Emulated takes about a host core, as the firmware never rests; simulated a few per cent. Both keep the same flash
//! file, so a switch keeps the screen program, a downloaded one included, and the panel's EEPROM.
//!
//! The version the screen is told (the setting screen_version, the owner's choice: on by default). At
//! its start, xindi tells the panel its own version with one instruction, `logo.version.val=101`,
//! and QIDI's screen program shows "UI version doesn't match firmware" (with "UI:213" and the number
//! it was told) unless that is the number it expects: 20103 for QD_Plus4_UI 2.1.3, its version written
//! as 2·10000 + 1·100 + 3; QIDI's June 2024 image says 101. Unless the setting is "off", a relay of ours
//! sits on the line (`relay`) and replaces the number in exactly that instruction with the screen
//! program's own (`program_version`: the number it expects, read from it) or the number set. Only the screen is told
//! otherwise: xindi, its files and the printer's disk are not changed, and every other byte on the
//! line passes as it is. Off: the board's line goes straight to the panel, as on the printer.

use crate::board::Board;
use crate::qmp::{Endpoint, Endpoints, Stream};
use anyhow::{bail, Result};
use serde_json::{json, Value};
use std::ffi::OsString;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

/// The panel's line, as the board's emulator and the panel's see it.
pub const END: &str = "screen";
/// The panel's QMP socket (the printer's start waits for it).
pub const QMP: &str = "screen-qmp";
/// The panel's serial flash, kept between starts in the printer's directory.
pub const FLASH_FILE: &str = "screen-flash.bin";
/// The setting: the version number the screen is told in place of the printer software's own. Not set:
/// the screen program's own version (`program_version`); a number; "off": the printer software's own.
pub const VERSION_KEY: &str = "screen_version";
/// The screen program's version where it cannot be read from the program: the number QIDI's QD_Plus4_UI 2.1.3
/// expects (its version 2.1.3 as 2·10000 + 1·100 + 3; it calls itself "UI:213" on its notice).
pub const VERSION_FALLBACK: u64 = 20103;
/// The version QIDI's xindi tells the screen on the image the Plus 4 is made from (PLus4_2024_6_29, June 2024):
/// what the window says before a start has shown it.
pub const IMAGE_SAYS: u64 = 101;
/// The board's side of the line while the version is told otherwise: our relay listens there, and
/// connects to the panel's line (END).
pub const TOLD_END: &str = "screen-told";
/// What the relay last saw on the line and told the screen, kept in the printer's folder on this
/// computer (not on the printer's disk): {"said", "told", "at"}.
pub const SEEN_FILE: &str = "screen-version.json";
/// The instruction rewritten, up to its number: TJC's text instruction that sets the screen program's
/// variable logo.version, which QIDI's program compares with its own version.
const VERSION_SET: &[u8] = b"logo.version.val=";
/// The most digits taken for a version number (TJC's numbers are 32-bit).
const VERSION_DIGITS: usize = 10;
/// The largest number the setting takes (TJC's numbers are signed 32-bit).
pub const VERSION_MAX: u64 = i32::MAX as u64;

/// The setting: how the panel runs ("screen"; not set: emulated, so printers made before simulated was the default
/// keep their emulated panel).
pub const MODE_KEY: &str = "screen";
/// How a new printer's panel runs unless `create` is told otherwise (the owner's choice, as for the simulated chips):
/// written into its settings, so that it shows and can be switched like any other value.
pub const NEW_DEFAULT: &str = "simulated";
/// Its values, the default first.
pub const MODES: [&str; 3] = ["emulated", "simulated", "off"];

/// How the panel runs this start: "emulated", "simulated" or "off".
pub fn mode(settings: &Value) -> &'static str {
    match settings[MODE_KEY].as_str() {
        Some("simulated") => "simulated",
        Some("off") => "off",
        _ => "emulated",
    }
}

/// The setting screen checked, on a printer with a serial screen: None to remove it (emulated, the default), or the
/// value to keep.
pub fn check_mode(board: Option<&Board>, v: &Value) -> Result<Option<Value>> {
    if board.and_then(Board::serial_screen).is_none() {
        bail!("{MODE_KEY}: only on a printer whose touch screen has a processor of its own (the QIDI Plus 4)");
    }
    match v {
        Value::Null => Ok(None),
        Value::String(s) => match s.trim() {
            "" | "emulated" => Ok(None),
            m @ ("simulated" | "off") => Ok(Some(json!(m))),
            _ => bail!("{}", MODE_HELP),
        },
        _ => bail!("{}", MODE_HELP),
    }
}

const MODE_HELP: &str = "screen: simulated (our model of the panel runs the screen program: a few per cent of a core; \
                         what new printers start with), emulated (the panel's own firmware runs in an emulated \
                         processor: the most faithful, about one core of this computer) or off (no touch screen)";

/// The setting a new printer gets (`create ... screen=`): the value given, checked, or NEW_DEFAULT where none is given
/// and the board has a serial screen; None where the setting stays unset (emulated, or a board without such a screen).
pub fn new_printer_mode(board: &Board, v: &Value) -> Result<Option<Value>> {
    if board.serial_screen().is_none() {
        return Ok(None);
    }
    match v {
        Value::Null => Ok(Some(json!(NEW_DEFAULT))),
        v => check_mode(Some(board), v),
    }
}

/// What the status says of it ("touch_screen"), on a printer whose board has a serial screen: "setting" (`MODES`),
/// "now" (how the running panel runs, from its emulator, or null), "program" (whether the panel has a screen
/// program: its flash file, or the program in the firmware folders) and "new_printers" (NEW_DEFAULT).
pub fn mode_status(board: &Board, settings: &Value, dir: &Path, now: Option<bool>) -> Option<Value> {
    board.serial_screen()?;
    let program = dir.join(FLASH_FILE).is_file() || program(board).is_some();
    Some(json!({"setting": mode(settings), "now": now.map(|sim| if sim { "simulated" } else { "emulated" }),
                "program": program, "new_printers": NEW_DEFAULT}))
}

/// The screen program the board's serial screen is made from: the first of the board's "programs"
/// found among the firmware folders.
pub fn program(board: &Board) -> Option<PathBuf> {
    let names = board.serial_screen()?.2;
    crate::paths::firmware_dirs().iter().flat_map(|d| names.iter().map(move |n| d.join(n))).find(|p| p.is_file())
}

/// The UART the panel is on, when this start has the panel: the board has one, screen=off is not
/// set, and the panel has a flash of its own already or the screen program is there.
pub fn uart(board: &Board, settings: &serde_json::Value, dir: &Path) -> Option<u32> {
    let (uart, _, _) = board.serial_screen()?;
    if mode(settings) == "off" {
        return None;
    }
    (dir.join(FLASH_FILE).is_file() || program(board).is_some()).then_some(uart)
}

/// Why a start goes without the panel although the board has one (said at the start), or None.
pub fn missing(board: &Board, settings: &serde_json::Value, dir: &Path) -> Option<String> {
    let (_, _, names) = board.serial_screen()?;
    if mode(settings) == "off" || uart(board, settings, dir).is_some() {
        return None;
    }
    Some(format!(
        "no screen: its program ({}) is not in {} - the printer runs without its touch screen",
        names.first().map(String::as_str).unwrap_or("?"),
        crate::paths::firmware_dirs().first().map(|d| d.display().to_string()).unwrap_or_default()
    ))
}

/// The panel's emulator's command line (after the program's name), or None when this start has no
/// panel. `vnc`: "-vnc"'s value for the printer's screen.
pub fn args(board: &Board, settings: &serde_json::Value, dir: &Path, vnc: &str, ends: &mut Endpoints) -> Option<Vec<OsString>> {
    uart(board, settings, dir)?;
    let (_, machine, _) = board.serial_screen()?;
    let comma = |p: &Path| p.display().to_string().replace(',', ",,");
    let mut m = format!("{machine},flash={}", comma(&dir.join(FLASH_FILE)));
    if !dir.join(FLASH_FILE).is_file() {
        m += &format!(",tft={}", comma(&program(board)?));
    }
    if mode(settings) == "simulated" {
        m += ",sim=on";
    }
    let mut a: Vec<OsString> = Vec::new();
    // (no -icount: the panel's firmware touches its devices all the time, and counted instructions made it crawl; it keeps
    // up with its line on the host's clock, and it is parked while it only spins - tjc_x2.c "idle")
    for s in [
        "-display",
        "none",
        "-vnc",
        vnc,
        "-M",
        &m,
        "-serial",
        &ends.get(END).qemu_server(),
        "-serial",
        "null",
        "-monitor",
        &ends.get("screen-mon").qemu_server(),
        "-qmp",
        &ends.get(QMP).qemu_server(),
    ] {
        a.push(s.into());
    }
    Some(a)
}

/// The screen program's own version, as the number it expects to be told (`expected_in`), and where it was
/// read: "flash" (the panel's flash in the printer's folder: what the panel runs, a program downloaded into
/// it later included) or "program" (the screen program in the firmware folders). None where neither has it.
/// `dir`: the printer's folder (None: a printer not made yet).
pub fn program_version(board: &Board, dir: Option<&Path>) -> Option<(u64, &'static str)> {
    if let Some(v) = dir.and_then(|d| read_program(&d.join(FLASH_FILE)).0) {
        return Some((v, "flash"));
    }
    program(board).and_then(|p| read_program(&p).0).map(|v| (v, "program"))
}

/// What the screen program calls itself on its notice ("213" from "UI:213"), from the same place.
pub fn program_label(board: &Board, dir: Option<&Path>) -> Option<String> {
    if let Some(l) = dir.and_then(|d| read_program(&d.join(FLASH_FILE)).1) {
        return Some(l);
    }
    program(board).and_then(|p| read_program(&p).1)
}

/// `expected_in` and `label_in` of a file, kept while the file is unchanged (a flash file is 32 MB, and the
/// status is asked often).
fn read_program(path: &Path) -> (Option<u64>, Option<String>) {
    type Seen = Vec<(PathBuf, u64, std::time::SystemTime, (Option<u64>, Option<String>))>;
    static SEEN: std::sync::Mutex<Seen> = std::sync::Mutex::new(Vec::new());
    let Some((len, at)) = std::fs::metadata(path).ok().filter(|m| m.is_file()).and_then(|m| Some((m.len(), m.modified().ok()?))) else {
        return (None, None);
    };
    let mut seen = SEEN.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(s) = seen.iter().find(|s| s.0 == path && s.1 == len && s.2 == at) {
        return s.3.clone();
    }
    let Ok(bytes) = std::fs::read(path) else { return (None, None) };
    let v = (expected_in(&bytes), label_in(&bytes));
    seen.retain(|s| s.0 != path);
    seen.push((path.to_path_buf(), len, at, v.clone()));
    v
}

/// The version number a QIDI screen program expects to be told, from its own code. The program hides its
/// notice (`vis ver,0`, TJC's compiled form: 09 05 04 "ver,0") only after the test
/// `if(logo.version.val==N)` just before it (09 00 04, a variable, ",", 03 and N as 4 bytes, ",1,", the jump).
pub fn expected_in(bytes: &[u8]) -> Option<u64> {
    const HIDE: &[u8] = b"\x09\x05\x04ver,0";
    const TEST: &[u8] = b"\x09\x00\x04\x01";
    let mut at = 0;
    while let Some(i) = find(&bytes[at..], HIDE) {
        let hide = at + i;
        let before = &bytes[hide.saturating_sub(64)..hide];
        if let Some(t) = before.windows(TEST.len()).rposition(|w| w == TEST) {
            // the variable (4 bytes), then ",", 03 and the number
            if let Some(n) = before.get(t + TEST.len() + 4..t + TEST.len() + 10).filter(|n| n[0] == b',' && n[1] == 0x03) {
                return Some(u32::from_le_bytes([n[2], n[3], n[4], n[5]]) as u64).filter(|v| *v <= VERSION_MAX);
            }
        }
        at = hide + HIDE.len();
    }
    None
}

/// What a QIDI screen program calls itself on its notice: the digits after "UI:" (ended by a zero byte), the first.
pub fn label_in(bytes: &[u8]) -> Option<String> {
    let mut at = 0;
    while let Some(i) = find(&bytes[at..], b"UI:") {
        let start = at + i + 3;
        let digits = bytes[start..].iter().take_while(|b| b.is_ascii_digit()).count();
        if (1..=6).contains(&digits) && bytes.get(start + digits) == Some(&0) {
            return Some(String::from_utf8_lossy(&bytes[start..start + digits]).into_owned());
        }
        at = start;
    }
    None
}

fn find(hay: &[u8], needle: &[u8]) -> Option<usize> {
    hay.windows(needle.len()).position(|w| w == needle)
}

/// The number the screen is told this start, or None: the board has no serial screen, or the setting is
/// "off" (the printer software's own number reaches it).
pub fn told(board: &Board, settings: &Value, dir: &Path) -> Option<u64> {
    board.serial_screen()?;
    match &settings[VERSION_KEY] {
        Value::Null => Some(program_version(board, Some(dir)).map_or(VERSION_FALLBACK, |v| v.0)),
        v => v.as_u64(),
    }
}

/// The endpoint the board's UART connects to: our relay's while the screen is told another number, else the panel's.
pub fn board_end(board: &Board, settings: &Value, dir: &Path) -> &'static str {
    if told(board, settings, dir).is_some() {
        TOLD_END
    } else {
        END
    }
}

/// The setting screen_version checked: None to remove it (the screen program's own version: "program",
/// "default", null), "off", or a number.
pub fn check_version(board: Option<&Board>, v: &Value) -> Result<Option<Value>> {
    if board.and_then(Board::serial_screen).is_none() {
        bail!("{VERSION_KEY}: only on a printer whose touch screen has a processor of its own (the QIDI Plus 4)");
    }
    let n = match v {
        Value::Null => return Ok(None),
        Value::String(s) if matches!(s.trim(), "program" | "default" | "") => return Ok(None),
        Value::String(s) if s.trim() == "off" => return Ok(Some(json!("off"))),
        Value::String(s) => s.trim().parse::<u64>().ok(),
        v => v.as_u64(),
    };
    match n.filter(|n| *n <= VERSION_MAX) {
        Some(n) => Ok(Some(json!(n))),
        None => bail!(
            "{VERSION_KEY}: the version number the touch screen is told in place of the printer software's own - a number \
             (0..{VERSION_MAX}), program (the screen program's own version, the default) or off (the printer software's own \
             number, as on the printer)"
        ),
    }
}

/// What the status says of it ("screen_version"), on a printer whose board has a serial screen: "told" (the
/// number from the next start; null: the printer software's own), "setting" ("program", "off" or "number"),
/// "program" and "program_from" (`program_version`; "default": not found, VERSION_FALLBACK), "program_label"
/// (`program_label`, or null), "printer_said"
/// (the number xindi sent at the last start the relay saw, or null), "image_says" (IMAGE_SAYS) and "screen_off"
/// (screen=off: no effect).
pub fn version_status(board: &Board, settings: &Value, dir: &Path) -> Option<Value> {
    board.serial_screen()?;
    let (program, from) = program_version(board, Some(dir)).unwrap_or((VERSION_FALLBACK, "default"));
    let setting = match &settings[VERSION_KEY] {
        Value::Null => "program",
        v if v.is_u64() => "number",
        _ => "off",
    };
    let seen: Value = std::fs::read(dir.join(SEEN_FILE)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or(Value::Null);
    Some(json!({"told": told(board, settings, dir), "setting": setting, "program": program, "program_from": from,
                "program_label": program_label(board, Some(dir)),
                "printer_said": seen["said"], "image_says": IMAGE_SAYS, "screen_off": mode(settings) == "off"}))
}

/// The board's line to the panel, rewritten in one place: the instruction `logo.version.val=N` followed by
/// TJC's terminator (FF FF FF), at the start of an instruction, gets the number told in N's place. Every
/// other byte passes unchanged and at once; only the bytes that may still become that instruction wait,
/// until it is complete or no longer can be. A download into the panel (`whmi-wri SIZE,BAUD,X` or
/// `whmi-wris ...`: SIZE bytes of the program follow) passes untouched, as raw bytes; one that stops for
/// longer than RAW_GIVEN_UP is taken as given up.
pub struct Rewrite {
    told: Vec<u8>,
    cmd: Vec<u8>,
    long: bool,
    held: Vec<u8>,
    ffs: u8,
    raw: u64,
    /// the number the printer's software said in the last instruction rewritten
    pub said: Option<u64>,
}

/// A download that has sent nothing for this long is taken as given up: what follows is instructions again.
pub const RAW_GIVEN_UP: Duration = Duration::from_secs(10);
/// How much of an instruction is kept to recognise it (the version's and a download's are far shorter).
const CMD_KEEP: usize = 64;

impl Rewrite {
    pub fn new(told: u64) -> Self {
        Rewrite { told: told.to_string().into_bytes(), cmd: Vec::new(), long: false, held: Vec::new(), ffs: 0, raw: 0, said: None }
    }

    /// The bytes `input` read from the board (after `quiet` without any), as they go on to the panel, into
    /// `out`. True when a version instruction was rewritten in them.
    pub fn pass(&mut self, input: &[u8], quiet: Duration, out: &mut Vec<u8>) -> bool {
        if self.raw > 0 && quiet >= RAW_GIVEN_UP {
            self.raw = 0;
        }
        let mut rewritten = false;
        let mut i = 0;
        while i < input.len() {
            if self.raw > 0 {
                let n = (input.len() - i).min(self.raw.min(usize::MAX as u64) as usize);
                out.extend_from_slice(&input[i..i + n]);
                self.raw -= n as u64;
                i += n;
                continue;
            }
            let b = input[i];
            i += 1;
            self.ffs = if b == 0xff { self.ffs + 1 } else { 0 };
            if self.cmd.len() < CMD_KEEP {
                self.cmd.push(b);
            } else {
                self.long = true;
            }
            if !self.long && may_be_version(&self.cmd) {
                self.held.push(b);
                if self.ffs == 3 {
                    let n = &self.cmd[VERSION_SET.len()..self.cmd.len() - 3];
                    self.said = std::str::from_utf8(n).ok().and_then(|n| n.parse().ok());
                    out.extend_from_slice(VERSION_SET);
                    out.extend_from_slice(&self.told);
                    out.extend_from_slice(&[0xff; 3]);
                    self.held.clear();
                    rewritten = true;
                }
            } else {
                out.append(&mut self.held);
                out.push(b);
            }
            if self.ffs == 3 {
                self.raw = download_size(&self.cmd[..self.cmd.len().saturating_sub(3)]).unwrap_or(0);
                self.cmd.clear();
                self.long = false;
                self.ffs = 0;
            }
        }
        rewritten
    }
}

/// Whether an instruction begun so (its first bytes) may still be the version's: "logo.version.val=", then
/// digits, then up to three FF.
fn may_be_version(c: &[u8]) -> bool {
    if c.len() <= VERSION_SET.len() {
        return VERSION_SET.starts_with(c);
    }
    let Some(rest) = c.strip_prefix(VERSION_SET) else { return false };
    let digits = rest.iter().take_while(|b| b.is_ascii_digit()).count();
    let tail = &rest[digits..];
    (1..=VERSION_DIGITS).contains(&digits) && tail.len() <= 3 && tail.iter().all(|b| *b == 0xff)
}

/// The size of a download into the panel that an instruction starts (TJC's `whmi-wri SIZE,BAUD,X` and
/// `whmi-wris SIZE,BAUD,X`): that many bytes of the program follow it on the line.
fn download_size(cmd: &[u8]) -> Option<u64> {
    let rest = cmd.strip_prefix(b"whmi-wris ").or_else(|| cmd.strip_prefix(b"whmi-wri "))?;
    let n = rest.iter().take_while(|b| b.is_ascii_digit()).count();
    std::str::from_utf8(&rest[..n]).ok()?.parse().ok()
}

/// The relay on the board's line to the panel while the screen is told another version (`Rewrite`): it
/// listens at `listen` (TOLD_END, which the board's UART connects to, and again after a restart of the
/// board's emulator), connects to the panel's line (`panel`) for each connection, passes the panel's bytes
/// back unchanged, and writes what it saw and told to `seen` (SEEN_FILE). Runs while this program does
/// (the printer's run).
pub fn relay(listen: Endpoint, panel: Endpoint, told: u64, seen: PathBuf) -> std::io::Result<()> {
    let l = listen.listen()?;
    std::thread::spawn(move || {
        while let Ok(board) = l.accept() {
            let to_panel = loop {
                match panel.connect() {
                    Ok(s) => break s,
                    Err(_) => std::thread::sleep(Duration::from_millis(200)),
                }
            };
            let (Ok(board2), Ok(panel2)) = (board.try_clone_box(), to_panel.try_clone_box()) else { continue };
            let back = std::thread::spawn(move || copy(panel2, board2));
            to_screen(board, to_panel, told, &seen);
            let _ = back.join();
        }
    });
    Ok(())
}

/// The panel's bytes to the board, as they are.
fn copy(mut from: Box<dyn Stream>, mut to: Box<dyn Stream>) {
    let mut buf = [0u8; 4096];
    loop {
        match from.read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(n) if to.write_all(&buf[..n]).is_ok() => {}
            Ok(_) => break,
        }
    }
    from.shutdown();
    to.shutdown();
}

/// The board's bytes to the panel, through `Rewrite`.
fn to_screen(mut from: Box<dyn Stream>, mut to: Box<dyn Stream>, told: u64, seen: &Path) {
    let mut rewrite = Rewrite::new(told);
    let (mut buf, mut out) = ([0u8; 4096], Vec::with_capacity(4096));
    let mut last = Instant::now();
    loop {
        let n = match from.read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(n) => n,
        };
        let now = Instant::now();
        out.clear();
        let rewritten = rewrite.pass(&buf[..n], now - last, &mut out);
        last = now;
        if !out.is_empty() && to.write_all(&out).is_err() {
            break;
        }
        if rewritten {
            let at = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
            let _ = std::fs::write(seen, json!({"said": rewrite.said, "told": told, "at": at}).to_string());
        }
    }
    from.shutdown();
    to.shutdown();
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn the_panel_comes_with_its_flash_and_goes_with_screen_off() {
        let dir = std::env::temp_dir().join(format!("scribbler-serialscreen-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let board = Board::by_id("rk3328").unwrap();
        // a flash of its own: the panel runs it, whether or not the program is in the firmware folders
        std::fs::write(dir.join(FLASH_FILE), b"").unwrap();
        assert_eq!(uart(&board, &json!({}), &dir), Some(1));
        assert_eq!(uart(&board, &json!({"screen": "off"}), &dir), None);
        assert!(missing(&board, &json!({"screen": "off"}), &dir).is_none());
        let mut ends = Endpoints::new(&dir);
        let a = args(&board, &json!({}), &dir, "unix:vnc.sock", &mut ends).unwrap();
        let m = a.iter().position(|x| x == "-M").unwrap();
        assert!(a[m + 1].to_string_lossy().starts_with("tjc-x2,flash="));
        assert!(!a[m + 1].to_string_lossy().contains("tft="));
        assert!(!a[m + 1].to_string_lossy().contains("sim=on"));
        // simulated: the same panel and flash, our model of it in place of its processor
        let a = args(&board, &json!({"screen": "simulated"}), &dir, "unix:vnc.sock", &mut ends).unwrap();
        let m = a.iter().position(|x| x == "-M").unwrap();
        assert!(a[m + 1].to_string_lossy().starts_with("tjc-x2,flash="));
        assert!(a[m + 1].to_string_lossy().ends_with(",sim=on"));
        assert_eq!(uart(&board, &json!({"screen": "simulated"}), &dir), Some(1));
        // a board without one
        assert_eq!(uart(&Board::by_id("rpi3").unwrap(), &json!({}), &dir), None);
        std::fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn the_screen_setting_takes_emulated_simulated_or_off() {
        let board = Board::by_id("rk3328").unwrap();
        assert_eq!(check_mode(Some(&board), &json!("emulated")).unwrap(), None);
        assert_eq!(check_mode(Some(&board), &Value::Null).unwrap(), None);
        assert_eq!(check_mode(Some(&board), &json!("simulated")).unwrap(), Some(json!("simulated")));
        assert_eq!(check_mode(Some(&board), &json!(" off ")).unwrap(), Some(json!("off")));
        assert!(check_mode(Some(&board), &json!("on")).is_err());
        assert!(check_mode(Some(&board), &json!(1)).is_err());
        assert!(check_mode(Some(&Board::by_id("rpi3").unwrap()), &json!("simulated")).is_err());
        assert_eq!(mode(&json!({})), "emulated");
        assert_eq!(mode(&json!({"screen": "simulated"})), "simulated");
        assert_eq!(mode(&json!({"screen": "off"})), "off");
        let dir = std::env::temp_dir();
        let st = mode_status(&board, &json!({"screen": "simulated"}), &dir, Some(true)).unwrap();
        assert_eq!((st["setting"].as_str(), st["now"].as_str()), (Some("simulated"), Some("simulated")));
        assert!(mode_status(&board, &json!({}), &dir, None).unwrap()["now"].is_null());
    }

    #[test]
    fn a_new_plus4_gets_the_simulated_screen_and_an_existing_one_keeps_its_own() {
        let board = Board::by_id("rk3328").unwrap();
        // a new printer: simulated, written into its settings, unless create is told otherwise
        assert_eq!(new_printer_mode(&board, &Value::Null).unwrap(), Some(json!("simulated")));
        assert_eq!(new_printer_mode(&board, &json!("off")).unwrap(), Some(json!("off")));
        let chosen = new_printer_mode(&board, &json!("emulated")).unwrap();
        assert_eq!(chosen, None);
        let mut made = json!({});
        if let Some(v) = chosen {
            made[MODE_KEY] = v;
        }
        assert_eq!(mode(&made), "emulated");
        assert!(new_printer_mode(&board, &json!("on")).is_err());
        assert_eq!(new_printer_mode(&Board::by_id("rpi3").unwrap(), &Value::Null).unwrap(), None);
        // a printer made before: no setting, so its panel stays emulated; a value it has is kept
        assert_eq!(mode(&json!({"network": "ethernet"})), "emulated");
        assert_eq!(mode(&json!({"screen": "off"})), "off");
        assert_eq!(mode(&json!({"screen": "simulated"})), "simulated");
        let dir = std::env::temp_dir();
        let st = mode_status(&board, &json!({}), &dir, None).unwrap();
        assert_eq!((st["setting"].as_str(), st["new_printers"].as_str()), (Some("emulated"), Some("simulated")));
    }

    const FF: &[u8] = &[0xff, 0xff, 0xff];

    fn instr(text: &str) -> Vec<u8> {
        [text.as_bytes(), FF].concat()
    }

    /// `Rewrite::pass` over the stream cut into the reads given (their lengths, the last read taking the rest).
    fn passed(told: u64, stream: &[u8], cuts: &[usize]) -> (Vec<u8>, Option<u64>) {
        let mut r = Rewrite::new(told);
        let mut out = Vec::new();
        let mut at: usize = 0;
        for c in cuts.iter().copied().chain(std::iter::once(usize::MAX)) {
            let end = at.saturating_add(c).min(stream.len());
            r.pass(&stream[at..end], Duration::ZERO, &mut out);
            at = end;
            if at == stream.len() {
                break;
            }
        }
        (out, r.said)
    }

    #[test]
    fn the_version_instruction_gets_the_number_told_and_nothing_else_changes() {
        // xindi's start, as on the line: a page, the version, another page, values
        let stream = [instr("page 88"), instr("logo.version.val=101"), instr("page 3"), instr("n0.val=25")].concat();
        let want = [instr("page 88"), instr("logo.version.val=213"), instr("page 3"), instr("n0.val=25")].concat();
        let (out, said) = passed(213, &stream, &[]);
        assert_eq!(out, want);
        assert_eq!(said, Some(101));
        // a number of another length
        assert_eq!(passed(7, &instr("logo.version.val=101"), &[]).0, instr("logo.version.val=7"));
        assert_eq!(passed(100000, &instr("logo.version.val=101"), &[]).0, instr("logo.version.val=100000"));
        // the first instruction of the line, and one after several
        assert_eq!(
            passed(213, &[instr("logo.version.val=101"), instr("logo.version.val=99")].concat(), &[]).0,
            [instr("logo.version.val=213"), instr("logo.version.val=213")].concat()
        );
    }

    #[test]
    fn the_version_instruction_is_found_across_any_reads() {
        let stream = [instr("page 88"), instr("logo.version.val=101"), instr("t0.txt=\"x\"")].concat();
        let want = [instr("page 88"), instr("logo.version.val=213"), instr("t0.txt=\"x\"")].concat();
        // a byte at a time, and every cut in two and in three
        assert_eq!(passed(213, &stream, &vec![1; stream.len()]).0, want);
        for a in 0..stream.len() {
            assert_eq!(passed(213, &stream, &[a]).0, want, "cut at {a}");
            for b in 0..stream.len() - a {
                assert_eq!(passed(213, &stream, &[a, b]).0, want, "cuts at {a}, {b}");
            }
        }
    }

    #[test]
    fn other_instructions_pass_unchanged() {
        for text in [
            &b"logo.version.val=-1"[..],
            b"logo.version.val=",
            b"logo.version.val=10a",
            b"logo.version.val=1 ",
            b" logo.version.val=101",
            b"xlogo.version.val=101",
            b"logo.version.txt=\"101\"",
            b"logo.versions.val=101",
            b"main.version.val=101",
            b"logo.version.val=12345678901",
            b"get logo.version.val",
            b"\xff",
        ] {
            let stream = [&[text, FF].concat()[..], &instr("page 3")].concat();
            assert_eq!(passed(213, &stream, &[]).0, stream, "{}", String::from_utf8_lossy(text));
            assert_eq!(passed(213, &stream, &vec![1; stream.len()]).0, stream, "{}, a byte at a time", String::from_utf8_lossy(text));
        }
        // the terminator broken off: not the instruction (FF FF and then something else)
        let broken = [&b"logo.version.val=101\xff\xffpage 3"[..], FF].concat();
        assert_eq!(passed(213, &broken, &[]).0, broken);
        // more FFs than a terminator: an empty instruction, then the version's
        let stream = [&b"\xff\xff\xff\xff\xff\xff"[..], &instr("logo.version.val=101")].concat();
        assert_eq!(passed(213, &stream, &[]).0, [&b"\xff\xff\xff\xff\xff\xff"[..], &instr("logo.version.val=213")].concat());
    }

    #[test]
    fn a_download_into_the_panel_passes_as_it_is() {
        // whmi-wri SIZE,BAUD,X: SIZE raw bytes follow - even ones that look like the version's instruction
        let data = [instr("logo.version.val=101"), vec![0xff, 0x00, 0x41], instr("logo.version.val=101")].concat();
        let head = instr(&format!("whmi-wri {},921600,0", data.len()));
        let stream = [head.clone(), data.clone(), instr("logo.version.val=101")].concat();
        let want = [head.clone(), data.clone(), instr("logo.version.val=213")].concat();
        assert_eq!(passed(213, &stream, &[]).0, want);
        assert_eq!(passed(213, &stream, &vec![7; stream.len() / 7 + 1]).0, want);
        let head2 = instr(&format!("whmi-wris {},921600,1", data.len()));
        assert_eq!(passed(213, &[head2.clone(), data.clone()].concat(), &[]).0, [head2, data.clone()].concat());
        // a download given up (nothing for RAW_GIVEN_UP): instructions again
        let mut r = Rewrite::new(213);
        let mut out = Vec::new();
        r.pass(&instr("whmi-wri 1000,921600,0"), Duration::ZERO, &mut out);
        r.pass(&[1, 2, 3], Duration::from_millis(50), &mut out);
        out.clear();
        r.pass(&instr("logo.version.val=101"), RAW_GIVEN_UP, &mut out);
        assert_eq!(out, instr("logo.version.val=213"));
    }

    #[test]
    fn the_setting_off_leaves_the_line_to_the_panel_alone() {
        let dir = std::env::temp_dir().join(format!("scribbler-serialscreen-version-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let board = Board::by_id("rk3328").unwrap();
        // the screen program's own version, from the panel's flash where it is there
        std::fs::write(dir.join(FLASH_FILE), [&[0u8; 100][..], &program_bytes(20105, "215")].concat()).unwrap();
        assert_eq!(program_version(&board, Some(&dir)), Some((20105, "flash")));
        assert_eq!(program_label(&board, Some(&dir)).as_deref(), Some("215"));
        assert_eq!(told(&board, &json!({}), &dir), Some(20105));
        assert_eq!(board_end(&board, &json!({}), &dir), TOLD_END);
        assert_eq!(told(&board, &json!({VERSION_KEY: 300}), &dir), Some(300));
        // off: no relay, the board's UART straight to the panel's line
        assert_eq!(told(&board, &json!({VERSION_KEY: "off"}), &dir), None);
        assert_eq!(board_end(&board, &json!({VERSION_KEY: "off"}), &dir), END);
        let s = version_status(&board, &json!({VERSION_KEY: "off", "screen": "off"}), &dir).unwrap();
        assert_eq!((s["told"].clone(), s["setting"].clone(), s["screen_off"].clone()), (Value::Null, json!("off"), json!(true)));
        // a board without a serial screen: nothing
        let pi = Board::by_id("rpi3").unwrap();
        assert_eq!(told(&pi, &json!({}), &dir), None);
        assert!(version_status(&pi, &json!({}), &dir).is_none());
        assert!(check_version(Some(&pi), &json!(213)).is_err());
        // the setting's values
        assert_eq!(check_version(Some(&board), &json!("off")).unwrap(), Some(json!("off")));
        assert_eq!(check_version(Some(&board), &json!("214")).unwrap(), Some(json!(214)));
        assert_eq!(check_version(Some(&board), &json!(101)).unwrap(), Some(json!(101)));
        assert_eq!(check_version(Some(&board), &json!("program")).unwrap(), None);
        assert_eq!(check_version(Some(&board), &Value::Null).unwrap(), None);
        assert!(check_version(Some(&board), &json!("-1")).is_err());
        assert!(check_version(Some(&board), &json!("abc")).is_err());
        assert!(check_version(Some(&board), &json!(VERSION_MAX + 1)).is_err());
        std::fs::remove_dir_all(&dir).ok();
    }

    /// A QIDI screen program's pieces as QD_Plus4_UI 2.1.3 has them: its notice's texts, and the test before it is hidden.
    fn program_bytes(expects: u32, label: &str) -> Vec<u8> {
        [
            &[0u8; 8][..],
            format!("UI:{label}\0\0\x01\x66\x01SOC:\0").as_bytes(),
            b"\x0b\0\0\0\x01\x4f\x05\0\0=\x01\x3f\0\0\0\x16\0\0\0\x09\0\x04\x01\x3f\0\0\0,\x03",
            &expects.to_le_bytes(),
            b",1,\x03\x38\0\0\0\x08\0\0\0\x09\x05\x04ver,0\x07\0\0\0\x09\x05\x04t6,0",
        ]
        .concat()
    }

    #[test]
    fn the_program_says_what_it_expects_and_what_it_calls_itself() {
        assert_eq!(expected_in(&program_bytes(20103, "213")), Some(20103));
        assert_eq!(label_in(&program_bytes(20103, "213")).as_deref(), Some("213"));
        assert_eq!(label_in(b"..UI:21x\0..UI:213\0SOC:").as_deref(), Some("213"));
        assert_eq!(label_in(b"UI:\0 UI:1234567\0"), None);
        assert_eq!(expected_in(b"\x09\x05\x04ver,0 without a test before it"), None);
        assert_eq!(expected_in(b"no program here"), None);
    }

    /// QIDI's own program, where it is on this computer (not in the repository): 20103, "213".
    #[test]
    fn qidis_program_expects_20103_where_it_is_here() {
        let Some(p) = program(&Board::by_id("rk3328").unwrap()) else { return };
        let bytes = std::fs::read(&p).unwrap();
        if label_in(&bytes).as_deref() == Some("213") {
            assert_eq!(expected_in(&bytes), Some(20103));
        }
    }

    #[cfg(unix)]
    #[test]
    fn the_relay_tells_the_screen_and_passes_the_rest_both_ways() {
        let dir = std::env::temp_dir().join(format!("scribbler-serialscreen-relay-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let (panel_end, told_end) = (Endpoint::Unix(dir.join("p.sock")), Endpoint::Unix(dir.join("t.sock")));
        let panel = panel_end.listen().unwrap();
        relay(told_end.clone(), panel_end, 213, dir.join(SEEN_FILE)).unwrap();
        let mut board = told_end.connect().unwrap();
        let mut screen = panel.accept().unwrap();
        board.set_timeout(Some(Duration::from_secs(5))).unwrap();
        screen.set_timeout(Some(Duration::from_secs(5))).unwrap();
        // the board's bytes in pieces, the version's instruction cut in the middle
        let sent = [instr("page 88"), instr("logo.version.val=101"), instr("page 3")].concat();
        let want = [instr("page 88"), instr("logo.version.val=213"), instr("page 3")].concat();
        for piece in sent.chunks(9) {
            board.write_all(piece).unwrap();
            std::thread::sleep(Duration::from_millis(5));
        }
        let mut got = vec![0u8; want.len()];
        screen.read_exact(&mut got).unwrap();
        assert_eq!(got, want);
        // the panel's answers back as they are
        screen.write_all(b"\x65\x03\x22\x01\xff\xff\xff").unwrap();
        let mut back = [0u8; 7];
        board.read_exact(&mut back).unwrap();
        assert_eq!(&back, b"\x65\x03\x22\x01\xff\xff\xff");
        // what it saw, written down
        let deadline = Instant::now() + Duration::from_secs(5);
        while !dir.join(SEEN_FILE).is_file() && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(20));
        }
        let seen: Value = serde_json::from_slice(&std::fs::read(dir.join(SEEN_FILE)).unwrap()).unwrap();
        assert_eq!((seen["said"].clone(), seen["told"].clone()), (json!(101), json!(213)));
        std::fs::remove_dir_all(&dir).ok();
    }
}
