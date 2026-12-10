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
//! The setting screen=off leaves the panel out (the line then goes nowhere, as before there was a
//! panel): it saves the host core the panel's processor takes, as its firmware never rests.

use crate::board::Board;
use crate::qmp::Endpoints;
use std::ffi::OsString;
use std::path::{Path, PathBuf};

/// The panel's line, as the board's emulator and the panel's see it.
pub const END: &str = "screen";
/// The panel's QMP socket (the printer's start waits for it).
pub const QMP: &str = "screen-qmp";
/// The panel's serial flash, kept between starts in the printer's directory.
pub const FLASH_FILE: &str = "screen-flash.bin";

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
    if settings["screen"].as_str() == Some("off") {
        return None;
    }
    (dir.join(FLASH_FILE).is_file() || program(board).is_some()).then_some(uart)
}

/// Why a start goes without the panel although the board has one (said at the start), or None.
pub fn missing(board: &Board, settings: &serde_json::Value, dir: &Path) -> Option<String> {
    let (_, _, names) = board.serial_screen()?;
    if settings["screen"].as_str() == Some("off") || uart(board, settings, dir).is_some() {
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
    let mut a: Vec<OsString> = Vec::new();
    // (its clock is its count of instructions, about a real panel's speed: when this computer is busy the panel and its line
    // slow down together, instead of the line outrunning the panel - its firmware answers that with "buffer overflow")
    for s in [
        "-display",
        "none",
        "-icount",
        "shift=2,sleep=on,align=on",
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
        // a board without one
        assert_eq!(uart(&Board::by_id("rpi3").unwrap(), &json!({}), &dir), None);
        std::fs::remove_dir_all(&dir).ok();
    }
}
