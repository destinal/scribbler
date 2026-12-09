//! A debugger on an emulated chip, as an SWD probe on its debug pins would be: QEMU's gdb server
//! in that chip's emulator, on a port of 127.0.0.1 (never another address), for `scribbler chips
//! ID debug CHIP` and the Chips view's "Debug...".
//!
//! The server is added to the running emulator through its monitor (HMP `gdbserver
//! tcp:127.0.0.1:PORT`, sent over QMP's human-monitor-command): the chip goes on running, nothing
//! is restarted. `--wait` holds the chip at its reset until gdb lets it go (QMP `stop`, then
//! `system_reset`: a stopped machine stays stopped through its reset). `off` takes the server away
//! (HMP `gdbserver none`) and lets a halted chip run again, as a probe that lets go does.
//!
//! Faithful: gdb halting the chip stops its processor and its clock, as a probe halting a core
//! does (the chip's timers are its emulator's time, which stops with it). Klipper on the printer's
//! computer then gets no answer from it and may shut down ("Timer too close", "Lost communication
//! with MCU"), as with a real board on a probe.
//!
//! Costs nothing when not asked: no server, no port; the run's `chip-debug.json` is read only by
//! the Chips view, and only a chip named there is asked anything more.
//!
//! The program's symbols: an ELF that scribbler knows for the program the chip runs - one given
//! with `--elf` that matches it, one beside the program's file (`<name>.elf`, `klipper.elf`), or one
//! that lay beside a file given to `chips ID use-file` - checked against the program's bytes. Else
//! the user loads their own.
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

use crate::machine::Machine;
use crate::qmp::Endpoint;

/// The run's record (in its folder): {"CHIP": {"port", "wait", "since"}}.
pub const FILE: &str = "chip-debug.json";
/// The printer's known ELFs (in its folder): {"SHA-256 of a program": "the ELF's path"}.
pub const ELFS: &str = "chip-elfs.json";
/// The first port tried (OpenOCD's habit).
pub const FIRST_PORT: u16 = 3333;

/// `debug CHIP [off] [--port N] [--wait] [--elf FILE]`, read.
#[derive(Debug, Default, PartialEq)]
pub struct Ask {
    pub chip: String,
    pub off: bool,
    pub port: Option<u16>,
    pub wait: bool,
    pub elf: Option<PathBuf>,
}

pub const USAGE: &str = "chips ID debug CHIP [--port N] [--wait] [--elf FILE] | debug CHIP off | debug (list the chips being debugged)";

impl Ask {
    /// The words after "debug". None: no chip named (the list of chips with a debugger is asked for).
    pub fn parse(words: &[&str]) -> Result<Option<Ask>> {
        let mut a = Ask::default();
        let mut it = words.iter();
        while let Some(w) = it.next() {
            match *w {
                "--port" => {
                    let n = it.next().ok_or_else(|| anyhow!("--port needs a number ({USAGE})"))?;
                    a.port = Some(match n.parse::<u16>() {
                        Ok(p) if p >= 1024 => p,
                        _ => bail!("--port {n}: use a port number from 1024 to 65535"),
                    });
                }
                "--wait" => a.wait = true,
                "--elf" => a.elf = Some(PathBuf::from(it.next().ok_or_else(|| anyhow!("--elf needs a file ({USAGE})"))?)),
                "off" if !a.chip.is_empty() => a.off = true,
                w if w.starts_with("--") => bail!("unknown option {w} ({USAGE})"),
                w if a.chip.is_empty() => a.chip = w.to_string(),
                w => bail!("\"{w}\": one chip at a time ({USAGE})"),
            }
        }
        if a.chip.is_empty() {
            if a.port.is_some() || a.wait || a.elf.is_some() {
                bail!("which chip? ({USAGE})");
            }
            return Ok(None);
        }
        if a.off && (a.port.is_some() || a.wait || a.elf.is_some()) {
            bail!("debug CHIP off takes no other options");
        }
        Ok(Some(a))
    }
}

/// Whether a debugger is on the chip in this run (`liveswap`: such a chip is not switched while it runs).
pub fn debugged(run: &Path, name: &str) -> bool {
    record(run)[name]["port"].is_u64()
}

fn record(run: &Path) -> Value {
    std::fs::read(run.join(FILE))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .filter(Value::is_object)
        .unwrap_or_else(|| json!({}))
}

fn save(run: &Path, all: &Value) -> Result<()> {
    let tmp = run.join(format!("{FILE}.new"));
    std::fs::write(&tmp, serde_json::to_vec_pretty(all)?)?;
    std::fs::rename(&tmp, run.join(FILE))?;
    Ok(())
}

/// What the monitor said; an error where it says it could not.
fn hmp(q: &Endpoint, line: &str) -> Result<String> {
    let said = crate::qmp::ask(q, "human-monitor-command", json!({"command-line": line}))?;
    let said = said.as_str().unwrap_or("").trim().to_string();
    if said.contains("Could not") || said.contains("couldn't") || said.starts_with("gdbstub:") || said.contains("rror") {
        bail!("the chip's emulator said: {said}");
    }
    Ok(said)
}

/// A port of 127.0.0.1 nobody listens on, from `first` up, not one of `taken`.
pub fn free_port(first: u16, taken: &[u16]) -> Option<u16> {
    (first..=u16::MAX).take(400).find(|p| !taken.contains(p) && std::net::TcpListener::bind(("127.0.0.1", *p)).is_ok())
}

/// The ports the run's chips have.
fn ports(all: &Value) -> Vec<u16> {
    all.as_object().into_iter().flatten().filter_map(|(_, d)| d["port"].as_u64()).map(|p| p as u16).collect()
}

/// A program on the PATH (with .exe on Windows).
fn on_path(name: &str) -> Option<PathBuf> {
    let file = if cfg!(windows) { format!("{name}.exe") } else { name.to_string() };
    std::env::split_paths(&std::env::var_os("PATH")?).map(|d| d.join(&file)).find(|p| p.is_file())
}

/// The gdb to name: a cross gdb or gdb-multiarch where installed, else a gdb that knows ARM
/// (Arch's and Fedora's gdb do); (its name, whether it is installed).
pub fn gdb() -> (String, bool) {
    static FOUND: std::sync::OnceLock<(String, bool)> = std::sync::OnceLock::new();
    FOUND
        .get_or_init(|| {
            for g in ["arm-none-eabi-gdb", "gdb-multiarch"] {
                if on_path(g).is_some() {
                    return (g.to_string(), true);
                }
            }
            if let Some(g) = on_path("gdb") {
                let arm = std::process::Command::new(g)
                    .args(["--nx", "--batch", "-ex", "set architecture armv7e-m"])
                    .stdin(std::process::Stdio::null())
                    .output()
                    .is_ok_and(|o| o.status.success() && !String::from_utf8_lossy(&o.stderr).contains("Undefined"));
                if arm {
                    return ("gdb".to_string(), true);
                }
            }
            ("arm-none-eabi-gdb".to_string(), false)
        })
        .clone()
}

fn quoted(p: &Path) -> String {
    let s = p.to_string_lossy();
    if s.contains([' ', '\'', '"', '(', ')', '&', '$']) {
        format!("\"{}\"", s.replace('"', "\\\""))
    } else {
        s.to_string()
    }
}

/// The line to paste.
pub fn command_line(gdb: &str, elf: Option<&Path>, port: u16) -> String {
    match elf {
        Some(e) => format!("{gdb} {} -ex \"target remote 127.0.0.1:{port}\"", quoted(e)),
        None => format!("{gdb} -ex \"target remote 127.0.0.1:{port}\""),
    }
}

// ---- the program's symbols

/// The loadable parts of a 32-bit little-endian ARM ELF: (where in the chip's memory, its bytes).
pub fn elf_loads(elf: &[u8]) -> Option<Vec<(u32, &[u8])>> {
    let u16_at = |o: usize| elf.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]]));
    let u32_at = |o: usize| elf.get(o..o + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
    // \x7fELF, 32-bit, little-endian, machine ARM (40)
    if elf.get(..6)? != b"\x7fELF\x01\x01" || u16_at(18)? != 40 {
        return None;
    }
    let (phoff, phentsize, phnum) = (u32_at(28)? as usize, u16_at(42)? as usize, u16_at(44)? as usize);
    let mut out = Vec::new();
    for i in 0..phnum {
        let h = phoff + i * phentsize;
        // PT_LOAD with bytes in the file: at its load address (p_paddr - flash, where .data's first values are kept)
        if u32_at(h)? != 1 {
            continue;
        }
        let (offset, paddr, filesz) = (u32_at(h + 4)? as usize, u32_at(h + 12)?, u32_at(h + 16)? as usize);
        if filesz > 0 {
            out.push((paddr, elf.get(offset..offset + filesz)?));
        }
    }
    Some(out)
}

/// Whether the ELF's loadable bytes are the program's, the program's first byte at `base`.
pub fn elf_matches(elf: &[u8], program: &[u8], base: u32) -> bool {
    let Some(loads) = elf_loads(elf) else { return false };
    let mut seen = 0;
    for (at, bytes) in loads {
        let Some(from) = at.checked_sub(base).map(|o| o as usize) else { continue };
        if from >= program.len() {
            continue; // (not in the flash the program file holds: RAM, another region)
        }
        if program.get(from..from + bytes.len()) != Some(bytes) {
            return false;
        }
        seen += bytes.len();
    }
    seen > 0
}

/// The program the chip runs: its file, bytes, where in flash, SHA-256.
struct Program {
    file: PathBuf,
    data: Vec<u8>,
    base: u32,
    sha: String,
}

fn program_of(m: &Machine, chip: &Value) -> Option<Program> {
    let file = crate::simchips::firmware_file(&m.dir, chip)?;
    let (at, data) = crate::flashhist::image_at(&file)?;
    let family = chip["family"].as_str().unwrap_or("");
    let base = at.unwrap_or_else(|| crate::crash::guess_base(&data, family));
    let sha = sha256(&data);
    Some(Program { file, data, base, sha })
}

fn sha256(data: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect()
}

fn elfs(printer: &Path) -> Value {
    std::fs::read(printer.join(ELFS))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .filter(Value::is_object)
        .unwrap_or_else(|| json!({}))
}

fn remember(printer: &Path, sha: &str, elf: &Path) {
    let mut all = elfs(printer);
    let elf = std::fs::canonicalize(elf).unwrap_or_else(|_| elf.to_path_buf());
    all[sha] = json!(elf.to_string_lossy());
    let _ = std::fs::write(printer.join(ELFS), serde_json::to_vec_pretty(&all).unwrap_or_default());
}

/// The ELFs that may lie beside a program file: `<name>.elf`, and a Klipper build's `klipper.elf`.
fn beside(file: &Path) -> Vec<PathBuf> {
    let Some(dir) = file.parent() else { return Vec::new() };
    let mut v = Vec::new();
    if let Some(stem) = file.file_stem() {
        v.push(dir.join(format!("{}.elf", stem.to_string_lossy())));
    }
    v.push(dir.join("klipper.elf"));
    v.dedup();
    v
}

/// A program file given to `use-file` (its bytes `data`, as the flash holds them): an ELF beside it
/// whose bytes are the program's is remembered for it (the file itself is copied away from it).
pub fn remember_beside(printer: &Path, file: &Path, data: &[u8], family: &str) {
    let base = crate::flashhist::image_at(file).and_then(|(at, _)| at).unwrap_or_else(|| crate::crash::guess_base(data, family));
    for e in beside(file) {
        if std::fs::read(&e).is_ok_and(|b| elf_matches(&b, data, base)) {
            remember(printer, &sha256(data), &e);
            return;
        }
    }
}

/// The ELF for the chip's program, and how it was found; or why there is none.
fn elf_for(m: &Machine, chip: &Value, given: Option<&Path>) -> Result<(Option<PathBuf>, String)> {
    let p = program_of(m, chip);
    if let Some(g) = given {
        let bytes = std::fs::read(g).map_err(|e| anyhow!("{}: {e}", g.display()))?;
        if elf_loads(&bytes).is_none() {
            bail!("{} is not a 32-bit ARM ELF file", g.display());
        }
        return Ok(match &p {
            Some(p) if elf_matches(&bytes, &p.data, p.base) => {
                remember(&m.dir, &p.sha, g);
                (Some(g.to_path_buf()), "the one you gave; it matches the program (remembered for next time)".to_string())
            }
            Some(_) => (
                Some(g.to_path_buf()),
                "the one you gave - it does NOT match the program the chip runs, so symbols and source lines will be wrong".to_string(),
            ),
            None => (Some(g.to_path_buf()), "the one you gave (not checked: the chip's program file is unknown)".to_string()),
        });
    }
    let Some(p) = p else {
        return Ok((None, "the chip's program file is unknown: load your own ELF in gdb (file FILE.elf)".to_string()));
    };
    if let Some(e) = elfs(&m.dir)[&p.sha].as_str().map(PathBuf::from) {
        if std::fs::read(&e).is_ok_and(|b| elf_matches(&b, &p.data, p.base)) {
            return Ok((Some(e), "remembered for this program; it matches".to_string()));
        }
    }
    for e in beside(&p.file) {
        if std::fs::read(&e).is_ok_and(|b| elf_matches(&b, &p.data, p.base)) {
            return Ok((Some(e), "found next to the program file; it matches".to_string()));
        }
    }
    let what = crate::firmware::dictionary(&p.file)
        .and_then(|d| d["version"].as_str().map(|v| format!(" ({} {v})", d["app"].as_str().unwrap_or("Klipper"))))
        .unwrap_or_default();
    Ok((
        None,
        format!(
            "none known for this program{what}. Load your own ELF with symbols from the same build (Klipper's out/klipper.elf): \
             pass it with --elf FILE, or run `file FILE.elf` in gdb. Or debug without symbols"
        ),
    ))
}

// ---- on, off, and what it is now

/// Whether a debugger can be put on this chip, for the Chips view's button: {"ok", "words"|"why"}.
pub fn can(chip: &Value, sim: &Value, running: bool) -> Value {
    if !running {
        return json!({"ok": false, "why": "The printer is off. Start it to debug a chip."});
    }
    match refusal(chip, sim) {
        Some(why) => json!({"ok": false, "why": why}),
        None => {
            json!({"ok": true, "words": "Starts QEMU's gdb server for this chip on 127.0.0.1, like an SWD probe on its debug pins. Halting the chip stops its clock: Klipper may lose it, as on a real board."})
        }
    }
}

fn refusal(chip: &Value, sim: &Value) -> Option<String> {
    let name = chip["name"].as_str().unwrap_or("");
    if sim["running_as"] == crate::simchips::SIMULATED {
        return Some(format!(
            "Chip \"{name}\" is simulated: scribbler's own model answers Klipper and none of the chip's program runs, so there is nothing to debug. \
             Set it to emulated to debug it (Hardware page, or `set ID chip.{name}=emulated`; takes effect at the next start)."
        ));
    }
    None
}

/// The debugger put on the chip (or its port changed, or `--wait` asked again): what to say,
/// {"lines", "chip", "port", "command", "elf", "elf_words", "gdb", "gdb_installed", "wait", "live"}.
pub fn on(m: &Machine, ask: &Ask) -> Result<Value> {
    let (chip, q) = crate::chipsview::chip_of(m, &ask.chip)?;
    let name = chip["name"].as_str().unwrap_or(&ask.chip).to_string();
    let sim =
        crate::simchips::status(m).as_array().into_iter().flatten().find(|s| s["name"] == name.as_str()).cloned().unwrap_or(Value::Null);
    if let Some(why) = refusal(&chip, &sim) {
        bail!("{why}");
    }
    let run = m.run_dir();
    let mut all = record(&run);
    let had = all[&name]["port"].as_u64().map(|p| p as u16);
    let others: Vec<u16> = ports(&all).into_iter().filter(|p| Some(*p) != had).collect();
    let port = match (ask.port, had) {
        (Some(p), _) if others.contains(&p) => bail!("port {p} is already used by another chip's debugger"),
        (Some(p), Some(h)) if p == h => p,
        (Some(p), _) => {
            if crate::ports::ADB_SCAN.contains(&u64::from(p)) {
                let (from, to) = (crate::ports::ADB_SCAN.start(), crate::ports::ADB_SCAN.end());
                bail!("port {p} is in the range adb searches for Android emulators ({from}-{to}): the chip would be listed in `adb devices` as an emulator. Pick another (--port N), or leave out --port to get a free one");
            }
            if std::net::TcpListener::bind(("127.0.0.1", p)).is_err() {
                bail!("port {p} on 127.0.0.1 is in use by another program: pick another (--port N), or leave out --port to get a free one");
            }
            p
        }
        (None, Some(h)) => h,
        (None, None) => free_port(FIRST_PORT, &others).ok_or_else(|| anyhow!("no free port of 127.0.0.1 from {FIRST_PORT} up"))?,
    };
    let mut lines = Vec::new();
    if had != Some(port) {
        if had.is_some() {
            // a move: the old server goes first (QEMU makes the new one before it lets the old go, and both are "gdb");
            // a chip its gdb had halted runs again, as with off - unless it is held at its reset for gdb (--wait)
            hmp(&q, "gdbserver none")?;
            let status = crate::qmp::ask(&q, "query-status", Value::Null).ok();
            if status.as_ref().is_some_and(|s| s["running"] == false && s["status"] != "prelaunch") {
                crate::qmp::ask(&q, "cont", json!({}))?;
            }
        }
        if let Err(e) = hmp(&q, &format!("gdbserver tcp:127.0.0.1:{port}")) {
            if had.is_some() {
                // (the old one is gone already: the record says so)
                if let Some(o) = all.as_object_mut() {
                    o.remove(&name);
                }
                save(&run, &all)?;
            }
            return Err(e);
        }
    }
    let wait = ask.wait;
    if wait {
        // held at its reset: stopped first, then reset - a stopped machine stays stopped (prelaunch) until gdb continues it
        crate::qmp::ask(&q, "stop", json!({}))?;
        crate::qmp::ask(&q, "system_reset", json!({}))?;
    }
    all[&name] = json!({"port": port, "wait": wait || all[&name]["wait"] == true, "since": all[&name]["since"].as_f64().unwrap_or_else(crate::tools::unix_now)});
    save(&run, &all)?;
    let (elf, elf_words) = elf_for(m, &chip, ask.elf.as_deref())?;
    let (gdb, installed) = gdb();
    let command = command_line(&gdb, elf.as_deref(), port);
    lines.push(match had {
        Some(h) if h == port => format!("chip \"{name}\": gdb server already running on 127.0.0.1:{port}."),
        Some(h) => format!("chip \"{name}\": gdb server moved from port {h} to 127.0.0.1:{port} (the chip kept running)."),
        None => {
            format!("chip \"{name}\": gdb server started on 127.0.0.1:{port} (added live: the chip keeps running, nothing was restarted).")
        }
    });
    if wait {
        lines.push(
            "--wait: the chip was reset and is held there until gdb continues it (`continue`). Klipper loses the chip meanwhile."
                .to_string(),
        );
    }
    lines.push(format!("  {command}"));
    lines.push(format!("ELF: {elf_words}."));
    if !installed {
        lines.push(format!(
            "({gdb} is not installed here: any gdb that supports ARM Cortex-M works, e.g. arm-none-eabi-gdb or gdb-multiarch.)"
        ));
    }
    lines.push("Halting the chip in gdb stops its processor and clock, as an SWD probe does: Klipper may lose the chip (\"Timer too close\", \"Lost communication with MCU\"), as on a real board.".to_string());
    lines.push(format!("To stop it: scribbler chips {} debug {name} off", m.id));
    Ok(json!({"lines": lines, "chip": name, "port": port, "command": command, "elf": elf.map(|e| e.to_string_lossy().to_string()),
              "elf_words": elf_words, "gdb": gdb, "gdb_installed": installed, "wait": wait, "live": true}))
}

/// The debugger taken away; a chip it halted runs on (as a probe that lets go).
pub fn off(m: &Machine, chip: &str) -> Result<Value> {
    let (c, q) = crate::chipsview::chip_of(m, chip)?;
    let name = c["name"].as_str().unwrap_or(chip).to_string();
    let run = m.run_dir();
    let mut all = record(&run);
    if all[&name].is_null() {
        return Ok(json!({"lines": [format!("chip \"{name}\" has no gdb server running")], "chip": name}));
    }
    hmp(&q, "gdbserver none")?;
    let status = crate::qmp::ask(&q, "query-status", Value::Null).ok();
    let stopped = status.as_ref().is_some_and(|s| s["running"] == false);
    if stopped {
        crate::qmp::ask(&q, "cont", json!({}))?;
    }
    if let Some(o) = all.as_object_mut() {
        o.remove(&name);
    }
    save(&run, &all)?;
    Ok(
        json!({"lines": [format!("chip \"{name}\": gdb server stopped{}", if stopped { "; the chip was halted and is running again" } else { "" })], "chip": name}),
    )
}

/// The chips with a debugger, for `chips ID debug`.
pub fn list(m: &Machine) -> Vec<String> {
    let all = record(&m.run_dir());
    let (gdb, _) = gdb();
    all.as_object()
        .into_iter()
        .flatten()
        .map(|(c, d)| {
            format!(
                "chip \"{c}\": gdb server on 127.0.0.1:{} - {}",
                d["port"],
                command_line(&gdb, None, d["port"].as_u64().unwrap_or(0) as u16)
            )
        })
        .collect()
}

/// The chip's debugger as it is now, for the Chips view (None: it has none - nothing is asked):
/// {"port", "since", "attached" (a gdb connected), "halted", "status" (QEMU's run state), "words"}.
pub fn live(run: &Path, name: &str, q: &Endpoint) -> Option<Value> {
    let d = record(run)[name].clone();
    let port = d["port"].as_u64()?;
    let status = crate::qmp::ask(q, "query-status", Value::Null).ok();
    let state = status.as_ref().and_then(|s| s["status"].as_str()).unwrap_or("").to_string();
    // the gdb server's character device: "tcp:127.0.0.1:3333,server=on <-> 127.0.0.1:51234" while one is connected
    let attached = crate::qmp::ask(q, "query-chardev", Value::Null)
        .ok()
        .and_then(|v| v.as_array().cloned())
        .into_iter()
        .flatten()
        .any(|c| c["label"] == "gdb" && c["filename"].as_str().is_some_and(|f| f.contains("<->")));
    let halted = status.as_ref().is_some_and(|s| s["running"] == false);
    let words = state_words(halted, &state, attached, port);
    Some(
        json!({"port": port, "since": d["since"], "wait": d["wait"], "attached": attached, "halted": halted, "status": state, "words": words}),
    )
}

/// What the chip is doing under its debugger, from QEMU's run state and whether a gdb is connected.
fn state_words(halted: bool, state: &str, attached: bool, port: u64) -> String {
    // QEMU's run state: "prelaunch" after --wait's reset (stopped, then reset), "paused" once gdb connects to a running
    // chip, "debug" after gdb's own stop (a breakpoint, stepi, Ctrl+C)
    match (halted, state, attached) {
        (true, "prelaunch", true) => {
            format!("Held at reset; gdb is connected on 127.0.0.1:{port} and starts the chip when it continues")
        }
        (true, "prelaunch", false) => format!("Held at reset until gdb connects to 127.0.0.1:{port} and continues"),
        (true, "debug", _) | (true, _, true) => {
            format!("Chip halted by the debugger (gdb on 127.0.0.1:{port}): its processor and clock are stopped until gdb continues")
        }
        (true, _, false) => format!("Paused, not by gdb; gdb server waiting on 127.0.0.1:{port}"),
        (false, _, true) => format!("gdb is connected on 127.0.0.1:{port}"),
        (false, _, false) => format!("gdb server waiting on 127.0.0.1:{port}"),
    }
}

/// A running printer's status gets `chip_debug`: {"CHIP": {"port", ...}} while a chip has a debugger (a small file read).
pub fn add_to_status(s: &mut Value, run: &Path) {
    let all = record(run);
    if all.as_object().is_some_and(|o| !o.is_empty()) {
        s["chip_debug"] = all;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(s: &str) -> Result<Option<Ask>> {
        let w: Vec<&str> = s.split_whitespace().collect();
        Ask::parse(&w)
    }

    #[test]
    fn the_words_of_debug() {
        assert_eq!(parse("").unwrap(), None);
        assert_eq!(parse("mcu").unwrap(), Some(Ask { chip: "mcu".into(), ..Default::default() }));
        assert_eq!(
            parse("nozzle --port 4444 --wait").unwrap(),
            Some(Ask { chip: "nozzle".into(), port: Some(4444), wait: true, ..Default::default() })
        );
        assert!(parse("--wait mcu").unwrap().unwrap().wait);
        assert_eq!(parse("mcu --elf out/klipper.elf").unwrap().unwrap().elf, Some(PathBuf::from("out/klipper.elf")));
        assert_eq!(parse("mcu off").unwrap(), Some(Ask { chip: "mcu".into(), off: true, ..Default::default() }));
        // a chip named "off" is still a chip
        assert_eq!(parse("off").unwrap().unwrap().chip, "off");
        for bad in [
            "mcu --port",
            "mcu --port 80",
            "mcu --port x",
            "mcu --port 70000",
            "mcu nozzle",
            "--wait",
            "mcu off --wait",
            "mcu --now",
            "mcu --elf",
        ] {
            assert!(parse(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn the_line_to_paste() {
        assert_eq!(command_line("gdb-multiarch", None, 3333), "gdb-multiarch -ex \"target remote 127.0.0.1:3333\"");
        assert_eq!(
            command_line("arm-none-eabi-gdb", Some(Path::new("out/klipper.elf")), 3334),
            "arm-none-eabi-gdb out/klipper.elf -ex \"target remote 127.0.0.1:3334\""
        );
        assert_eq!(
            command_line("gdb", Some(Path::new("/my builds/klipper.elf")), 3333),
            "gdb \"/my builds/klipper.elf\" -ex \"target remote 127.0.0.1:3333\""
        );
    }

    #[test]
    fn ports_are_free_and_not_taken() {
        let busy = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let p = busy.local_addr().unwrap().port();
        let got = free_port(p, &[]).unwrap();
        assert_ne!(got, p);
        let next = free_port(got, &[got]).unwrap();
        assert!(next != got && next != p);
        let all = json!({"mcu": {"port": 3333}, "nozzle": {"port": 3334}});
        let mut v = ports(&all);
        v.sort();
        assert_eq!(v, [3333, 3334]);
    }

    /// A small ARM ELF: one PT_LOAD of `text` at `at`, one of `data` kept at `data_at` (its load address).
    fn elf(text: &[u8], at: u32, data: &[u8], data_at: u32) -> Vec<u8> {
        let mut e = vec![0u8; 52 + 2 * 32];
        e[..6].copy_from_slice(b"\x7fELF\x01\x01");
        e[18..20].copy_from_slice(&40u16.to_le_bytes());
        e[28..32].copy_from_slice(&52u32.to_le_bytes());
        e[42..44].copy_from_slice(&32u16.to_le_bytes());
        e[44..46].copy_from_slice(&2u16.to_le_bytes());
        let mut put = |i: usize, off: usize, paddr: u32, n: usize| {
            let h = 52 + i * 32;
            e[h..h + 4].copy_from_slice(&1u32.to_le_bytes());
            e[h + 4..h + 8].copy_from_slice(&(off as u32).to_le_bytes());
            e[h + 8..h + 12].copy_from_slice(&0x2000_0000u32.to_le_bytes());
            e[h + 12..h + 16].copy_from_slice(&paddr.to_le_bytes());
            e[h + 16..h + 20].copy_from_slice(&(n as u32).to_le_bytes());
        };
        put(0, 116, at, text.len());
        put(1, 116 + text.len(), data_at, data.len());
        e.extend_from_slice(text);
        e.extend_from_slice(data);
        e
    }

    #[test]
    fn an_elf_matches_its_program_only() {
        let text: Vec<u8> = (0..64u8).collect();
        let data = [9u8, 8, 7, 6];
        let mut program = text.clone();
        program.extend_from_slice(&data);
        let e = elf(&text, 0x0800_2000, &data, 0x0800_2040);
        assert_eq!(elf_loads(&e).unwrap().len(), 2);
        assert!(elf_matches(&e, &program, 0x0800_2000));
        // at another place in flash, or another program
        assert!(!elf_matches(&e, &program, 0x0800_0000));
        let mut other = program.clone();
        other[3] ^= 1;
        assert!(!elf_matches(&e, &other, 0x0800_2000));
        // not an ELF, or not ARM
        assert!(elf_loads(b"not an elf at all, really").is_none());
        let mut x86 = e.clone();
        x86[18] = 3;
        assert!(elf_loads(&x86).is_none());
        // remembered when it lay beside a program file given to use-file
        let dir = std::env::temp_dir().join(format!("chipdebug-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("out")).unwrap();
        std::fs::write(dir.join("out/klipper.bin"), &program).unwrap();
        std::fs::write(dir.join("out/klipper.elf"), &e).unwrap();
        // (guess_base: the program's handlers say where it is; these bytes have none - the flash's start)
        remember_beside(&dir, &dir.join("out/klipper.bin"), &program, "gd32f303");
        assert!(elfs(&dir).as_object().unwrap().is_empty(), "at 0x08000000 its bytes are not the ELF's");
        let at_start = elf(&text, 0x0800_0000, &data, 0x0800_0040);
        std::fs::write(dir.join("out/klipper.elf"), &at_start).unwrap();
        remember_beside(&dir, &dir.join("out/klipper.bin"), &program, "gd32f303");
        assert!(elfs(&dir)[sha256(&program)].as_str().unwrap().ends_with("klipper.elf"));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_halt_by_gdb_and_a_hold_at_reset_are_told_apart() {
        // gdb connected to a running chip: QEMU says "paused"; after gdb's own stop: "debug"
        assert!(state_words(true, "paused", true, 3333).starts_with("Chip halted by the debugger"));
        assert!(state_words(true, "debug", true, 3333).starts_with("Chip halted by the debugger"));
        // --wait: stopped, then reset - "prelaunch" until gdb continues
        assert!(state_words(true, "prelaunch", false, 3333).starts_with("Held at reset until gdb connects"));
        assert!(state_words(true, "prelaunch", true, 3333).starts_with("Held at reset; gdb is connected"));
        // stopped by something else (a freeze), and running: no word of a halt or of running (a locked-up chip runs too)
        assert!(state_words(true, "paused", false, 3333).starts_with("Paused, not by gdb"));
        assert_eq!(state_words(false, "running", true, 3333), "gdb is connected on 127.0.0.1:3333");
        assert_eq!(state_words(false, "running", false, 3334), "gdb server waiting on 127.0.0.1:3334");
    }

    #[test]
    fn a_simulated_chip_is_refused_with_its_reason() {
        let chip = json!({"name": "nozzle", "family": "gd32f303"});
        let why = can(&chip, &json!({"running_as": "simulated"}), true);
        assert_eq!(why["ok"], false);
        assert!(why["why"].as_str().unwrap().contains("simulated"));
        assert_eq!(can(&chip, &json!({"running_as": "emulated"}), true)["ok"], true);
        assert_eq!(can(&chip, &json!({}), false)["ok"], false);
    }
}
