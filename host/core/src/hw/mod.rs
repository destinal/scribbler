//! A printer's hardware: its **hardware file** (`machines/ID/hardware.json`, format 3: `netlist`) - its boards, the
//! parts plugged into them and the mechanics - over a **parts library** in the repository (host/core/parts/: chip
//! families, boards, part types, kits, printer templates; `library`). docs/hardware-file.md is the reference.
//!
//! The file is the only description of a printer's hardware. printer.cfg is read to make one once (`netlist::draft`,
//! `scribbler hw import`; a printer made by an earlier version is given its file at its next start:
//! `netlist::adopt`), and afterwards only checked against it (`netlist::lint`) and asked for what the firmware
//! sets (`netlist::bridge`). Nothing here writes a printer's printer.cfg.
//!
//! The earlier format 1 "machine file" and the description made from printer.cfg at every start (Legacy) are
//! retired (2026-12-08); `netlist::adopt` still knows a format 1 file by sight, to keep it beside the new one.

pub mod config_now;
pub mod library;
pub mod netlist;

/// The hardware file's name in a printer's directory (machine.json is the printer's record: name, model,
/// settings, attachments - not its hardware).
pub const FILE: &str = "hardware.json";

/// What a printer without a hardware file is told (no part of the program describes a printer from its
/// printer.cfg at a start any more).
pub fn no_file(id: &str) -> String {
    format!(
        "this printer has no hardware file ({FILE}) yet. It is given one at its next start, or now: scribbler hw {id} adopt \
         (from a printer.cfg by hand: scribbler hw import PRINTER.CFG model=MODEL --out FILE)"
    )
}

/// "PA5", "PJ12": a pin as a GD32/STM32/AT32 names it (port letter, number).
pub(crate) fn is_port_pin(pin: &str) -> bool {
    let b = pin.as_bytes();
    b.len() >= 3 && b.len() <= 4 && b[0] == b'P' && b[1].is_ascii_uppercase() && pin[2..].chars().all(|c| c.is_ascii_digit())
}

#[cfg(test)]
mod tests;
