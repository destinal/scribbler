//! `doctor`, `fetch` and `setup`: the first-run wizard's steps from a terminal - this computer's
//! checks, a model's firmware, and the whole way to a first printer (made from a golden printer
//! where the model has a recipe). `setup` is only a sequence of existing commands: it prints them.

use anyhow::{bail, Result};
use scribbler_core::{doctor, fetch, machine, making, recipe, snapshot};
use serde_json::Value;
use std::io::{BufRead, Write};

fn has(args: &[String], flag: &str) -> bool {
    args.iter().any(|a| a == flag)
}

fn value<'a>(args: &'a [String], flag: &str) -> Option<&'a str> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1)).map(String::as_str)
}

fn mb(b: u64) -> String {
    format!("{:.1} MB", b as f64 / 1e6)
}

/// `doctor [--json] [--quick] [--model M] [--offline]`: exits 1 on a warning, 2 on a stop.
pub fn doctor(args: &[String]) -> Result<()> {
    let o = doctor::Options {
        quick: has(args, "--quick"),
        offline: has(args, "--offline"),
        model: value(args, "--model").map(str::to_string),
        ..Default::default()
    };
    if !o.quick && !has(args, "--json") {
        eprintln!("Checking your computer (the timing test takes about 15 s; --quick skips it)");
    }
    let v = doctor::run(&o)?;
    if has(args, "--json") {
        println!("{}", serde_json::to_string_pretty(&v)?);
    } else {
        print!("{}", doctor::text_of(&v));
    }
    let code = v["exit"].as_i64().unwrap_or(0) as i32;
    if code != 0 {
        std::process::exit(code);
    }
    Ok(())
}

/// A firmware plan as lines.
fn plan_text(p: &Value) -> String {
    let mut s = format!(
        "Firmware for the {} (downloads are saved in {})\n",
        p["name"].as_str().unwrap_or("?"),
        p["folder"].as_str().unwrap_or("?")
    );
    for f in p["files"].as_array().into_iter().flatten() {
        s.push_str(&format!(
            "  {:<8} {}{}\n           {}\n           {}\n",
            f["role"].as_str().unwrap_or(""),
            f["file"].as_str().unwrap_or(""),
            f["size"].as_u64().map(|b| format!(" ({})", mb(b))).unwrap_or_default(),
            fetch::source_words(f),
            fetch::state_words(f),
        ));
        if let Some(u) = f["url"].as_str().filter(|_| f["fetch"] == true) {
            s.push_str(&format!("           {u}\n"));
        }
    }
    if let Some(w) = p["where"].as_str() {
        s.push_str(&format!("  where to get it: {w}\n"));
    }
    let n = p["fetch_bytes"].as_u64().unwrap_or(0);
    s.push_str(&if n > 0 { format!("To download: {}\n", mb(n)) } else { "Nothing to download\n".to_string() });
    if let Some(proxy) = p["proxy"].as_str() {
        s.push_str(&format!("Using the proxy {proxy}\n"));
    }
    s
}

/// `fetch MODEL [--dry-run]`: downloads the files a printer of MODEL is made from (what `create` would download).
pub fn fetch(args: &[String]) -> Result<()> {
    let Some(model) = args.get(1).filter(|a| !a.starts_with("--")) else { bail!("usage: fetch MODEL [--dry-run] (see scribbler models)") };
    let m = machine::model(model).ok_or_else(|| anyhow::anyhow!("unknown model {model} (see scribbler models --all)"))?;
    let p = fetch::plan(&m, true)?;
    print!("{}", plan_text(&p));
    if has(args, "--dry-run") {
        return Ok(());
    }
    if p["files"].as_array().into_iter().flatten().any(|f| f["role"] == "supplied" && f["local"].is_null()) {
        bail!(
            "the {} needs a firmware file you provide: {}",
            m["name"].as_str().unwrap_or(model),
            p["where"].as_str().unwrap_or("see the README")
        );
    }
    for f in fetch::fetch_model(&m, &|l| println!("{l}"))? {
        println!("Ready: {}", f.display());
    }
    Ok(())
}

fn ask(question: &str) -> Result<String> {
    print!("{question} ");
    std::io::stdout().flush()?;
    let mut line = String::new();
    if std::io::stdin().lock().read_line(&mut line)? == 0 {
        bail!("no answer (input ended); give the answers on the command line instead: setup MODEL --golden|--plain --yes");
    }
    Ok(line.trim().to_string())
}

fn minutes(s: f64) -> String {
    snapshot::say_duration(s)
}

/// `setup [MODEL] [--golden|--plain] [--name N] [--yes] [--no-speedups]`: this computer, a model,
/// its firmware, its golden printer (where it has a recipe) and a printer made from it; asking
/// where not told (--yes: asks nothing).
pub fn setup(args: &[String]) -> Result<()> {
    let yes = has(args, "--yes");
    if has(args, "--golden") && has(args, "--plain") {
        bail!("use --golden or --plain, not both");
    }
    let mut done: Vec<String> = Vec::new();
    // 1. this computer (quick: no timing test)
    let model_arg = args.get(1).filter(|a| !a.starts_with("--")).cloned();
    let check = doctor::run(&doctor::Options { quick: true, model: model_arg.clone(), ..Default::default() })?;
    let notes = check["checks"].as_array().map(|c| c.iter().filter(|x| x["level"] == "warn").count()).unwrap_or(0);
    match check["exit"].as_i64() {
        Some(2) => {
            print!("{}", doctor::text_of(&check));
            bail!("this computer can't run the printer (see the lines marked stop)");
        }
        Some(1) => println!("Your computer: ready, with {notes} warning{} (details: scribbler doctor)", if notes == 1 { "" } else { "s" }),
        _ => println!("Your computer: ready (timing not measured; scribbler doctor measures it)"),
    }
    done.push("scribbler doctor --quick".into());
    // 2. the printer
    let offers = making::offers();
    let list: Vec<&Value> = offers["models"].as_array().into_iter().flatten().filter(|m| m["state"] == "works").collect();
    let model = match model_arg {
        Some(m) => m,
        None if yes => bail!("which printer? Use setup MODEL ... (see scribbler models)"),
        None => {
            println!("Which printer? (scribbler models lists them all)");
            for (i, m) in list.iter().enumerate() {
                let fw = if m["can_fetch"] == true { "firmware downloaded from the maker" } else { "you provide the firmware" };
                let golden = match &m["recipe"] {
                    Value::Null => "no recipe yet".to_string(),
                    r => {
                        format!("golden {} {}", r["snapshot"].as_str().unwrap_or(""), r["time_s"].as_f64().map(minutes).unwrap_or_default())
                    }
                };
                println!("  {:>2} {:<26} {:<34} {golden}", i + 1, m["name"].as_str().unwrap_or(""), fw);
            }
            let a = ask(">")?;
            match a.parse::<usize>().ok().and_then(|n| n.checked_sub(1)).and_then(|n| list.get(n)) {
                Some(m) => m["id"].as_str().unwrap_or("").to_string(),
                None => a,
            }
        }
    };
    let offer = offers["models"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|m| m["id"] == model.as_str())
        .cloned()
        .ok_or_else(|| anyhow::anyhow!("{model}: not a printer scribbler can make (see scribbler models --all)"))?;
    let m = machine::model(&model).ok_or_else(|| anyhow::anyhow!("unknown model {model}"))?;
    let name_of = offer["name"].as_str().unwrap_or(&model).to_string();
    if check["model"].is_null() {
        let again = doctor::run(&doctor::Options { quick: true, offline: true, model: Some(model.clone()), ..Default::default() })?;
        if again["exit"] == 2 {
            print!("{}", doctor::text_of(&again));
            bail!("this computer can't run the {name_of} (see the lines marked stop)");
        }
    }
    // 3. its firmware
    let p = fetch::plan(&m, true)?;
    if p["files"].as_array().into_iter().flatten().any(|f| f["role"] == "supplied" && f["local"].is_null()) {
        print!("{}", plan_text(&p));
        bail!("the {name_of} needs a firmware file you provide: {}", p["where"].as_str().unwrap_or("see the README"));
    }
    for f in fetch::fetch_model(&m, &|l| println!("{l}"))? {
        println!("Firmware: {}", f.display());
    }
    done.push(format!("scribbler fetch {model}"));
    // 4. a golden printer by its recipe, or the printer alone
    let name = value(args, "--name").map(str::to_string).unwrap_or_else(|| format!("My {name_of}"));
    let r = &offer["recipe"];
    let golden = if r.is_null() {
        if has(args, "--golden") {
            bail!("the {name_of} has no recipe yet; --plain makes the printer, which then starts at its first-run setup screens");
        }
        false
    } else if has(args, "--golden") {
        true
    } else if has(args, "--plain") {
        false
    } else if yes {
        true
    } else {
        let a = ask(&format!(
            "Build the golden printer {} now (about {}; its window opens)? [Y/n]",
            r["snapshot"].as_str().unwrap_or(""),
            r["time_s"].as_f64().map(minutes).unwrap_or_else(|| "?".into())
        ))?;
        !a.to_ascii_lowercase().starts_with('n')
    };
    if golden {
        let rid = r["id"].as_str().unwrap_or("").to_string();
        let snap = r["snapshot"].as_str().unwrap_or("").to_string();
        if r["made"] == true {
            println!("Golden printer {snap}: already built, using it");
        } else {
            let no_speedups = has(args, "--no-speedups");
            if let Some(s) = r["speedups"].as_array().filter(|s| !s.is_empty()) {
                let words: Vec<String> = s.iter().map(|x| x["label"].as_str().unwrap_or("?").to_lowercase()).collect();
                println!(
                    "{}: {} while the recipe runs ({}); it's turned off again in the golden printer",
                    if no_speedups { "Not used" } else { "Less faithful" },
                    words.join(", "),
                    s[0]["line"].as_str().unwrap_or("")
                );
            }
            let o = recipe::Make {
                recipe: rid.clone(),
                model: Some(model.clone()),
                run: recipe::Options { show: true, no_speedups, ..Default::default() },
                ..Default::default()
            };
            recipe::make(&o, &|l| eprintln!("{l}"))?;
            println!("Golden printer {snap}: built");
            done.push(format!("scribbler golden make {rid} --model {model}{}", if no_speedups { " --no-speedups" } else { "" }));
        }
        let id = snapshot::create_from(&name, &snap, &serde_json::json!({}), &|l| println!("{l}"))?;
        println!("Printer \"{name}\" created from {snap}: {id}");
        done.push(format!("scribbler create \"{name}\" from={snap}"));
    } else {
        let id = machine::create_with(&name, &model, None, &serde_json::json!({}), &|l| println!("{l}"))?;
        scribbler_core::hw::netlist::adopt::at_create(&mut machine::Machine::open(&id)?, None, &|l| println!("{l}"))?;
        println!("Printer \"{name}\" created: {id} (it starts at its first-run setup screens)");
        done.push(format!("scribbler create \"{name}\" {model}"));
    }
    println!("# Same as: {}", done.join("; "));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_plan_in_lines() {
        let p = serde_json::json!({"name": "K1C", "folder": "/f", "fetch_bytes": 261_000_000u64, "proxy": null, "where": null,
            "files": [{"role": "update", "file": "u.img", "size": 130_539_786u64, "from": "From Creality's file server", "check": "size and MD5",
                       "local": null, "fetch": true, "url": "https://x/u.img"},
                      {"role": "adbd", "file": "nocry-adbd", "size": null, "from": "Included with scribbler", "check": "",
                       "local": "/p/nocry-adbd", "fetch": false, "url": null}]});
        let t = plan_text(&p);
        assert!(t.starts_with("Firmware for the K1C (downloads are saved in /f)\n"), "{t}");
        assert!(
            t.contains("  update   u.img (130.5 MB)\n           From Creality's file server · size and MD5 verified after download\n"),
            "{t}"
        );
        assert!(t.contains("to download\n           https://x/u.img\n"), "{t}");
        assert!(t.contains("Included with scribbler\n           nothing to download\n") && t.ends_with("To download: 261.0 MB\n"), "{t}");
    }
}
