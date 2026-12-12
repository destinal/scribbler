//! One controller chip of a printer run by itself (`scribbler board ID [CHIP]`): the printer's
//! computer and its other chips stay off, and the chip's serial line is served to a Klipper host of
//! the user's own (a host being developed, a test bench) on a Unix socket or a local TCP port.
//!
//! The chip runs as the printer has it (simulated or emulated: the hardware file's choice), from the
//! printer's own description, in a folder beside its run folder; the simulated axes start where the
//! printer's do. Its line:
//! - a chip whose line to the board is a UART: its bytes, passed on as they are;
//! - a simulated chip whose line is USB only by the name Klipper gives it (the generic boards' STM32F4
//!   and G0 families): moved to a UART in the description, so its bytes come as they are too;
//! - otherwise a USB cable (an emulated chip whose firmware speaks USB, the families that are always
//!   on USB): scribbler is the computer at the other end of the cable (`ucl_host`), enumerates the
//!   chip's device and passes on what goes over its serial data endpoints - what a host would read
//!   from /dev/ttyACM0.
//!
//! It is a process of its own (`scribbler board-run ID`, started detached) that holds board.lock in
//! the printer's folder while it lives and keeps its state in board.json beside it. One client at a
//! time: a new connection takes over the line. Part of runner.rs (`mod alone`).

use super::*;
use crate::qmp::{Endpoint, Listener};
use serde_json::json;
use std::collections::VecDeque;
use std::path::PathBuf;
use std::sync::mpsc;

/// In the printer's folder: what was asked and, once it runs, the state (board.json); the lock its
/// process holds while it lives; its log; the word to stop.
const STATE: &str = "board.json";
const LOCK: &str = "board.lock";
const LOG: &str = "board.log";
const STOP_FILE: &str = "board.stop";

/// Where a TCP port is given from when none is asked for (on Windows, which has no Unix sockets).
const PORT_FROM: u64 = 7650;

/// How long a start waits for the chip to be ready (an emulated chip on USB: until it is enumerated).
const START_LIMIT: Duration = Duration::from_secs(90);

/// The folder the chip's emulator runs in: beside the printer's run folder, as short a path (its
/// sockets' names must stay short).
pub fn dir(m: &Machine) -> PathBuf {
    let run = m.run_dir();
    let name = format!("{}-board", run.file_name().unwrap_or_default().to_string_lossy());
    run.with_file_name(name)
}

/// The board's state while it runs: chip, kind, line, pid ...; None when no chip of this printer runs alone.
pub fn state(m: &Machine) -> Option<Value> {
    if !lock_held(&m.dir.join(LOCK)) {
        return None;
    }
    std::fs::read(m.dir.join(STATE)).ok().and_then(|b| serde_json::from_slice(&b).ok())
}

/// How a chip's line is reached: as bytes (a UART), or through its USB device.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Via {
    Uart,
    Usb,
}

/// The families whose line the emulator always makes a USB cable (printer_boards.c's stm32[], the AT32F415, the RP2040
/// unless its "serial" is a UART).
const USB_ONLY: &[&str] = &["stm32f103", "at32f415", "rp2040"];

/// The generic boards' families: their line is USB or a UART as the chip's "serial" says (generic_chips.c.inc, gen_on_usb).
const BY_NAME: &[&str] = &["stm32f446", "stm32g0b1", "stm32f401"];

/// How the chip of this description entry is reached when it runs alone; a simulated chip that is on
/// USB only by its name is moved to a UART (its "serial" changed). Chips on a CAN bus are refused.
pub fn line(entry: &mut Value, simulated: bool) -> Result<Via> {
    let name = entry["name"].as_str().unwrap_or("mcu").to_string();
    if crate::simchips::on_can(entry) {
        bail!("chip \"{name}\" is on a CAN bus: only a chip on a serial line or USB can run by itself");
    }
    let family = entry["family"].as_str().unwrap_or("");
    let serial = entry["serial"].as_str().unwrap_or("");
    // (an RP2040 whose line is its UART0 - an SKR Pico on a Raspberry Pi's header - as printer_boards.c wires it)
    let wired = family == "rp2040" && (serial.starts_with("/dev/ttyS") || serial.starts_with("/dev/ttyAMA"));
    if USB_ONLY.contains(&family) && !wired {
        return Ok(Via::Usb);
    }
    let usb_name = serial.starts_with("/dev/serial/by-id/usb-") || serial.starts_with("/dev/ttyACM");
    if BY_NAME.contains(&family) && usb_name && entry["canbus_uuid"].as_str().is_none_or(str::is_empty) {
        if !simulated {
            return Ok(Via::Usb);
        }
        entry["serial"] = json!("/dev/ttyS0");
    }
    Ok(Via::Uart)
}

/// An endpoint as the user connects to it: "unix:PATH", "tcp:127.0.0.1:PORT".
pub fn said(e: &Endpoint) -> String {
    match e {
        Endpoint::Unix(p) => format!("unix:{}", p.display()),
        Endpoint::Tcp(port) => format!("tcp:127.0.0.1:{port}"),
    }
}

fn to_json(e: &Endpoint) -> Value {
    match e {
        Endpoint::Unix(p) => json!({"unix": p}),
        Endpoint::Tcp(port) => json!({"tcp": port}),
    }
}

fn from_json(v: &Value) -> Option<Endpoint> {
    if let Some(p) = v["unix"].as_str() {
        return Some(Endpoint::Unix(PathBuf::from(p)));
    }
    v["tcp"].as_u64().and_then(|p| u16::try_from(p).ok()).map(Endpoint::Tcp)
}

/// Starts the chip `chip` of the printer (None: its first) by itself, its line served on `listen`
/// (None: a socket in its folder; on Windows a free port from `PORT_FROM`). Waits until it is ready;
/// its state.
pub fn start(m: &Machine, chip: Option<&str>, listen: Option<Endpoint>) -> Result<Value> {
    if m.running() {
        bail!("{} is switched on: a chip runs by itself only while the printer is off (scribbler stop {})", m.id, m.id);
    }
    if let Some(s) = state(m) {
        bail!(
            "chip \"{}\" of {} is running by itself already, on {} (scribbler board {} stop)",
            s["chip"].as_str().unwrap_or("?"),
            m.id,
            s["line"].as_str().unwrap_or("?"),
            m.id
        );
    }
    if let Err(e) = m.prepare() {
        eprintln!("the printer's description could not be rebuilt ({e:#}): continuing with the existing one");
    }
    let names = m.chip_names();
    let chip = match chip {
        Some(c) if names.iter().any(|n| n == c) => c.to_string(),
        Some(c) => bail!("{} has no chip \"{c}\": its chips are {}", m.id, names.join(", ")),
        None => names.first().cloned().ok_or_else(|| anyhow!("{} has no controller chips", m.id))?,
    };
    let listen = match listen {
        Some(e) => e,
        None if cfg!(unix) => Endpoint::Unix(dir(m).join("serial.sock")),
        None => Endpoint::Tcp(crate::ports::first_from(PORT_FROM, &[], &crate::ports::free_now) as u16),
    };
    if let Endpoint::Tcp(p) = listen {
        if !crate::ports::free_now(p) {
            bail!("port {p} is in use: choose another with --port");
        }
    }
    let _ = std::fs::remove_file(m.dir.join(STOP_FILE));
    std::fs::write(m.dir.join(STATE), serde_json::to_vec_pretty(&json!({"chip": chip, "listen": to_json(&listen)}))?)?;
    let log_path = m.dir.join(LOG);
    let log = File::create(&log_path)?;
    let mut cmd = crate::detach::command(&crate::paths::cli(), &["board-run", &m.id], &format!("scribbler board {}", m.id));
    cmd.stdin(Stdio::null()).stdout(log.try_clone()?).stderr(log).current_dir(&m.dir).env_remove("SCRIBBLER_TIED");
    let mut child = crate::detach::spawn(&mut cmd).with_context(|| format!("starting {}", crate::paths::cli().display()))?;
    let until = Instant::now() + START_LIMIT;
    let why = || {
        let text = std::fs::read_to_string(&log_path).unwrap_or_default();
        text.lines().rev().find(|l| !l.trim().is_empty()).unwrap_or("no reason given").trim().to_string()
    };
    loop {
        if let Some(s) = state(m).filter(|s| s["ready"] == true) {
            return Ok(s);
        }
        if child.try_wait()?.is_some() && state(m).is_none() {
            bail!("the chip did not start: {}", why());
        }
        if Instant::now() > until {
            let _ = stop(m);
            bail!("the chip was not ready after {} s: {}", START_LIMIT.as_secs(), why());
        }
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// Stops the chip running alone: asked to stop, then its process ended by its number if it is
/// still there after a few seconds. False: none was running.
pub fn stop(m: &Machine) -> Result<bool> {
    let Some(s) = state(m) else { return Ok(false) };
    std::fs::write(m.dir.join(STOP_FILE), b"")?;
    let gone = |secs: u64| {
        let until = Instant::now() + Duration::from_secs(secs);
        while lock_held(&m.dir.join(LOCK)) {
            if Instant::now() > until {
                return false;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        true
    };
    if gone(5) {
        return Ok(true);
    }
    let pid = s["pid"].as_u64().and_then(|p| u32::try_from(p).ok()).ok_or_else(|| anyhow!("the board's state has no process number"))?;
    kill(pid);
    if !gone(5) {
        bail!("the board's process ({pid}) is still there");
    }
    Ok(true)
}

#[cfg(unix)]
fn kill(pid: u32) {
    if pid > 1 && pid <= i32::MAX as u32 {
        unsafe { libc::kill(pid as libc::pid_t, libc::SIGTERM) };
    }
}

#[cfg(not(unix))]
fn kill(pid: u32) {
    // (its emulator goes with it: the lifeline)
    let _ = Command::new("taskkill").args(["/PID", &pid.to_string(), "/F"]).stdout(Stdio::null()).stderr(Stdio::null()).status();
}

/// What the board's process hears: from the chip's line, from the client, a new client.
enum Ev {
    Chip(Vec<u8>),
    ChipGone,
    NewClient(Box<dyn Stream>),
    Client(u64, Vec<u8>),
    ClientGone(u64),
}

/// The board's process (`scribbler board-run ID`): the chip's emulator, its line served, until it is
/// asked to stop (board.stop, a signal) or the emulator ends.
pub fn run(m: &Machine) -> Result<()> {
    let lock = std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(m.dir.join(LOCK))?;
    if lock.try_lock().is_err() {
        bail!("a chip of {} is running by itself already", m.id);
    }
    catch_signals();
    let asked: Value = serde_json::from_slice(&std::fs::read(m.dir.join(STATE)).context("nothing was asked (board.json)")?)?;
    let name = asked["chip"].as_str().ok_or_else(|| anyhow!("board.json names no chip"))?.to_string();
    let listen = from_json(&asked["listen"]).ok_or_else(|| anyhow!("board.json says nowhere to serve the line"))?;
    let dir = dir(m);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir)?;
    // the printer's description, as a start makes it, with the chip's line moved where it needs to be
    let mut desc = m.desc();
    crate::probes::fit(m, &mut desc);
    crate::simchips::mark_loaders(&mut desc, &m.model());
    let settings = crate::hw::netlist::run::settings(m);
    let simulated = crate::simchips::simulated(&settings, &name);
    let entry = desc["mcus"]
        .as_array_mut()
        .and_then(|a| a.iter_mut().find(|e| e["name"] == name.as_str()))
        .ok_or_else(|| anyhow!("the printer's description has no chip \"{name}\""))?;
    let via = line(entry, simulated)?;
    std::fs::write(dir.join("printer.json"), serde_json::to_vec_pretty(&desc)?)?;
    let chips = chips(&desc)?;
    let c = chips.iter().find(|c| c.name == name).ok_or_else(|| anyhow!("chip \"{name}\": not in the description"))?;
    // Real time, never slowed: the printer's time slows for its own Klipper, whose clock slows with it, but a
    // host on this computer reckons in this computer's time, and a board that slows down under it (when a
    // homing's deadline comes near, or the emulator falls behind) is a board whose clock it can no longer
    // follow - its commands then arrive late ("Timer too close").
    let slow = [
        ("SCRIBBLER_SLOW", "1".to_string()),
        ("SCRIBBLER_BUSY_SLOW", "1".to_string()),
        ("SCRIBBLER_PROBE_SLOW", "1".to_string()),
        ("SCRIBBLER_LAG_SLOW", "1".to_string()),
    ];
    let fw = m.dir.join("fw");
    let mut ends = Endpoints::new(&dir);
    let starting = live::Starting { m, desc: &desc, fw: &fw, run: &dir, slow: &slow };
    let (mut child, simulated) = live::start_chip(&starting, c, &mut ends, false)?;
    println!(
        "chip \"{name}\" started, {}, {}",
        if simulated { "simulated" } else { "emulated" },
        if via == Via::Usb { "on USB" } else { "on a UART" }
    );
    let result = serve(m, &asked, &listen, &ends.get(&c.name), via, simulated, &mut child);
    let _ = child.kill();
    let _ = child.wait();
    if let Endpoint::Unix(p) = &listen {
        let _ = std::fs::remove_file(p);
    }
    for f in crate::cfg::matching(&dir, "*.sock") {
        let _ = std::fs::remove_file(f);
    }
    let _ = std::fs::remove_file(m.dir.join(STOP_FILE));
    match &result {
        Ok(()) => println!("stopped"),
        Err(e) => println!("ended: {e:#}"),
    }
    drop(lock);
    result
}

fn serve(m: &Machine, asked: &Value, listen: &Endpoint, chip_end: &Endpoint, via: Via, simulated: bool, child: &mut Child) -> Result<()> {
    let mut chip = {
        let mut tries = 0;
        loop {
            match chip_end.connect() {
                Ok(s) => break s,
                Err(_) if tries < 50 => tries += 1,
                Err(e) => return Err(anyhow!("the chip's line: {e}")),
            }
            std::thread::sleep(Duration::from_millis(100));
        }
    };
    let listener = listen.listen().with_context(|| format!("serving the line on {}", said(listen)))?;
    let (tx, rx) = mpsc::channel::<Ev>();
    let mut reader = chip.try_clone_box()?;
    let to = tx.clone();
    std::thread::spawn(move || read_into(&mut *reader, |b| to.send(Ev::Chip(b)).is_ok(), || drop(to.send(Ev::ChipGone))));
    let to = tx.clone();
    std::thread::spawn(move || accept_into(listener, to));
    let mut pending: VecDeque<Ev> = VecDeque::new();
    let mut host = match via {
        Via::Usb => Some(crate::ucl_host::Host::new(chip.try_clone_box()?)),
        Via::Uart => None,
    };
    let mut device = String::new();
    if let Some(h) = host.as_mut() {
        enumerate(h, &rx, &mut pending)?;
        device = h.device.clone();
        println!("its USB device: {device}");
    }
    let mut st = asked.clone();
    st["pid"] = json!(std::process::id());
    st["kind"] = json!(if simulated { crate::simchips::SIMULATED } else { crate::simchips::EMULATED });
    st["via"] = json!(if via == Via::Usb { "usb" } else { "uart" });
    st["line"] = json!(said(listen));
    if !device.is_empty() {
        st["usb_device"] = json!(device);
    }
    st["started"] = json!(crate::machine::now());
    st["ready"] = json!(true);
    std::fs::write(m.dir.join(STATE), serde_json::to_vec_pretty(&st)?)?;
    println!("serving its line on {}", said(listen));

    let mut client: Option<(u64, Box<dyn Stream>)> = None;
    let mut ids = 0u64;
    let mut out: Vec<u8> = Vec::new();
    let mut enumerated = true;
    loop {
        if STOP.load(Ordering::SeqCst) || m.dir.join(STOP_FILE).exists() {
            return Ok(());
        }
        if let Some(s) = child.try_wait()? {
            bail!("the chip's emulator ended ({s})");
        }
        let ev = match pending.pop_front() {
            Some(e) => Some(e),
            None => rx.recv_timeout(Duration::from_millis(200)).ok(),
        };
        match ev {
            None => {}
            Some(Ev::Chip(b)) => match host.as_mut() {
                Some(h) => h.feed(&b),
                None => {
                    if let Some((_, c)) = client.as_mut() {
                        if c.write_all(&b).is_err() {
                            client = None;
                        }
                    }
                }
            },
            Some(Ev::ChipGone) => bail!("the chip's emulator closed its line"),
            Some(Ev::NewClient(s)) => {
                ids += 1;
                let id = ids;
                let _ = s.set_timeout(None);
                if let Ok(mut r) = s.try_clone_box() {
                    let to = tx.clone();
                    let gone = tx.clone();
                    std::thread::spawn(move || {
                        read_into(&mut *r, |b| to.send(Ev::Client(id, b)).is_ok(), || drop(gone.send(Ev::ClientGone(id))))
                    });
                }
                if let Some((_, old)) = client.replace((id, s)) {
                    old.shutdown();
                    println!("a new connection took over the line");
                }
                out.clear();
            }
            Some(Ev::Client(id, b)) if client.as_ref().is_some_and(|(c, _)| *c == id) => match host.as_mut() {
                Some(_) => out.extend(b),
                None => chip.write_all(&b).context("writing to the chip")?,
            },
            Some(Ev::ClientGone(id)) if client.as_ref().is_some_and(|(c, _)| *c == id) => {
                client = None;
                out.clear();
            }
            Some(_) => {}
        }
        let Some(h) = host.as_mut() else { continue };
        if h.unplugged {
            // (the chip was reset: its port went away, as /dev/ttyACM0 does - the client's connection goes with it)
            h.unplugged = false;
            enumerated = false;
            if let Some((_, c)) = client.take() {
                c.shutdown();
            }
            out.clear();
            println!("the chip's USB port went away (the chip was reset)");
        }
        if !enumerated && h.alive {
            enumerate(h, &rx, &mut pending)?;
            enumerated = true;
            println!("its USB device is back: {}", h.device);
        }
        if !enumerated {
            continue;
        }
        if let Some((_, c)) = client.as_mut() {
            if let Some(d) = h.take_in()? {
                if c.write_all(&d).is_err() {
                    client = None;
                }
            }
        }
        h.give_out(&mut out)?;
    }
}

/// Enumerates the chip's USB device, with what else comes meanwhile kept for later.
fn enumerate<W: Write>(h: &mut crate::ucl_host::Host<W>, rx: &mpsc::Receiver<Ev>, pending: &mut VecDeque<Ev>) -> Result<()> {
    let mut src = |wait: Duration| -> Result<Vec<u8>> {
        let until = Instant::now() + wait;
        loop {
            match rx.recv_timeout(until.saturating_duration_since(Instant::now())) {
                Ok(Ev::Chip(b)) => return Ok(b),
                Ok(Ev::ChipGone) => bail!("the chip's emulator closed its line"),
                Ok(other) => pending.push_back(other),
                Err(_) => return Ok(Vec::new()),
            }
        }
    };
    h.enumerate(&mut src, START_LIMIT)
}

/// Reads until the end, handing on each piece (until `give` says no more); `end` when it ended.
fn read_into(r: &mut dyn Stream, mut give: impl FnMut(Vec<u8>) -> bool, end: impl FnOnce()) {
    let mut buf = [0u8; 4096];
    loop {
        match r.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => {
                if !give(buf[..n].to_vec()) {
                    return;
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
            Err(_) => break,
        }
    }
    end();
}

fn accept_into(listener: Listener, to: mpsc::Sender<Ev>) {
    loop {
        match listener.accept() {
            Ok(s) => {
                if to.send(Ev::NewClient(s)).is_err() {
                    return;
                }
            }
            Err(_) => std::thread::sleep(Duration::from_millis(100)),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn entry(family: &str, serial: &str) -> Value {
        json!({"name": "mcu", "family": family, "serial": serial})
    }

    #[test]
    fn a_chips_line_is_a_uart_or_its_usb_device() {
        let octopus = "/dev/serial/by-id/usb-Klipper_stm32f446xx_3A0028001951303439363932-if00";
        // a simulated Octopus: on USB by its name only - moved to a UART
        let mut e = entry("stm32f446", octopus);
        assert_eq!(line(&mut e, true).unwrap(), Via::Uart);
        assert_eq!(e["serial"], "/dev/ttyS0");
        // ... emulated: its firmware speaks USB, so its USB device it is
        let mut e = entry("stm32f446", octopus);
        assert_eq!(line(&mut e, false).unwrap(), Via::Usb);
        assert_eq!(e["serial"], octopus);
        // the K1's chips on the SoC's UARTs, simulated or not
        for sim in [true, false] {
            let mut e = entry("gd32f303", "/dev/ttyS7");
            assert_eq!(line(&mut e, sim).unwrap(), Via::Uart);
            assert_eq!(e["serial"], "/dev/ttyS7");
        }
        // the SV08's chips: always on USB
        let mut e = entry("stm32f103", "/dev/ttyACM0");
        assert_eq!(line(&mut e, true).unwrap(), Via::Usb);
        // an RP2040: on USB, unless printer.cfg has it on a UART (an SKR Pico on a Pi's header)
        for sim in [true, false] {
            assert_eq!(line(&mut entry("rp2040", "/dev/serial/by-id/usb-Klipper_rp2040_4550357128922FAC-if00"), sim).unwrap(), Via::Usb);
            assert_eq!(line(&mut entry("rp2040", "/dev/ttyAMA0"), sim).unwrap(), Via::Uart);
        }
        // a chip on CAN: refused, in words
        let mut e = json!({"name": "EBBCan", "family": "stm32g0b1", "canbus_uuid": "0123456789ab"});
        assert!(line(&mut e, true).unwrap_err().to_string().contains("is on a CAN bus"));
    }

    #[test]
    fn where_the_line_is_said_and_kept() {
        let ends = [Endpoint::Unix(PathBuf::from("/w/machines/octo/run-board/serial.sock")), Endpoint::Tcp(7650)];
        assert_eq!(said(&ends[0]), "unix:/w/machines/octo/run-board/serial.sock");
        assert_eq!(said(&ends[1]), "tcp:127.0.0.1:7650");
        for e in ends {
            assert_eq!(from_json(&to_json(&e)), Some(e));
        }
        assert_eq!(from_json(&json!({"tcp": 70000})), None);
    }
}
