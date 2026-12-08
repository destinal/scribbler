//! `scribbler fault ID ...`: faults on the printer's parts (scribbler_core::faults).

use anyhow::{bail, Result};
use scribbler_core::faults;
use scribbler_core::machine::Machine;
use serde_json::Value;
use std::path::Path;

fn show(v: &Value) {
    println!("{}", serde_json::to_string_pretty(v).unwrap_or_default());
}

/// The value after a flag: `--at layer=5`.
fn flag<'a>(args: &'a [String], name: &str) -> Option<&'a str> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).map(String::as_str)
}

/// Flags without a value.
const SWITCHES: [&str; 2] = ["--no-snapshot", "--json"];

/// The words of `set`: those that are not flags or their values.
fn words(args: &[String]) -> Vec<String> {
    let mut out = Vec::new();
    let mut skip = false;
    for a in args {
        if skip {
            skip = false;
            continue;
        }
        if SWITCHES.contains(&a.as_str()) {
            continue;
        }
        if a.starts_with("--") {
            skip = true;
            continue;
        }
        out.push(a.clone());
    }
    out
}

fn list_text(v: &Value) {
    let mut group = "";
    for p in v["parts"].as_array().into_iter().flatten() {
        let g = p["group"].as_str().unwrap_or("");
        if g != group {
            println!("{g}");
            group = g;
        }
        let kinds: Vec<String> = p["kinds"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|k| {
                let params: Vec<String> = k["params"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .map(|q| {
                        let d = q["default"].as_f64().unwrap_or(0.0);
                        let u = match q["unit"].as_str().unwrap_or("") {
                            "pct" => "%",
                            "mm/s2" | "n" => "",
                            u => u,
                        };
                        format!("{d}{u}")
                    })
                    .collect();
                let sep = if k["id"] == "slip" { "@" } else { "/" };
                if params.is_empty() {
                    k["id"].as_str().unwrap_or("").to_string()
                } else {
                    format!("{}:{}", k["id"].as_str().unwrap_or(""), params.join(sep))
                }
            })
            .collect();
        println!("  {:<22} {:<34} {}", p["name"].as_str().unwrap_or(""), p["label"].as_str().unwrap_or(""), kinds.join(" | "));
        println!("  {:<22} {}", "", p["footnote"].as_str().unwrap_or(""));
    }
}

pub fn run(m: &Machine, args: &[String]) -> Result<()> {
    let op = args.first().map(String::as_str).unwrap_or("status");
    let rest = &args[1.min(args.len())..];
    match op {
        "list" => {
            let v = faults::list(m);
            if rest.iter().any(|a| a == "--json") {
                show(&v);
            } else {
                list_text(&v);
            }
        }
        "set" => {
            let w = words(rest);
            if w.is_empty() {
                bail!("fault ID set PART=KIND[:NUMBERS] [--at WHEN] [--for TIME] [--seed N] [--no-snapshot] (see fault ID list for the parts and their faults)");
            }
            let seed = match flag(rest, "--seed") {
                Some(s) => Some(s.parse::<u32>().map_err(|_| anyhow::anyhow!("--seed N"))?),
                None => None,
            };
            // (damaged data: a snapshot of the printer first, unless --no-snapshot)
            let o = faults::Options { snapshot: !rest.iter().any(|a| a == "--no-snapshot") };
            for word in w {
                let r = faults::set_with(m, &word, flag(rest, "--at").unwrap_or("now"), flag(rest, "--for").unwrap_or(""), seed, "cli", &o)?;
                show(&r);
            }
        }
        "clear" => show(&faults::clear(m, rest.first().map(String::as_str).unwrap_or("all"), "cli")?),
        "status" => show(&faults::status(m)),
        "log" => {
            let t = std::fs::read_to_string(m.run_dir().join(faults::LOG)).unwrap_or_default();
            print!("{t}");
        }
        "plan" => {
            let Some(file) = rest.first() else { bail!("fault ID plan FILE.json [--check]") };
            let path = if Path::new(file).exists() { Path::new(file).to_path_buf() } else { m.dir.join(faults::PLANS).join(file) };
            let list = faults::plan_read(&path)?;
            if rest.iter().any(|a| a == "--check") {
                faults::plan_check(&faults::parts_of(m), &list)?;
                println!("{}: {} step(s), all valid for this printer", path.display(), list.len());
            } else {
                show(&Value::Array(faults::plan_run(m, &list, "plan")?));
            }
        }
        "plans" => {
            for p in faults::plans(m) {
                println!("{}", p.display());
            }
        }
        "power-back" => {
            // a power cut's "back on after": a start of its own, after the time
            let secs: f64 = rest.first().and_then(|s| s.parse().ok()).unwrap_or(10.0);
            std::thread::sleep(std::time::Duration::from_secs_f64(secs.max(0.0)));
            if let Some(note) = Machine::open(&m.id)?.start()? {
                println!("{note}");
            }
        }
        _ => bail!("fault ID list [--json] | set PART=KIND[:NUMBERS] [--at WHEN] [--for TIME] [--seed N] [--no-snapshot] | clear [all|N|PART] | status | log | plan FILE [--check] | plans"),
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_words_are_those_before_the_flags() {
        let a: Vec<String> =
            ["nozzle_thermistor=open", "--at", "layer=5", "bed_heater=dead", "--no-snapshot", "storage=damaged", "--for", "10s"]
                .iter()
                .map(|s| s.to_string())
                .collect();
        assert_eq!(words(&a), vec!["nozzle_thermistor=open".to_string(), "bed_heater=dead".to_string(), "storage=damaged".to_string()]);
        assert_eq!(flag(&a, "--at"), Some("layer=5"));
        assert_eq!(flag(&a, "--seed"), None);
    }
}
