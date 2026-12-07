//! `scribbler chips ID history|use|forget`: the programs flashed into a printer's controller
//! chips, a history of each (scribbler_core::flashhist).

use anyhow::{bail, Result};
use scribbler_core::flashhist;
use scribbler_core::machine::Machine;

pub fn run(m: &Machine, args: &[String]) -> Result<()> {
    let json = args.iter().any(|a| a == "--json");
    let words: Vec<&String> = args.iter().filter(|a| *a != "--json" && *a != "--now").collect();
    // (the chips themselves - status, reset, power-cycle, boot: chipsview.rs; no word: the status)
    if words.first().is_none_or(|w| crate::chipsview::is(w)) {
        return crate::chipsview::run(m, &words, json);
    }
    match words.first().map(|s| s.as_str()).unwrap_or("history") {
        "history" => {
            let all = flashhist::summary(&m.dir);
            let list: Vec<&serde_json::Value> = all.as_array().into_iter().flatten().filter(|c| words.get(1).is_none_or(|w| c["chip"] == w.as_str())).collect();
            if json {
                println!("{}", serde_json::to_string_pretty(&list)?);
                return Ok(());
            }
            if list.is_empty() {
                match words.get(1) {
                    Some(c) => println!("chip \"{c}\": no history (not flashed since the printer was made)"),
                    None => println!("no chip of this printer has been flashed since it was made (a history begins at the first flash)"),
                }
                return Ok(());
            }
            for c in list {
                println!("chip \"{}\": {} version(s); the newest is what it runs ({})", c["chip"].as_str().unwrap_or(""), c["versions"],
                         m.dir.join(scribbler_core::runner::CHIP_FLASH).join(flashhist::HISTORY).join(c["chip"].as_str().unwrap_or("")).display());
                for e in c["entries"].as_array().into_iter().flatten() {
                    let reports = e["reports"].as_str().filter(|r| Some(*r) != e["label"].as_str()).map(|r| format!(" [{r}]")).unwrap_or_default();
                    println!("  {} {:<32} {}  {}  {:>7} bytes  sha256 {}  {}{}{}{}",
                             if e["current"] == true { "*" } else { " " }, e["stamp"].as_str().unwrap_or(""), e["date"].as_str().unwrap_or(""),
                             e["how"].as_str().unwrap_or(""), e["size"], e["sha256"].as_str().map_or("", |s| &s[..12]), e["label"].as_str().unwrap_or(""), reports,
                             e["ref"].as_str().map(|r| format!(" (the package's {r})")).unwrap_or_default(),
                             if e["gone"] == true { " - GONE: its file is missing or changed" } else { "" });
                }
            }
        }
        "use" => {
            let (Some(chip), Some(which)) = (words.get(1), words.get(2)) else { bail!("chips ID use CHIP STAMP|factory") };
            // (--now: in place while the printer runs, where the chip can - chipsview.rs)
            println!("{}", scribbler_core::chipsview::use_program(m, chip, which, args.iter().any(|a| a == "--now"))?);
        }
        "use-file" => {
            let (Some(chip), Some(file)) = (words.get(1), words.get(2)) else { bail!("chips ID use-file CHIP FILE [--now]") };
            // (a program file not in the history, written into the chip's flash as a programmer on its debug pins would)
            println!("{}", scribbler_core::chipsview::use_file(m, chip, std::path::Path::new(file.as_str()), args.iter().any(|a| a == "--now"))?);
        }
        "forget" => {
            let (Some(chip), true) = (words.get(1), words.len() > 2) else { bail!("chips ID forget CHIP STAMP...|old") };
            let which: Vec<String> = words[2..].iter().map(|s| s.to_string()).collect();
            let gone = flashhist::forget_on(m, chip, &which)?;
            println!("forgotten: {}", if gone.is_empty() { "nothing".to_string() } else { gone.join(", ") });
        }
        w => bail!("chips ID [status [CHIP]] [--json] | reset CHIP | power-cycle CHIP | boot CHIP | history [CHIP] [--json] | use CHIP STAMP|factory [--now] | use-file CHIP FILE [--now] | forget CHIP STAMP...|old (not \"{w}\")"),
    }
    Ok(())
}
