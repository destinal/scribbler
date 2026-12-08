//! The printer report ("Export printer report", `scribbler report`): one zip to attach to a bug
//! report - versions, the printer's settings and hardware file, the chips' states and crash
//! reports, the logs (each capped), Klipper's messages - with private details taken out
//! (redact.rs). Never: the chips' programs, the disk image, screenshots, G-code files.
//!
//! The bundle is made once - the logs fetched, cut, redacted, zipped in memory - and kept for the
//! printer until it is made anew, so what the preview showed is what is saved.

use crate::machine::Machine;
use crate::redact::{Env, Redactor, KINDS};
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::collections::{BTreeMap, HashMap};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, OnceLock};

const MB: usize = 1 << 20;
const KB: usize = 1 << 10;
/// A log: its last 2 MB (klippy.log also its first 256 KB, where its configuration is).
pub const LOG_TAIL: usize = 2 * MB;
pub const KLIPPY_HEAD: usize = 256 * KB;
/// The board's serial console: its last 1 MB.
pub const CONSOLE_TAIL: usize = MB;
/// The zip at most.
pub const MAX_ZIP: usize = 25 * MB;
/// A file's text in a "file" answer at most.
const SHOWN: usize = 4 * MB;

/// The groups a person can leave out ("always": README, versions, status).
pub const GROUPS: [&str; 4] = ["logs", "hardware", "chips", "messages"];

/// What goes in, before it is cut and redacted.
#[derive(Clone, Debug)]
pub struct Source {
    pub name: String,
    pub group: &'static str,
    pub what: String,
    pub data: Vec<u8>,
    pub kind: Kind,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Kind {
    Text,
    Json,
    /// a log: its first `head` and last `tail` bytes
    Log {
        head: usize,
        tail: usize,
    },
}

/// A file of the bundle as it is saved.
#[derive(Clone, Debug)]
pub struct Entry {
    pub name: String,
    pub group: String,
    pub what: String,
    pub text: String,
    pub kinds: BTreeMap<String, usize>,
    pub cut: Option<String>,
}

/// A bundle, made and zipped.
#[derive(Debug)]
pub struct Bundle {
    pub printer: String,
    pub running: bool,
    pub made: f64,
    pub groups: Value,
    pub files: Vec<Entry>,
    pub notes: Vec<String>,
    pub totals: BTreeMap<String, usize>,
    pub missing: Vec<(String, String)>,
    pub zip: Vec<u8>,
}

fn cache() -> &'static Mutex<HashMap<String, Arc<Bundle>>> {
    static C: OnceLock<Mutex<HashMap<String, Arc<Bundle>>>> = OnceLock::new();
    C.get_or_init(Default::default)
}

/// The groups asked for: left-out keys count as true.
pub fn groups_of(v: &Value) -> Value {
    let mut g = json!({});
    for k in GROUPS {
        g[k] = json!(v.get(k).and_then(Value::as_bool).unwrap_or(true));
    }
    g
}

/// Bytes in words: "5.8 MB", "256 KB", "2 MB".
pub fn size_words(n: usize) -> String {
    let (v, unit) = if n >= MB {
        (n as f64 / MB as f64, "MB")
    } else if n >= KB {
        (n as f64 / KB as f64, "KB")
    } else {
        return format!("{n} bytes");
    };
    let s = format!("{v:.1}");
    format!("{} {unit}", s.strip_suffix(".0").unwrap_or(&s))
}

/// A log cut to its first `head` and last `tail` bytes, at whole lines, a line saying so where
/// the middle was left out; the cut in words ("the last 2 MB and the first 256 KB of 5.8 MB").
pub fn cut(data: &[u8], head: usize, tail: usize) -> (Vec<u8>, Option<String>) {
    if data.len() <= head + tail {
        return (data.to_vec(), None);
    }
    let first = if head == 0 { 0 } else { data[..head].iter().rposition(|&b| b == b'\n').map_or(head, |i| i + 1) };
    let from = data.len() - tail;
    let last = if data[from - 1] == b'\n' { from } else { data[from..].iter().position(|&b| b == b'\n').map_or(from, |i| from + i + 1) };
    let mut out = data[..first].to_vec();
    out.extend_from_slice(format!("[scribbler: {} left out here]\n", size_words(last - first)).as_bytes());
    out.extend_from_slice(&data[last..]);
    let words = if head == 0 {
        format!("the last {} of {}", size_words(tail), size_words(data.len()))
    } else {
        format!("the last {} and the first {} of {}", size_words(tail), size_words(head), size_words(data.len()))
    };
    (out, Some(words))
}

/// The bundle from its sources: cut, redacted with one redactor (the same stand-in for the same
/// value in every file), README.txt first, zipped. Over MAX_ZIP: the logs cut further, by half
/// each time, and README says so.
pub fn assemble(
    printer: &str,
    running: bool,
    made: f64,
    groups: &Value,
    sources: &[Source],
    missing: &[(String, String)],
    env: &Env,
) -> Result<Bundle> {
    let mut scale = 1usize;
    loop {
        let b = assemble_at(printer, running, made, groups, sources, missing, env, scale)?;
        if b.zip.len() <= MAX_ZIP || scale >= 64 {
            return Ok(b);
        }
        scale *= 2;
    }
}

#[allow(clippy::too_many_arguments)]
fn assemble_at(
    printer: &str,
    running: bool,
    made: f64,
    groups: &Value,
    sources: &[Source],
    missing: &[(String, String)],
    env: &Env,
    scale: usize,
) -> Result<Bundle> {
    let mut r = Redactor::new(env.clone());
    let mut files = Vec::new();
    let mut notes = Vec::new();
    for s in sources {
        let (data, what_cut) = match s.kind {
            Kind::Log { head, tail } => cut(&s.data, head / scale, tail / scale),
            _ => (s.data.clone(), None),
        };
        let (text, kinds) = match s.kind {
            Kind::Json => match serde_json::from_slice::<Value>(&data) {
                Ok(v) => {
                    let (v, k) = r.json(&v);
                    (serde_json::to_string_pretty(&v)? + "\n", k)
                }
                Err(_) => {
                    let t = r.text(&String::from_utf8_lossy(&data));
                    (t.text, t.counts)
                }
            },
            _ => {
                let t = r.text(&String::from_utf8_lossy(&data));
                (t.text, t.counts)
            }
        };
        if let Some(c) = &what_cut {
            notes.push(format!("{}: {c}", s.name));
        }
        files.push(Entry { name: s.name.clone(), group: s.group.to_string(), what: s.what.clone(), text, kinds, cut: what_cut });
    }
    if scale > 1 {
        notes.push(format!(
            "the zip would have been over {}: the logs were cut to a {} of their usual share",
            size_words(MAX_ZIP),
            if scale == 2 { "half".to_string() } else { format!("1/{scale}") }
        ));
    }
    let totals = r.totals.clone();
    let mut b = Bundle {
        printer: printer.to_string(),
        running,
        made,
        groups: groups.clone(),
        files,
        notes,
        totals,
        missing: missing.to_vec(),
        zip: Vec::new(),
    };
    let readme = readme(&b);
    b.files.insert(
        0,
        Entry {
            name: "README.txt".into(),
            group: "always".into(),
            what: "what this is, what was taken out".into(),
            text: readme,
            kinds: BTreeMap::new(),
            cut: None,
        },
    );
    b.zip = zip_of(&b)?;
    Ok(b)
}

fn readme(b: &Bundle) -> String {
    let (when, _) = crate::flashhist::date(b.made);
    let mut t = String::new();
    t += "scribbler printer report\n========================\n\n";
    t += &format!(
        "Printer {} ({} when this was made), {when}, by scribbler {} ({} {}).\n\n",
        b.printer,
        if b.running { "running" } else { "switched off" },
        env!("CARGO_PKG_VERSION"),
        std::env::consts::OS,
        std::env::consts::ARCH
    );
    t += "This is what scribbler knows about the printer, to attach to a bug report: versions, its settings and hardware\n\
          file, its chips' states and crash reports, the logs, Klipper's messages. It holds none of the chips' programs,\n\
          no disk image, no screenshots and no G-code files.\n\n";
    t += "Taken out before saving - each value replaced by a stand-in such as <lan-ip-1>; the same value has the same\n\
          stand-in in every file, so the logs still line up. The values themselves are not in this report and were not\n\
          written anywhere:\n";
    if b.totals.is_empty() {
        t += "  nothing was found\n";
    }
    for (kind, words) in KINDS {
        if let Some(n) = b.totals.get(kind) {
            t += &format!("  {words:<28} {n}\n");
        }
    }
    t += "\nOnly these are looked for:\n";
    for (_, w) in KINDS {
        t += &format!("  {w}\n");
    }
    t += "Everything else is unchanged: read the files before you share them.\n";
    if !b.notes.is_empty() {
        t += "\nCut to keep the report small:\n";
        for n in &b.notes {
            t += &format!("  {n}\n");
        }
    }
    t += "\nFiles:\n";
    for f in &b.files {
        t += &format!("  {:<44} {:>10}  {}\n", f.name, size_words(f.text.len()), f.what);
    }
    if !b.missing.is_empty() {
        t += "\nNot in it:\n";
        for (n, why) in &b.missing {
            t += &format!("  {n}: {why}\n");
        }
    }
    t
}

/// The zip: forward-slash names, deflate, the time it was made.
fn zip_of(b: &Bundle) -> Result<Vec<u8>> {
    let mut out = std::io::Cursor::new(Vec::new());
    {
        let mut z = zip::ZipWriter::new(&mut out);
        let (_, n) = crate::flashhist::date(b.made);
        let num = |s: &str| s.parse::<u16>().unwrap_or(0);
        // "2026-12-07T14-02-31"
        let p: Vec<&str> = n.split(['-', 'T']).collect();
        let time = (p.len() == 6)
            .then(|| {
                zip::DateTime::from_date_and_time(
                    num(p[0]),
                    num(p[1]) as u8,
                    num(p[2]) as u8,
                    num(p[3]) as u8,
                    num(p[4]) as u8,
                    num(p[5]) as u8,
                )
                .ok()
            })
            .flatten();
        let mut o = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated).unix_permissions(0o644);
        if let Some(t) = time {
            o = o.last_modified_time(t);
        }
        for f in &b.files {
            z.start_file(f.name.replace('\\', "/"), o)?;
            z.write_all(f.text.as_bytes())?;
        }
        z.finish()?;
    }
    Ok(out.into_inner())
}

// ---- what goes in

fn read_source(
    name: &str,
    group: &'static str,
    what: &str,
    path: &Path,
    kind: Kind,
    sources: &mut Vec<Source>,
    missing: &mut Vec<(String, String)>,
) {
    match std::fs::read(path) {
        Ok(data) => sources.push(Source { name: name.into(), group, what: what.into(), data, kind }),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => missing.push((name.into(), e.to_string())),
    }
}

fn json_source(name: &str, group: &'static str, what: &str, v: &Value) -> Source {
    Source { name: name.into(), group, what: what.into(), data: serde_json::to_vec_pretty(v).unwrap_or_default(), kind: Kind::Json }
}

/// The printer's files for the groups asked for (as `tools::collect_logs` gathers them), while
/// it runs or is off (then what the last run left).
pub fn gather(m: &Machine, groups: &Value, client: &Value) -> (bool, Vec<Source>, Vec<(String, String)>) {
    let running = m.running();
    let on = |g: &str| groups[g] != false;
    let mut s = Vec::new();
    let mut missing = Vec::new();
    // the running emulators' own word (QEMU's version and package)
    let mut answers: Vec<String> =
        if running { m.endpoints().all_qmp().iter().filter_map(|e| crate::crash::emulator_version(e).ok()).collect() } else { Vec::new() };
    answers.sort();
    answers.dedup();
    s.push(Source {
        name: "versions.txt".into(),
        group: "always",
        what: "scribbler, the emulators, Qt, the operating system".into(),
        data: versions(client, &answers).into_bytes(),
        kind: Kind::Text,
    });
    // this computer's last check (`scribbler doctor`, the wizard's step 1), where there is one
    if let Some(v) = crate::doctor::kept() {
        s.push(json_source("host-check.json", "always", "this computer's last check (scribbler doctor)", &v));
    }
    if on("hardware") {
        read_source(
            "printer/machine.json",
            "hardware",
            "the printer's settings",
            &m.dir.join("machine.json"),
            Kind::Json,
            &mut s,
            &mut missing,
        );
        read_source(
            "printer/hardware.json",
            "hardware",
            "the hardware file",
            &m.dir.join(crate::hw::FILE),
            Kind::Json,
            &mut s,
            &mut missing,
        );
        read_source(
            "printer/printer.json",
            "hardware",
            "the printer's description",
            &m.dir.join("printer.json"),
            Kind::Json,
            &mut s,
            &mut missing,
        );
        let now = m.dir.join("cfg-now");
        if let Some(p) = [now.join(crate::machine::AS_ON_PRINTER), now.join("printer.cfg")].into_iter().find(|p| p.is_file()) {
            read_source(
                "printer/printer.cfg",
                "hardware",
                "Klipper's configuration as the last start read it",
                &p,
                Kind::Text,
                &mut s,
                &mut missing,
            );
        }
    }
    let run = m.run_dir();
    if on("chips") {
        let mut chips = crate::chipsview::status(m);
        strip_can(&mut chips);
        s.push(json_source("chips/chips.json", "chips", "chip states, programs' sizes and SHA-256 (no programs)", &chips));
        s.push(json_source(
            "chips/flash-history.json",
            "chips",
            "every chip's flash history, without the programs",
            &crate::flashhist::summary(&m.dir),
        ));
        let crashes = crate::crash::read(&run);
        if crashes["chips"].as_object().is_some_and(|c| !c.is_empty()) {
            s.push(json_source("chips/chip-crash.json", "chips", "the last run's crashed chips", &crashes));
        }
        let mut reports: Vec<PathBuf> = std::fs::read_dir(m.dir.join(crate::crash::REPORTS))
            .into_iter()
            .flatten()
            .flatten()
            .map(|e| e.path())
            .filter(|p| p.extension().is_some_and(|e| e == "txt"))
            .collect();
        reports.sort();
        for p in reports {
            let n = p.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
            read_source(
                &format!("{}/{n}", crate::crash::REPORTS),
                "chips",
                "a crash report of this printer",
                &p,
                Kind::Text,
                &mut s,
                &mut missing,
            );
        }
    }
    if on("logs") {
        for (name, what, head) in [("klippy.log", "Klipper's log", KLIPPY_HEAD), ("moonraker.log", "Moonraker's log", 0)] {
            match crate::tools::printer_log(m, name, running) {
                Ok((data, _)) => s.push(Source {
                    name: format!("logs/{name}"),
                    group: "logs",
                    what: what.into(),
                    data,
                    kind: Kind::Log { head, tail: LOG_TAIL },
                }),
                Err(e) => missing.push((format!("logs/{name}"), format!("{e:#}"))),
            }
        }
        let log = Kind::Log { head: 0, tail: LOG_TAIL };
        read_source("logs/launch.log", "logs", "the run (scribbler run)", &m.dir.join("launch.log"), log, &mut s, &mut missing);
        let mut errs: Vec<String> = std::fs::read_dir(&run)
            .into_iter()
            .flatten()
            .flatten()
            .map(|e| e.file_name().to_string_lossy().to_string())
            .filter(|n| n.ends_with(".err"))
            .collect();
        errs.sort();
        for n in errs {
            read_source(&format!("logs/emulators/{n}"), "logs", "the emulators' own messages", &run.join(&n), log, &mut s, &mut missing);
        }
        read_source(
            "logs/console.log",
            "logs",
            "the board's serial console",
            &run.join("console.log"),
            Kind::Log { head: 0, tail: CONSOLE_TAIL },
            &mut s,
            &mut missing,
        );
        read_source(
            "logs/chip-actions.log",
            "logs",
            "what was done to the chips from scribbler",
            &m.dir.join(crate::chipsview::LOG),
            log,
            &mut s,
            &mut missing,
        );
    }
    s.push(json_source("status.json", "always", "scribbler's status of the printer", &m.status()));
    if on("messages") {
        if running {
            match crate::tools::klipper_messages(m, 0.0) {
                Ok(v) => s.push(json_source("messages.json", "messages", "Klipper's messages", &v)),
                Err(e) => missing.push(("messages.json".into(), format!("{e:#}"))),
            }
        } else {
            missing.push(("messages.json".into(), "the printer is off (Klipper's messages are asked of the running printer)".into()));
        }
    }
    (running, s, missing)
}

/// The chips' states without what can be done to them.
fn strip_can(v: &mut Value) {
    match v {
        Value::Object(o) => {
            o.remove("can");
            o.values_mut().for_each(strip_can);
        }
        Value::Array(a) => a.iter_mut().for_each(strip_can),
        _ => {}
    }
}

/// versions.txt: scribbler, the window's build and Qt (as the GUI says), the operating system,
/// the processor, the emulators found (each file's size, date and SHA-256: its build).
pub fn versions(client: &Value, running: &[String]) -> String {
    let mut t = format!("scribbler {} ({} {})\n", env!("CARGO_PKG_VERSION"), std::env::consts::OS, std::env::consts::ARCH);
    if let Some(o) = client.as_object() {
        for (k, v) in o {
            t += &format!("{k}: {}\n", v.as_str().map(str::to_string).unwrap_or_else(|| v.to_string()));
        }
    }
    t += &format!("operating system: {}\n", os_words());
    let cores = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(0);
    t += &format!("processor: {}, {cores} threads\n", cpu_words().unwrap_or_else(|| "unknown".into()));
    for name in ["qemu-system-mipsel", "qemu-system-arm", "qemu-system-aarch64", "qemu-system-riscv64"] {
        match crate::paths::emulator(name) {
            Ok(p) => {
                let meta = std::fs::metadata(&p).ok();
                let date = meta
                    .as_ref()
                    .and_then(|m| m.modified().ok())
                    .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
                    .map(|d| crate::flashhist::date(d.as_secs_f64()).0)
                    .unwrap_or_default();
                let sha = sha_of(&p).map(|s| s[..16].to_string()).unwrap_or_else(|| "?".into());
                t += &format!(
                    "emulator {name}: {} ({}, {date}, sha256 {sha}...)\n",
                    p.display(),
                    size_words(meta.map_or(0, |m| m.len() as usize))
                );
            }
            Err(e) => t += &format!("emulator {name}: not found ({e})\n"),
        }
    }
    for v in running {
        t += &format!("running emulator: {v}\n");
    }
    t
}

/// A file's SHA-256, kept for the process while its size and date stay (the emulators: once).
fn sha_of(p: &Path) -> Option<String> {
    /// A file as last seen: its path, size and date.
    type Seen = (PathBuf, u64, Option<std::time::SystemTime>);
    static KEPT: OnceLock<Mutex<HashMap<Seen, String>>> = OnceLock::new();
    let meta = std::fs::metadata(p).ok()?;
    let key = (p.to_path_buf(), meta.len(), meta.modified().ok());
    if let Some(s) = KEPT.get_or_init(Default::default).lock().unwrap().get(&key) {
        return Some(s.clone());
    }
    let s = sha_now(p)?;
    KEPT.get_or_init(Default::default).lock().unwrap().insert(key, s.clone());
    Some(s)
}

fn sha_now(p: &Path) -> Option<String> {
    use sha2::{Digest, Sha256};
    let mut f = std::fs::File::open(p).ok()?;
    let mut h = Sha256::new();
    std::io::copy(&mut f, &mut h).ok()?;
    Some(format!("{:x}", h.finalize()))
}

/// A system tool's answer (a fixed command, no shell), its first line.
fn ask_system(cmd: &str, args: &[&str]) -> Option<String> {
    let o =
        std::process::Command::new(cmd).args(args).stdin(std::process::Stdio::null()).stderr(std::process::Stdio::null()).output().ok()?;
    let s = String::from_utf8_lossy(&o.stdout).lines().map(str::trim).find(|l| !l.is_empty())?.to_string();
    Some(s)
}

fn os_words() -> String {
    if cfg!(target_os = "linux") {
        let pretty = std::fs::read_to_string("/etc/os-release")
            .ok()
            .and_then(|t| t.lines().find_map(|l| l.strip_prefix("PRETTY_NAME=").map(|v| v.trim_matches('"').to_string())));
        let kernel = std::fs::read_to_string("/proc/sys/kernel/osrelease").ok().map(|k| k.trim().to_string());
        format!("{}{}", pretty.unwrap_or_else(|| "Linux".into()), kernel.map(|k| format!(", kernel {k}")).unwrap_or_default())
    } else if cfg!(target_os = "macos") {
        format!("macOS {}", ask_system("sw_vers", &["-productVersion"]).unwrap_or_else(|| "?".into()))
    } else if cfg!(windows) {
        ask_system("cmd", &["/C", "ver"]).unwrap_or_else(|| "Windows".into())
    } else {
        std::env::consts::OS.to_string()
    }
}

fn cpu_words() -> Option<String> {
    if cfg!(target_os = "linux") {
        let t = std::fs::read_to_string("/proc/cpuinfo").ok()?;
        t.lines().find_map(|l| {
            l.split_once(':').filter(|(k, _)| matches!(k.trim(), "model name" | "Model" | "Hardware")).map(|(_, v)| v.trim().to_string())
        })
    } else if cfg!(target_os = "macos") {
        ask_system("sysctl", &["-n", "machdep.cpu.brand_string"])
    } else {
        std::env::var("PROCESSOR_IDENTIFIER").ok()
    }
}

// ---- preview, file, write

/// The bundle of the printer: the one kept, or made now (`fresh`, other groups, or none kept).
/// Groups not given ("file", "write" after a preview): the kept bundle's, whatever they were.
pub fn bundle(m: &Machine, groups: &Value, client: &Value, fresh: bool) -> Result<Arc<Bundle>> {
    let given = groups.is_object();
    let groups = groups_of(groups);
    if !fresh {
        if let Some(b) = cache().lock().unwrap().get(&m.id).filter(|b| !given || b.groups == groups) {
            return Ok(b.clone());
        }
    }
    let (running, sources, missing) = gather(m, &groups, client);
    let b = Arc::new(assemble(&m.id, running, crate::tools::unix_now(), &groups, &sources, &missing, &Env::system())?);
    cache().lock().unwrap().insert(m.id.clone(), b.clone());
    Ok(b)
}

/// "scribbler-report-<id>-<yyyy-mm-dd-hhmm>.zip" (UTC).
pub fn default_name(id: &str, t: f64) -> String {
    let (_, n) = crate::flashhist::date(t);
    // "2026-12-07T14-02-31" -> "2026-12-07-1402"
    let (d, tm) = n.split_once('T').unwrap_or((&n, ""));
    let hm: String = tm.split('-').take(2).collect();
    format!("scribbler-report-{id}-{d}-{hm}.zip")
}

/// The Documents folder (else the home folder).
pub fn documents() -> PathBuf {
    let home =
        std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from).unwrap_or_else(|| PathBuf::from("."));
    let docs = home.join("Documents");
    if docs.is_dir() {
        docs
    } else {
        home
    }
}

/// The preview answer (crashvis FORMAT.md, `nvm_report_json` "preview").
pub fn preview_of(b: &Bundle) -> Value {
    let files: Vec<Value> = b
        .files
        .iter()
        .map(|f| {
            json!({"name": f.name, "bytes": f.text.len(), "what": f.what, "group": f.group,
        "taken_out": f.kinds.values().sum::<usize>(), "kinds": f.kinds, "cut": f.cut})
        })
        .collect();
    let kinds: serde_json::Map<String, Value> = KINDS.iter().map(|(k, w)| (k.to_string(), json!(w))).collect();
    json!({"printer": b.printer, "running": b.running, "default_name": default_name(&b.printer, b.made), "files": files,
           "bytes": b.files.iter().map(|f| f.text.len()).sum::<usize>(), "packed_estimate": b.zip.len(), "taken_out": b.totals, "kinds": kinds,
           "notes": b.notes, "missing": b.missing.iter().map(|(n, w)| json!({"name": n, "why": w})).collect::<Vec<_>>()})
}

pub fn preview(m: &Machine, op: &Value) -> Result<Value> {
    let b = bundle(m, &op["groups"], &op["client"], op["refresh"] == true)?;
    Ok(preview_of(&b))
}

/// One file as it will be saved, its stand-ins as their own segments.
pub fn file_of(b: &Bundle, name: &str) -> Result<Value> {
    let f = b.files.iter().find(|f| f.name == name).ok_or_else(|| anyhow!("no file \"{name}\" in the report"))?;
    let mut text = f.text.as_str();
    let truncated = text.len() > SHOWN;
    if truncated {
        let mut end = SHOWN;
        while !text.is_char_boundary(end) {
            end -= 1;
        }
        text = &text[..end];
    }
    let mut v = json!({"name": f.name, "bytes": f.text.len(), "segments": crate::redact::segments(text)});
    if truncated {
        v["truncated"] = json!(true);
    }
    Ok(v)
}

pub fn file(m: &Machine, op: &Value) -> Result<Value> {
    let name = op["name"].as_str().ok_or_else(|| anyhow!("which file? (\"name\")"))?;
    let b = bundle(m, &op["groups"], &op["client"], false)?;
    file_of(&b, name)
}

/// The zip written to `to` (a temporary file beside it, renamed).
pub fn write_to(b: &Bundle, to: &Path) -> Result<Value> {
    let dir = to.parent().filter(|d| !d.as_os_str().is_empty()).unwrap_or(Path::new("."));
    if !dir.is_dir() {
        bail!("{} is not a folder", dir.display());
    }
    let tmp =
        dir.join(format!(".{}.part-{}", to.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default(), std::process::id()));
    std::fs::write(&tmp, &b.zip).with_context(|| format!("writing {}", tmp.display()))?;
    if let Err(e) = std::fs::rename(&tmp, to) {
        let _ = std::fs::remove_file(&tmp);
        return Err(e).with_context(|| format!("writing {}", to.display()));
    }
    Ok(json!({"file": to.display().to_string(), "bytes": b.zip.len(), "files": b.files.len()}))
}

pub fn write(m: &Machine, op: &Value) -> Result<Value> {
    let b = bundle(m, &op["groups"], &op["client"], false)?;
    let to = match op["to"].as_str().filter(|t| !t.is_empty()) {
        Some(t) => PathBuf::from(t),
        None => documents().join(default_name(&b.printer, b.made)),
    };
    write_to(&b, &to)
}

/// `nvm_report_json`'s operations.
pub fn op(m: &Machine, op: &Value) -> Result<Value> {
    match op["op"].as_str().unwrap_or("preview") {
        "preview" => preview(m, op),
        "file" => file(m, op),
        "write" => write(m, op),
        o => bail!("no such report operation \"{o}\""),
    }
}

#[cfg(test)]
mod tests;
