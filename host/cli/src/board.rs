//! `scribbler board ID [CHIP] [--socket PATH | --port N]`, `scribbler board ID stop`: one chip of a
//! printer running by itself, its serial line served for a Klipper host of the user's own
//! (`runner::alone`).

use anyhow::{bail, Result};
use scribbler_core::machine::Machine;
use scribbler_core::qmp::Endpoint;
use scribbler_core::runner::alone;

const WORDS: &str = "board ID [CHIP] [--socket PATH | --port N] | board ID stop";

/// What was asked: the chip (None: the first) and where its line is served (None: the default).
fn asked(rest: &[String]) -> Result<(Option<&str>, Option<Endpoint>)> {
    let (mut chip, mut listen) = (None, None);
    let mut i = 0;
    while i < rest.len() {
        let value = || rest.get(i + 1).map(String::as_str);
        match rest[i].as_str() {
            "--socket" | "--port" if listen.is_some() => bail!("--socket or --port, not both ({WORDS})"),
            "--socket" => {
                let Some(p) = value() else { bail!("--socket PATH: the path of the socket to serve the line on") };
                if cfg!(windows) {
                    bail!("Unix sockets aren't available on Windows: use --port N");
                }
                listen = Some(Endpoint::Unix(std::path::absolute(p)?));
                i += 2;
            }
            "--port" => {
                let Some(p) = value().and_then(|p| p.parse::<u16>().ok()).filter(|p| *p > 0) else {
                    bail!("--port N: a port number from 1 to 65535")
                };
                listen = Some(Endpoint::Tcp(p));
                i += 2;
            }
            a if a.starts_with('-') => bail!("unknown option {a} ({WORDS})"),
            a if chip.is_none() => {
                chip = Some(a);
                i += 1;
            }
            a => bail!("one chip at a time, not \"{a}\" too ({WORDS})"),
        }
    }
    Ok((chip, listen))
}

pub fn board(m: &Machine, rest: &[String]) -> Result<()> {
    if rest.first().map(String::as_str) == Some("stop") {
        if rest.len() > 1 {
            bail!("{WORDS}");
        }
        if alone::stop(m)? {
            println!("stopped");
        } else {
            println!("no chip of {} is running by itself", m.id);
        }
        return Ok(());
    }
    let (chip, listen) = asked(rest)?;
    let s = alone::start(m, chip, listen)?;
    let how = match (s["via"].as_str(), s["usb_device"].as_str()) {
        (Some("usb"), Some(d)) => format!(", on USB as {d}"),
        _ => String::new(),
    };
    println!(
        "Chip \"{}\" of {} is running by itself ({}{how}).",
        s["chip"].as_str().unwrap_or("?"),
        m.id,
        s["kind"].as_str().unwrap_or("?")
    );
    println!("Its serial line: {}", s["line"].as_str().unwrap_or("?"));
    println!("Stop it with: scribbler board {} stop", m.id);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn words(s: &str) -> Vec<String> {
        s.split_whitespace().map(str::to_string).collect()
    }

    #[test]
    fn the_chip_and_where_its_line_goes() {
        assert_eq!(asked(&words("")).unwrap(), (None, None));
        assert_eq!(asked(&words("toolhead --port 7700")).unwrap(), (Some("toolhead"), Some(Endpoint::Tcp(7700))));
        if cfg!(unix) {
            assert_eq!(asked(&words("--socket /tmp/x.sock")).unwrap(), (None, Some(Endpoint::Unix("/tmp/x.sock".into()))));
            assert!(asked(&words("--socket /tmp/x.sock --port 7700")).unwrap_err().to_string().contains("not both"));
        }
        for bad in ["--port", "--port 0", "--port x", "--speed 3", "mcu extra"] {
            assert!(asked(&words(bad)).is_err(), "{bad}");
        }
    }
}
