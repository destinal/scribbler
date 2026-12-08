//! `scribbler hw import printer.cfg [fw.NAME=FILE] [chip.NAME=FAMILY] [board.NAME=PART] [--out FILE]` (F5): a draft
//! machine file from any printer's printer.cfg, what it could not know marked (scribbler_core::generic::import).
//! printer.cfg is only read; the draft goes to --out on this computer, or to the screen.

use anyhow::{bail, Result};
use serde_json::{json, Value};

pub const USAGE: &str = "hw import printer.cfg [fw.NAME=klipper.bin] [chip.NAME=FAMILY] [board.NAME=PART] [--out FILE]";

pub fn run(args: &[String]) -> Result<()> {
    let mut cfg = None;
    let mut out = None;
    let mut options = serde_json::Map::new();
    let mut i = 0;
    while i < args.len() {
        let a = &args[i];
        if a == "--out" {
            i += 1;
            out = Some(args.get(i).cloned().ok_or_else(|| anyhow::anyhow!("--out FILE"))?);
        } else if let Some((k, v)) = a.split_once('=').filter(|(k, _)| k.contains('.')) {
            options.insert(k.to_string(), json!(v));
        } else if cfg.is_none() && !a.starts_with('-') {
            cfg = Some(a.clone());
        } else {
            bail!("{USAGE}: not \"{a}\"");
        }
        i += 1;
    }
    let Some(cfg) = cfg else { bail!("{USAGE}") };
    let hw = scribbler_core::generic::import::draft(std::path::Path::new(&cfg), &Value::Object(options))?;
    let text = scribbler_core::jsonfmt::to_string(&hw);
    let undecided = hw["draft"]["undecided"].as_array().cloned().unwrap_or_default();
    match out {
        Some(file) => {
            std::fs::write(&file, &text).map_err(|e| anyhow::anyhow!("{file}: {e}"))?;
            eprintln!("{file}: a draft machine file made from {cfg} (printer.cfg was only read)");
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
