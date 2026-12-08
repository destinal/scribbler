//! `scribbler hw import printer.cfg [model=ID] [fw=FOLDER] [fw.CHIP=klipper.bin] [chip.CHIP=FAMILY] [board.CHIP=BOARD]
//! [title=TEXT] [--out FILE]`: a draft hardware file (format 3) from a printer's printer.cfg, with what the import was
//! unsure of marked and listed (scribbler_core::hw::netlist::draft). printer.cfg is only read; the draft goes to
//! --out on this computer, or to the screen.

use anyhow::{bail, Result};

pub const USAGE: &str =
    "hw import printer.cfg [model=ID] [fw=FOLDER] [fw.CHIP=klipper.bin] [chip.CHIP=FAMILY] [board.CHIP=BOARD] [title=TEXT] [--out FILE]";

pub fn run(args: &[String]) -> Result<()> {
    let mut cfg = None;
    let mut out = None;
    let mut pairs: Vec<(String, String)> = Vec::new();
    let mut i = 0;
    while i < args.len() {
        let a = &args[i];
        if a == "--out" {
            i += 1;
            out = Some(args.get(i).cloned().ok_or_else(|| anyhow::anyhow!("--out needs a file name"))?);
        } else if a == "--format" {
            i += 1;
            match args.get(i).map(String::as_str) {
                Some("3") => {}
                Some("1") => bail!("--format 1: the older machine file (format 1) is retired. Leave --format out: the import makes a hardware file (format 3), which is what a printer runs from"),
                other => bail!("--format: the import makes the hardware file (format 3) only, not {}", other.unwrap_or("nothing")),
            }
        } else if let Some((k, v)) = a.split_once('=').filter(|(k, _)| !k.starts_with('-') && !std::path::Path::new(a).is_file()) {
            pairs.push((k.to_string(), v.to_string()));
        } else if cfg.is_none() && !a.starts_with('-') {
            cfg = Some(a.clone());
        } else {
            bail!("{USAGE}: not \"{a}\"");
        }
        i += 1;
    }
    let Some(cfg) = cfg else { bail!("{USAGE}") };
    let options = scribbler_core::hw::netlist::draft::Options::from_pairs(&pairs)?;
    let draft = scribbler_core::hw::netlist::draft::draft(std::path::Path::new(&cfg), &options)?;
    match &out {
        Some(file) => {
            std::fs::write(file, &draft.text).map_err(|e| anyhow::anyhow!("{file}: {e}"))?;
            eprintln!("{file}: a draft hardware file made from {cfg} (printer.cfg was only read)");
        }
        None => print!("{}", draft.text),
    }
    for line in &draft.said {
        eprintln!("  {line}");
    }
    Ok(())
}
