//! `scribbler chips ID [status] [--json] | reset CHIP | power-cycle CHIP [--off-ms N] | boot CHIP`:
//! a printer's controller chips one by one, and a hand's actions at their boards
//! (scribbler_core::chipsview). The programs flashed into them: chips.rs.

use anyhow::{bail, Result};
use scribbler_core::chipsview;
use scribbler_core::machine::Machine;

/// Whether `word` is one of this file's.
pub fn is(word: &str) -> bool {
    matches!(word, "status" | "reset" | "power-cycle" | "boot" | "boot-loader")
}

pub fn run(m: &Machine, words: &[&String], json: bool) -> Result<()> {
    let chip = || {
        words
            .get(1)
            .map(|s| s.as_str())
            .ok_or_else(|| anyhow::anyhow!("which chip? ({})", scribbler_core::simchips::names(&m.desc()).join(", ")))
    };
    match words.first().map(|s| s.as_str()).unwrap_or("status") {
        "status" => {
            let s = chipsview::status(m);
            if json {
                println!("{}", serde_json::to_string_pretty(&s)?);
            } else if s["chips"].as_array().is_none_or(|c| c.is_empty()) {
                println!("this printer has no controller chips that are emulated");
            } else {
                print!("{}", chipsview::text(&s, words.get(1).map(|s| s.as_str())));
            }
        }
        "reset" => println!("{}", chipsview::reset(m, chip()?)?),
        "power-cycle" => {
            let off = words
                .iter()
                .position(|w| *w == "--off-ms")
                .and_then(|i| words.get(i + 1))
                .and_then(|n| n.parse::<u64>().ok())
                .unwrap_or(1000);
            println!("{}", chipsview::power_cycle(m, chip()?, std::time::Duration::from_millis(off))?);
        }
        "boot" | "boot-loader" => println!("{}", chipsview::boot_loader(m, chip()?)?),
        w => bail!("chips ID [status [CHIP]] [--json] | reset CHIP | power-cycle CHIP [--off-ms N] | boot CHIP (not \"{w}\")"),
    }
    Ok(())
}
