//! Klipper's own API socket on the printer (klippy's `-a`, /tmp/klippy_uds on the KE), reached
//! through the printer's adb link: what Moonraker and Creality's service talk to. Here it is the way
//! to Klipper for a printer without a network, or where its network services do not pass a command
//! on - and FIRMWARE_RESTART ("Restart Klipper") tries Moonraker, Creality's service, then this.
//! Requests only: nothing on the printer is written.
use crate::machine::Machine;
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::io::{Read, Write};
use std::time::{Duration, Instant};

/// One request ({"method", "params"}) and Klipper's answer to it (its "result"), within `wait`.
/// None: Klipper took it and did not answer in time, or closed the socket (a restart answers so).
pub fn call(m: &Machine, method: &str, params: Value, wait: Duration) -> Result<Option<Value>> {
    let c = crate::adb::Connection::to(m).map_err(|e| anyhow!("the printer's adb link: {e:#}"))?;
    let mut s = crate::tools::open_klippy_socket(&c)
        .ok_or_else(|| anyhow!("Klipper's API socket does not open on the printer (is klippy running?)"))?;
    let id = (crate::tools::unix_now() * 1000.0) as u64 % 1_000_000_000;
    let mut req = json!({"id": id, "method": method, "params": params}).to_string().into_bytes();
    req.push(3);
    s.write_all(&req)?;
    let until = Instant::now() + wait;
    let mut got = Vec::new();
    let mut buf = [0u8; 8192];
    while Instant::now() < until {
        use crate::qmp::Stream;
        let _ = s.set_timeout(Some(until.saturating_duration_since(Instant::now()).max(Duration::from_millis(10))));
        let n = match s.read(&mut buf) {
            Ok(0) | Err(_) => return Ok(None),
            Ok(n) => n,
        };
        got.extend_from_slice(&buf[..n]);
        // (answers to others' subscriptions do not come on a socket of our own; one id is asked)
        while let Some(end) = got.iter().position(|b| *b == 3) {
            let msg: Vec<u8> = got.drain(..=end).collect();
            let Ok(v) = serde_json::from_slice::<Value>(&msg[..msg.len() - 1]) else { continue };
            if v["id"] != id {
                continue;
            }
            if let Some(e) = v.get("error") {
                bail!("Klipper: {}", e["message"].as_str().map(str::to_string).unwrap_or_else(|| e.to_string()));
            }
            return Ok(Some(v["result"].clone()));
        }
    }
    Ok(None)
}

/// G-code through the socket (gcode/script): {"via": "adb", "answer"}.
pub fn gcode(m: &Machine, script: &str, wait: Duration) -> Result<Value> {
    if script.trim().is_empty() {
        bail!("no command");
    }
    match call(m, "gcode/script", json!({"script": script}), wait)? {
        Some(_) => Ok(json!({"via": "adb", "answer": "ok"})),
        None => Ok(json!({"via": "adb", "answer": "sent; Klipper has not finished it yet"})),
    }
}

/// Klipper's state now, as `tools::look` has it.
fn state(m: &Machine) -> Option<String> {
    crate::tools::look(m).klippy
}

/// Whether Klipper went on to restart after a FIRMWARE_RESTART, seen within `within`: it left
/// the state it was in (`before`) for a restart's ("startup", or its socket gone), or came back
/// ready from a shutdown. A Klipper that noticed a lost chip meanwhile (ready to shutdown) is no sign.
fn restarted(m: &Machine, before: &Option<String>, within: Duration) -> bool {
    let began = Instant::now();
    while began.elapsed() < within {
        let now = state(m);
        let restarting = matches!(now.as_deref(), Some("startup") | Some("disconnected"));
        let back = now.as_deref() == Some("ready") && before.as_deref() != Some("ready");
        if restarting || back {
            return true;
        }
        std::thread::sleep(Duration::from_millis(300));
    }
    false
}

/// FIRMWARE_RESTART ("Restart Klipper": it brings back the chips Klipper lost) by the first way
/// that takes it: Moonraker (its /printer/firmware_restart), Creality's service (which answers
/// nothing, so it counts only once Klipper is seen restarting), the adb link to Klipper's socket
/// (gcode/firmware_restart). {"via": "moonraker" | "creality" | "adb", "answer", "tried": [what
/// failed before]}. Does not wait for Klipper to be ready again.
pub fn firmware_restart(m: &Machine) -> Result<Value> {
    let mut tried: Vec<String> = Vec::new();
    let before = state(m);
    let network = m.meta["settings"]["network"].as_str().unwrap_or("none");
    let port = m.meta["net_port"].as_u64().filter(|_| network != "none");
    if let Some(port) = port {
        let mk = crate::moonraker::Moonraker::at(port as u16 + 3);
        if mk.info(crate::services::WAIT).is_ok() {
            match mk.firmware_restart(Duration::from_secs(20)) {
                Ok(_) => return Ok(json!({"via": "moonraker", "answer": "ok", "tried": tried})),
                Err(e) => tried.push(format!("Moonraker: {e:#}")),
            }
        }
        match m.lan_via("gcode", "FIRMWARE_RESTART", "creality") {
            // (Klipper first waits for the moves it has queued: with a chip lost that can take a while; a second
            // FIRMWARE_RESTART meanwhile would only break into the first)
            Ok(_) if restarted(m, &before, Duration::from_secs(25)) => {
                return Ok(json!({"via": "creality", "answer": "ok", "tried": tried}));
            }
            Ok(_) => tried.push("Creality's service took it, and Klipper did not restart".into()),
            Err(e) => tried.push(format!("Creality's service: {e:#}")),
        }
    } else {
        tried.push("the printer has no network".into());
    }
    if !crate::adb::has(m) {
        bail!(
            "FIRMWARE_RESTART could not be sent: {}; and the printer has no adb link (Settings) to reach Klipper's socket.",
            tried.join("; ")
        );
    }
    match call(m, "gcode/firmware_restart", json!({}), Duration::from_secs(10)) {
        Ok(Some(_)) => Ok(json!({"via": "adb", "answer": "ok", "tried": tried})),
        Ok(None) if restarted(m, &before, Duration::from_secs(5)) => Ok(json!({"via": "adb", "answer": "ok", "tried": tried})),
        Ok(None) => bail!(
            "Klipper received FIRMWARE_RESTART (through the adb link) but hasn't acted on it: it is still busy with the print it was \
             running when it lost the chip. Switch the printer off and on again."
        ),
        Err(e) => bail!("FIRMWARE_RESTART could not be sent: {}; adb: {e:#}", tried.join("; ")),
    }
}
