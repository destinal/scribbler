//! `scribbler chips ID [status] [--json] | reset CHIP | power-cycle CHIP [--off-ms N] | boot CHIP | debug CHIP ...`:
//! a printer's controller chips one by one, and a hand's actions at their boards
//! (scribbler_core::chipsview). The programs flashed into them: chips.rs.

use anyhow::{bail, Result};
use scribbler_core::machine::Machine;
use scribbler_core::{chipdebug, chipsview};

/// Whether `word` is one of this file's.
pub fn is(word: &str) -> bool {
    matches!(word, "status" | "reset" | "power-cycle" | "boot" | "boot-loader" | "debug")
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
        // a debugger on a chip (scribbler_core::chipdebug): QEMU's gdb server on 127.0.0.1, added live
        "debug" => {
            let rest: Vec<&str> = words[1..].iter().map(|s| s.as_str()).collect();
            let said = match chipdebug::Ask::parse(&rest)? {
                None => {
                    let l = chipdebug::list(m);
                    if l.is_empty() {
                        println!("no chip is being debugged ({})", chipdebug::USAGE);
                    }
                    for line in l {
                        println!("{line}");
                    }
                    return Ok(());
                }
                Some(a) if a.off => chipdebug::off(m, &a.chip)?,
                Some(a) => chipdebug::on(m, &a)?,
            };
            if json {
                println!("{}", serde_json::to_string_pretty(&said)?);
            } else {
                for l in said["lines"].as_array().into_iter().flatten() {
                    println!("{}", l.as_str().unwrap_or(""));
                }
            }
        }
        w => bail!(
            "chips ID [status [CHIP]] [--json] | reset CHIP | power-cycle CHIP [--off-ms N] | boot CHIP | {} (not \"{w}\")",
            chipdebug::USAGE
        ),
    }
    Ok(())
}
