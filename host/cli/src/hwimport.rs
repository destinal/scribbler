//! `scribbler hw import printer.cfg [model=ID] [fw=FOLDER] [fw.CHIP=klipper.bin] [chip.CHIP=FAMILY] [board.CHIP=BOARD]
//! [title=TEXT] [--out FILE] [--format 1]`: a draft hardware file (format 3) from a printer's printer.cfg, with what
//! the import was unsure of marked and listed (scribbler_core::hw::netlist::draft). printer.cfg is only read; the
//! draft goes to --out on this computer, or to the screen. `--format 1` makes the older machine file instead
//! (scribbler_core::generic::import), until that format is retired.

use anyhow::{bail, Result};
use serde_json::{json, Value};

pub const USAGE: &str = "hw import printer.cfg [model=ID] [fw=FOLDER] [fw.CHIP=klipper.bin] [chip.CHIP=FAMILY] [board.CHIP=BOARD] [title=TEXT] [--out FILE] [--format 1]";

pub fn run(args: &[String]) -> Result<()> {
    let mut cfg = None;
    let mut out = None;
    let mut format = 3;
    let mut pairs: Vec<(String, String)> = Vec::new();
    let mut i = 0;
    while i < args.len() {
        let a = &args[i];
        if a == "--out" {
            i += 1;
            out = Some(args.get(i).cloned().ok_or_else(|| anyhow::anyhow!("--out needs a file name"))?);
        } else if a == "--format" {
            i += 1;
            format = match args.get(i).map(String::as_str) {
                Some("1") => 1,
                Some("3") => 3,
                other => bail!(
                    "--format is 3 (the hardware file, the default) or 1 (the older machine file), not {}",
                    other.unwrap_or("nothing")
                ),
            };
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
    if format == 1 {
        return format1(&cfg, &pairs, out);
    }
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

/// The older machine file (format 1), as before.
fn format1(cfg: &str, pairs: &[(String, String)], out: Option<String>) -> Result<()> {
    let mut options = serde_json::Map::new();
    for (k, v) in pairs {
        if !k.contains('.') {
            bail!("{k}=: with --format 1 the options are fw.CHIP=klipper.bin, chip.CHIP=FAMILY and board.CHIP=BOARD");
        }
        options.insert(k.clone(), json!(v));
    }
    let hw = scribbler_core::generic::import::draft(std::path::Path::new(cfg), &Value::Object(options))?;
    let text = scribbler_core::jsonfmt::to_string(&hw);
    let undecided = hw["draft"]["undecided"].as_array().cloned().unwrap_or_default();
    match out {
        Some(file) => {
            std::fs::write(&file, &text).map_err(|e| anyhow::anyhow!("{file}: {e}"))?;
            eprintln!("{file}: a draft machine file (format 1) made from {cfg} (printer.cfg was only read)");
        }
        None => print!("{text}"),
    }
    if !undecided.is_empty() {
        eprintln!("undecided ({}):", undecided.len());
        for u in &undecided {
            eprintln!("  {}: {}", u["at"].as_str().unwrap_or(""), u["what"].as_str().unwrap_or(""));
        }
    }
    Ok(())
}
