//! This computer, checked before a first printer: the first-run wizard's step 1 and
//! `scribbler doctor`. Each check says what it found and why it matters; nothing here changes
//! the computer (the one thing that would, USB access, stays the USB page's own, password-asking
//! "Allow access...").
//!
//! Gathering (`gather`: system calls, the emulators, the internet) is kept apart from judging
//! (`judge`: facts in, checks out), so that the levels can be tested from made-up facts.

use crate::paths;
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

/// The QEMU these emulators are built from (build.sh's QEMU_TAG; a test keeps the two in step).
pub const QEMU_VERSION: &str = "11.1.3";

/// How a check came out. Only `Stop` keeps the wizard from going on.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Level {
    Ok,
    Info,
    Warn,
    Stop,
}

impl Level {
    pub fn word(self) -> &'static str {
        match self {
            Level::Ok => "ok",
            Level::Info => "info",
            Level::Warn => "warn",
            Level::Stop => "stop",
        }
    }
}

/// One row: `says` is the finding in a line, `detail` why it matters, `action` what the window
/// may offer for it (a word the GUI knows: "usb-access", "choose-folder", "copy-path", "measure").
#[derive(Clone, Debug)]
pub struct Check {
    pub id: &'static str,
    pub what: &'static str,
    pub level: Level,
    pub says: String,
    pub detail: String,
    pub action: Option<&'static str>,
}

impl Check {
    fn new(id: &'static str, what: &'static str, level: Level, says: impl Into<String>, detail: impl Into<String>) -> Check {
        Check { id, what, level, says: says.into(), detail: detail.into(), action: None }
    }

    fn with(mut self, action: &'static str) -> Check {
        self.action = Some(action);
        self
    }

    pub fn json(&self) -> Value {
        json!({"id": self.id, "what": self.what, "level": self.level.word(), "says": self.says, "detail": self.detail, "action": self.action})
    }
}

/// What a printer of a model takes of this computer (models.json "needs"): disk with its golden
/// printer, memory while it runs, processor cores while it runs.
#[derive(Clone, Debug, PartialEq)]
pub struct Needs {
    pub disk_gb: f64,
    pub mem_gb: f64,
    pub cores: f64,
}

impl Needs {
    /// A model's, or a cautious guess for one that names none.
    pub fn of(model: &Value) -> Needs {
        let n = &model["needs"];
        Needs {
            disk_gb: n["disk_gb"].as_f64().unwrap_or(8.0),
            mem_gb: n["mem_gb"].as_f64().unwrap_or(1.0),
            cores: n["cores"].as_f64().unwrap_or(1.5),
        }
    }

    pub fn json(&self) -> Value {
        json!({"disk_gb": self.disk_gb, "mem_gb": self.mem_gb, "cores": self.cores})
    }
}

/// One emulator as found.
#[derive(Clone, Debug)]
pub struct Emulator {
    pub name: String,
    /// its path, or why it was not found
    pub found: Result<PathBuf, String>,
    /// "11.1.3", as it says about itself
    pub version: Option<String>,
}

/// The timing test's outcome.
#[derive(Clone, Debug, Default)]
pub struct Timing {
    /// how late a wait of 1 ms ends, mean and longest, in ms
    pub late_mean_ms: f64,
    pub late_max_ms: f64,
    /// two chips at rest: their clocks against this computer's (1 = real time); None: not measured
    pub chips_rate: Option<f64>,
    /// the full table (`scribbler timing --emulators`), for a report
    pub table: String,
}

/// What was found, before any judging.
#[derive(Clone, Debug, Default)]
pub struct Facts {
    pub os: String,
    pub arch: String,
    pub threads: usize,
    pub cpu: Option<String>,
    /// bytes: total, available
    pub mem: Option<(u64, u64)>,
    /// bytes free where the printers are kept
    pub disk_free: Option<u64>,
    pub disk_dir: PathBuf,
    pub emulators: Vec<Emulator>,
    /// host and how it answered (Err: why not); None: not asked
    pub internet: Option<Vec<(String, Result<(), String>)>>,
    pub proxy: Option<String>,
    /// Linux: whether the user may open the USB devices there are (None: none to try)
    pub usb_open: Option<bool>,
    /// whether the desktop's notification service is there (the GUI asks; None: not known)
    pub notifications: Option<bool>,
    /// OpenGL version the GUI got ("4.6"), "" for none; None: not asked (the command line)
    pub graphics: Option<String>,
    /// Windows: Defender's real-time scanning on (None: could not be read)
    pub defender_realtime: Option<bool>,
    /// macOS: this program carries the quarantine mark (it was let through "Open Anyway")
    pub quarantined: Option<bool>,
    pub timing: Option<Timing>,
}

/// What to check.
#[derive(Clone, Debug, Default)]
pub struct Options {
    /// leave out the 10 s test of two emulators
    pub quick: bool,
    /// a model chosen: its disk, memory and emulator needs are checked
    pub model: Option<String>,
    /// leave out the internet (tests, or a computer known to be offline)
    pub offline: bool,
    /// the GUI's own findings
    pub graphics: Option<String>,
    pub notifications: Option<bool>,
}

const GB: f64 = 1e9;

fn gb(b: u64) -> String {
    let g = b as f64 / GB;
    if g >= 100.0 {
        format!("{g:.0} GB")
    } else {
        format!("{g:.1} GB")
    }
}

// ---- judging

/// The checks for these facts; `need`: the chosen model's name and needs.
pub fn judge(f: &Facts, need: Option<(&str, &Needs, &str)>) -> Vec<Check> {
    let mut out = Vec::new();
    // processor
    let cpu = f.cpu.as_deref().map(|c| format!(", {c}")).unwrap_or_default();
    let per = "Each running printer uses about 1 to 1.5 of them: a core or a bit more for the printer's Linux board, plus a few per cent per chip when simulated, or about a tenth of a core per chip when emulated.";
    out.push(if f.threads == 0 {
        Check::new("processor", "Processor", Level::Info, "thread count unknown", per)
    } else if f.threads < 4 {
        Check::new(
            "processor",
            "Processor",
            Level::Warn,
            format!("{} threads{cpu}", f.threads),
            format!(
                "{per} With fewer than 4, printers run slower than the real thing and slow themselves down (\"your computer is busy\")."
            ),
        )
    } else {
        Check::new("processor", "Processor", Level::Ok, format!("{} threads{cpu}, {}", f.threads, f.arch), per)
    });
    // memory
    let mem_need = need.map(|(n, x, _)| (n, x.mem_gb));
    out.push(match f.mem {
        None => Check::new("memory", "Memory", Level::Info, "unknown", "A printer needs 0.5 to 2.5 GB while running, depending on the model."),
        Some((total, avail)) => {
            let says = format!("{}, {} free", gb(total), gb(avail));
            match mem_need {
                Some((name, g)) if (avail as f64) < g * GB => Check::new(
                    "memory",
                    "Memory",
                    Level::Warn,
                    says,
                    format!("The {name} needs about {g:.1} GB while running (its board's memory plus the emulators). Close some programs before starting it."),
                ),
                Some((name, g)) if (avail as f64) < 2.0 * g * GB => Check::new(
                    "memory",
                    "Memory",
                    Level::Ok,
                    says,
                    format!("The {name} needs about {g:.1} GB while running: enough for one printer. Close some programs before running two."),
                ),
                Some((name, g)) => Check::new("memory", "Memory", Level::Ok, says, format!("The {name} needs about {g:.1} GB while running.")),
                None if avail < 1_000_000_000 => Check::new(
                    "memory",
                    "Memory",
                    Level::Warn,
                    says,
                    "A printer needs 0.5 to 2.5 GB while running, depending on the model. Close some programs before starting one.",
                ),
                None => Check::new("memory", "Memory", Level::Ok, says, "A printer needs 0.5 to 2.5 GB while running, depending on the model."),
            }
        }
    });
    // disk
    let dir = f.disk_dir.display().to_string();
    out.push(match (f.disk_free, need) {
        (None, _) => Check::new("disk", "Disk", Level::Info, format!("free space in {dir} unknown"), "A printer and its golden copy take 2 to 14 GB, depending on the model."),
        (Some(free), Some((name, x, _))) if (free as f64) < x.disk_gb * GB => Check::new(
            "disk",
            "Disk",
            Level::Stop,
            format!("{} free in the printers folder ({dir})", gb(free)),
            format!(
                "The {name} and its golden printer need about {:.0} GB: the firmware, the printer's disk, and the golden copy (which shares disk blocks with it where the file system allows, otherwise the same again). Free up some space, or keep printers somewhere else (SCRIBBLER_WORK).",
                x.disk_gb
            ),
        )
        .with("choose-folder"),
        (Some(free), Some((name, x, _))) => Check::new(
            "disk",
            "Disk",
            Level::Ok,
            format!("{} free in the printers folder ({dir})", gb(free)),
            format!("The {name} and its golden printer need about {:.0} GB.", x.disk_gb),
        ),
        (Some(free), None) if free < 5_000_000_000 => Check::new(
            "disk",
            "Disk",
            Level::Warn,
            format!("{} free in the printers folder ({dir})", gb(free)),
            "A printer and its golden copy take 2 to 14 GB, depending on the model: not enough for most. Free up some space, or keep printers somewhere else (SCRIBBLER_WORK).",
        )
        .with("choose-folder"),
        (Some(free), None) => Check::new(
            "disk",
            "Disk",
            Level::Ok,
            format!("{} free in the printers folder ({dir})", gb(free)),
            "A printer and its golden copy take 2 to 14 GB, depending on the model.",
        ),
    });
    // the emulators
    out.push(emulators(f, need.map(|(_, _, e)| e)));
    out.push(Check::new(
        "virtualization",
        "Virtualization",
        Level::Info,
        "not needed",
        "QEMU translates the printers' processors (MIPS, ARM, the chips' Cortex-M) instead of running them on this computer's processor, so KVM, Hyper-V and Apple's Hypervisor aren't used, and other virtual machines won't get in the way.",
    ));
    // timing
    out.push(match &f.timing {
        None => Check::new("timing", "Timing", Level::Info, "not measured", "Same test as scribbler timing --emulators (about 15 s): how precisely this computer keeps short waits.")
            .with("measure"),
        Some(t) => {
            let chips = t.chips_rate.map(|r| format!("; two idle chips run at {r:.2}x real time")).unwrap_or_default();
            let late = t.late_mean_ms > 0.5 || t.chips_rate.is_some_and(|r| !(0.97..=1.03).contains(&r));
            Check::new(
                "timing",
                "Timing",
                if late { Level::Warn } else { Level::Ok },
                format!("1 ms waits run {:.2} ms late on average (worst {:.1} ms){chips}", t.late_mean_ms, t.late_max_ms),
                if late {
                    "Printers will slow themselves down more often (\"your computer is busy\"). Same test as scribbler timing --emulators; the results are saved for reports."
                } else {
                    "Same test as scribbler timing --emulators; the results are saved for reports."
                },
            )
            .with("measure")
        }
    });
    // graphics (the window's own finding)
    match f.graphics.as_deref() {
        None => {}
        Some("") => out.push(Check::new(
            "graphics",
            "Graphics",
            Level::Warn,
            "no OpenGL 3.3",
            "The 3D view of the printer needs OpenGL 3.3. Without it the view stays blank; everything else works.",
        )),
        Some(v) => out.push(Check::new(
            "graphics",
            "Graphics",
            Level::Ok,
            format!("OpenGL {v}, 3D view available"),
            "The 3D view needs OpenGL 3.3.",
        )),
    }
    // internet
    out.push(internet(f));
    // per system
    match f.os.as_str() {
        "linux" => {
            out.push(match f.usb_open {
                Some(true) => Check::new("usb", "USB devices", Level::Info, "your account can open this computer's USB devices", "Only needed to pass one of them (a webcam, a CAN adapter) to a printer."),
                Some(false) => Check::new(
                    "usb",
                    "USB devices",
                    Level::Info,
                    "your account can't open this computer's USB devices",
                    "Only needed to pass one of them (a webcam, a CAN adapter) to a printer. When you do, \"Allow access...\" on the USB page sets it up, once or permanently (a udev rule); it asks for your password.",
                )
                .with("usb-access"),
                None => Check::new("usb", "USB devices", Level::Info, "none found", "Only needed to pass one of this computer's USB devices to a printer."),
            });
            out.push(match f.notifications {
                Some(true) => Check::new(
                    "notifications",
                    "Notifications",
                    Level::Ok,
                    "available",
                    "Used to tell you a chip crashed when the window isn't in front.",
                ),
                Some(false) => Check::new(
                    "notifications",
                    "Notifications",
                    Level::Info,
                    "no notification service",
                    "A chip crash will only be shown in the window.",
                ),
                None => Check::new(
                    "notifications",
                    "Notifications",
                    Level::Info,
                    "not checked from the command line",
                    "The window uses desktop notifications to tell you a chip crashed.",
                ),
            });
        }
        "windows" => {
            out.push(match f.defender_realtime {
                Some(true) => Check::new(
                    "antivirus",
                    "Antivirus",
                    Level::Warn,
                    "Microsoft Defender scans files as they're written, and a printer writes its disk image constantly",
                    format!("If printers are slow, try excluding the printers folder ({}) from real-time scanning. scribbler doesn't change any security settings.", f.disk_dir.display()),
                )
                .with("copy-path"),
                Some(false) => Check::new("antivirus", "Antivirus", Level::Ok, "Defender real-time scanning is off", ""),
                None => Check::new(
                    "antivirus",
                    "Antivirus",
                    Level::Info,
                    "unknown",
                    format!("Antivirus software that scans files as they're written slows printers down: try excluding the printers folder ({}).", f.disk_dir.display()),
                )
                .with("copy-path"),
            });
            out.push(Check::new(
                "usb",
                "USB devices",
                Level::Info,
                "a device passed to a printer needs the WinUSB driver (install it with Zadig)",
                "Only for this computer's own USB devices; the printers' emulated USB needs nothing.",
            ));
        }
        "macos" => {
            out.push(match f.quarantined {
                Some(true) => Check::new(
                    "quarantine",
                    "Opened",
                    Level::Ok,
                    "scribbler was allowed in Privacy & Security (\"Open Anyway\")",
                    "Its emulators can start too.",
                ),
                _ => Check::new("quarantine", "Opened", Level::Ok, "scribbler isn't quarantined", "Its emulators can start too."),
            });
            out.push(Check::new(
                "notifications",
                "Notifications",
                Level::Info,
                "macOS asks the first time scribbler sends one",
                "Nothing to do now. Used to tell you a chip crashed when the window isn't in front.",
            ));
        }
        _ => {}
    }
    out
}

fn emulators(f: &Facts, needed: Option<&str>) -> Check {
    let short = |n: &str| n.trim_start_matches("qemu-system-").to_string();
    let missing: Vec<&Emulator> = f.emulators.iter().filter(|e| e.found.is_err()).collect();
    let found: Vec<&Emulator> = f.emulators.iter().filter(|e| e.found.is_ok()).collect();
    let old: Vec<&Emulator> = found.iter().copied().filter(|e| e.version.as_deref().is_some_and(|v| v != QEMU_VERSION)).collect();
    let names = |l: &[&Emulator]| l.iter().map(|e| short(&e.name)).collect::<Vec<_>>().join(", ");
    let what = "They run the boards and chips scribbler emulates; nothing else is needed.";
    if found.is_empty() {
        return Check::new(
            "emulators",
            "The emulators",
            Level::Stop,
            "none found",
            format!(
                "No printer can start without them. {}",
                missing.first().and_then(|e| e.found.as_ref().err()).cloned().unwrap_or_default()
            ),
        );
    }
    if let Some(n) = needed.filter(|n| missing.iter().any(|e| e.name == *n)) {
        return Check::new(
            "emulators",
            "The emulators",
            Level::Stop,
            format!("{} is missing (found: {})", short(n), names(&found)),
            "The chosen printer's board runs in it. Reinstall scribbler.",
        );
    }
    let says = format!("found: {} (QEMU {})", names(&found), found.iter().find_map(|e| e.version.clone()).unwrap_or_else(|| "?".into()));
    if !old.is_empty() {
        return Check::new(
            "emulators",
            "The emulators",
            Level::Warn,
            says,
            format!(
                "{} {} not the version scribbler expects (QEMU {QEMU_VERSION}). Reinstall scribbler.",
                names(&old),
                if old.len() == 1 { "is" } else { "are" }
            ),
        );
    }
    if !missing.is_empty() {
        return Check::new(
            "emulators",
            "The emulators",
            Level::Info,
            says,
            format!("{what} Missing: {} (only needed for printers with that processor).", names(&missing)),
        );
    }
    Check::new("emulators", "The emulators", Level::Ok, says, what)
}

fn internet(f: &Facts) -> Check {
    let proxy = f.proxy.as_deref().map(|p| format!(" Downloads use the proxy {p}.")).unwrap_or_default();
    let Some(hosts) = &f.internet else {
        return Check::new(
            "internet",
            "Internet",
            Level::Info,
            "not checked",
            format!("Only needed to download a maker's firmware.{proxy}"),
        );
    };
    let bad: Vec<&(String, Result<(), String>)> = hosts.iter().filter(|(_, r)| r.is_err()).collect();
    let good: Vec<&str> = hosts.iter().filter(|(_, r)| r.is_ok()).map(|(h, _)| h.as_str()).collect();
    if bad.is_empty() {
        Check::new(
            "internet",
            "Internet",
            Level::Ok,
            format!("{} reachable", good.join(", ")),
            format!(
                "Only the servers the printers' firmware comes from were contacted (one HEAD request each); nothing else is sent.{proxy}"
            ),
        )
    } else {
        Check::new(
            "internet",
            "Internet",
            Level::Warn,
            format!(
                "{} not reachable{}",
                bad.iter().map(|(h, _)| h.as_str()).collect::<Vec<_>>().join(", "),
                if good.is_empty() { String::new() } else { format!(" ({} reachable)", good.join(", ")) }
            ),
            format!(
                "Needed to download firmware from there ({}). You can download the file on another computer and add it instead.{proxy}",
                bad.iter().map(|(_, r)| r.as_ref().err().cloned().unwrap_or_default()).collect::<Vec<_>>().join("; ")
            ),
        )
    }
}

/// The worst level, as `scribbler doctor`'s exit status: 0 fine, 1 a warning, 2 a stop.
pub fn exit_code(checks: &[Check]) -> i32 {
    match checks.iter().map(|c| c.level).max() {
        Some(Level::Stop) => 2,
        Some(Level::Warn) => 1,
        _ => 0,
    }
}

/// The checks as text, a line each (the command line's, and the window's "Copy the results").
pub fn text(checks: &[Check]) -> String {
    text_of(&json!({"checks": checks.iter().map(Check::json).collect::<Vec<_>>(), "exit": exit_code(checks)}))
}

/// The same of a result as JSON (`run`'s, or the kept one).
pub fn text_of(v: &Value) -> String {
    let mut s = String::from("Your computer\n");
    for c in v["checks"].as_array().into_iter().flatten() {
        s.push_str(&format!(
            "  {:<5} {:<15} {}\n",
            c["level"].as_str().unwrap_or(""),
            c["id"].as_str().unwrap_or(""),
            c["says"].as_str().unwrap_or("")
        ));
    }
    s.push_str(match v["exit"].as_i64().unwrap_or(0) {
        0 => "All good\n",
        1 => "Ready, with warnings (details: --json, or step 1 in the window)\n",
        _ => "A problem here stops printers from running (see the lines marked stop)\n",
    });
    s
}

// ---- gathering

/// The hosts the shipped models fetch their firmware from (and the families' factory packages,
/// and Creality's catalogue): asked by the internet check, nothing else.
pub fn fetch_hosts() -> Vec<String> {
    let mut urls: Vec<String> = Vec::new();
    for m in crate::machine::models().as_array().into_iter().flatten() {
        let f = &m["firmware"]["fetch"];
        if let Some(u) = f["url"].as_str() {
            urls.push(u.to_string());
        } else if f.is_string() || f["series"].is_string() {
            urls.push("https://admin.crealitycloud.com/".into());
            urls.push("https://file2-cdn.creality.com/".into());
        }
    }
    for fam in [nocry_core::boards::FamilyId::Nebula, nocry_core::boards::FamilyId::K1] {
        urls.push(nocry_core::boards::family(fam).boot.url.to_string());
    }
    let mut hosts: Vec<String> = urls.iter().filter_map(|u| host_of(u)).collect();
    hosts.sort();
    hosts.dedup();
    hosts
}

/// "file2-cdn.creality.com" of "https://file2-cdn.creality.com/file/...".
pub fn host_of(url: &str) -> Option<String> {
    let rest = url.strip_prefix("https://").or_else(|| url.strip_prefix("http://"))?;
    let h = rest.split(['/', '?', '#']).next()?.rsplit('@').next()?;
    let h = h.split(':').next()?;
    (!h.is_empty()).then(|| h.to_ascii_lowercase())
}

/// Each host asked once, all at once, up to 10 s each: any HTTP answer counts.
fn ask_hosts(hosts: &[String]) -> Vec<(String, Result<(), String>)> {
    let handles: Vec<_> = hosts
        .iter()
        .map(|h| {
            let h = h.clone();
            std::thread::spawn(move || {
                let url = format!("https://{h}/");
                let agent = crate::fetch::agent(&url, Duration::from_secs(10));
                let r = match agent.head(&url).call() {
                    Ok(_) | Err(ureq::Error::Status(_, _)) => Ok(()),
                    Err(ureq::Error::Transport(t)) => Err(t.kind().to_string()),
                };
                (h, r)
            })
        })
        .collect();
    handles.into_iter().filter_map(|t| t.join().ok()).collect()
}

/// The nearest folder of `p` that exists (the work folder before the first printer may not).
fn existing(p: &Path) -> PathBuf {
    let mut p = p.to_path_buf();
    while !p.exists() {
        match p.parent() {
            Some(q) if q != p => p = q.to_path_buf(),
            _ => break,
        }
    }
    p
}

/// What an emulator says it is: "11.1.3" of "QEMU emulator version 11.1.3 (...)".
pub fn qemu_version(said: &str) -> Option<String> {
    let rest = said.split("version ").nth(1)?;
    let v: String = rest.chars().take_while(|c| c.is_ascii_digit() || *c == '.').collect();
    (!v.is_empty()).then_some(v)
}

/// A program's output, given up after `limit` (an emulator that hangs must not hold the check).
fn output_within(cmd: &mut std::process::Command, limit: Duration) -> Option<String> {
    use std::process::Stdio;
    let mut child = cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().ok()?;
    let mut out = child.stdout.take()?;
    let reader = std::thread::spawn(move || {
        let mut s = String::new();
        let _ = std::io::Read::read_to_string(&mut out, &mut s);
        s
    });
    let until = Instant::now() + limit;
    loop {
        match child.try_wait() {
            Ok(Some(_)) => break,
            Ok(None) if Instant::now() < until => std::thread::sleep(Duration::from_millis(20)),
            _ => {
                let _ = child.kill();
                let _ = child.wait();
                return None;
            }
        }
    }
    reader.join().ok()
}

pub const EMULATORS: [&str; 4] = ["qemu-system-mipsel", "qemu-system-arm", "qemu-system-aarch64", "qemu-system-riscv64"];

fn find_emulators() -> Vec<Emulator> {
    EMULATORS
        .iter()
        .map(|n| {
            let found = paths::emulator(n).map_err(|e| format!("{e:#}"));
            let version = found
                .as_ref()
                .ok()
                .and_then(|p| output_within(std::process::Command::new(p).arg("--version"), Duration::from_secs(5)))
                .and_then(|s| qemu_version(&s));
            Emulator { name: n.to_string(), found, version }
        })
        .collect()
}

/// 200 waits of 1 ms: how late they end (this program's own sleep, as the emulators' waits rest on the same timers).
pub fn sleep_lateness() -> (f64, f64) {
    let (mut sum, mut max) = (0.0f64, 0.0f64);
    let n = 200;
    for _ in 0..n {
        let t = Instant::now();
        std::thread::sleep(Duration::from_millis(1));
        let late = (t.elapsed().as_secs_f64() * 1e3 - 1.0).max(0.0);
        sum += late;
        max = max.max(late);
    }
    (sum / n as f64, max)
}

/// The chips' clock rate of `scribbler timing --emulators`'s table: the row of the emulators as a
/// printer's are started (the last row on Linux and Windows; "as started" on macOS), the mean of chip a and b.
pub fn chips_rate(table: &str) -> Option<f64> {
    let mut rows: Vec<(String, f64)> = Vec::new();
    let mut inside = false;
    for l in table.lines() {
        if l.starts_with("Two chips' emulators") {
            inside = true;
            continue;
        }
        if !inside || l.len() < 33 || !l.starts_with("  ") {
            continue;
        }
        let (name, rest) = l.split_at(32.min(l.len()));
        let nums: Vec<f64> = rest.split_whitespace().take(2).filter_map(|w| w.parse().ok()).collect();
        if nums.len() == 2 {
            rows.push((name.trim().to_string(), (nums[0] + nums[1]) / 2.0));
        }
    }
    rows.iter().find(|(n, _)| n == "as started (wr)").or(rows.last()).map(|(_, r)| *r)
}

/// The timing test: the quick wait test, and with `emulators` two chips' emulators at rest (10 s).
/// `table`: `scribbler timing --emulators`'s output, measured by the caller in a process of its
/// own (the window: as a printer is started), read instead of measuring here.
pub fn timing(emulators: bool, table: Option<String>) -> Timing {
    let (late_mean_ms, late_max_ms) = sleep_lateness();
    let mut t = Timing { late_mean_ms, late_max_ms, chips_rate: None, table: table.unwrap_or_default() };
    if emulators && t.table.is_empty() {
        let mut buf: Vec<u8> = Vec::new();
        let r = crate::timing::report(true, 10, None, &mut buf);
        t.table = String::from_utf8_lossy(&buf).to_string();
        if let Err(e) = r {
            t.table.push_str(&format!("\nfailed: {e:#}\n"));
        }
    }
    t.chips_rate = chips_rate(&t.table);
    t
}

fn cpu_name() -> Option<String> {
    #[cfg(target_os = "linux")]
    {
        let s = std::fs::read_to_string("/proc/cpuinfo").ok()?;
        return s
            .lines()
            .find(|l| l.starts_with("model name") || l.starts_with("Model") || l.starts_with("Hardware"))
            .and_then(|l| l.split_once(':'))
            .map(|(_, v)| v.split_whitespace().collect::<Vec<_>>().join(" "));
    }
    #[cfg(target_os = "macos")]
    {
        return output_within(
            std::process::Command::new("/usr/sbin/sysctl").args(["-n", "machdep.cpu.brand_string"]),
            Duration::from_secs(3),
        )
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    }
    #[cfg(windows)]
    {
        return std::env::var("PROCESSOR_IDENTIFIER").ok();
    }
    #[allow(unreachable_code)]
    None
}

/// Memory: total and available, in bytes.
pub fn memory() -> Option<(u64, u64)> {
    #[cfg(target_os = "linux")]
    {
        return meminfo(&std::fs::read_to_string("/proc/meminfo").ok()?);
    }
    #[cfg(target_os = "macos")]
    {
        let total: u64 = output_within(std::process::Command::new("/usr/sbin/sysctl").args(["-n", "hw.memsize"]), Duration::from_secs(3))?
            .trim()
            .parse()
            .ok()?;
        let vm = output_within(&mut std::process::Command::new("/usr/bin/vm_stat"), Duration::from_secs(3))?;
        return Some((total, vm_stat_free(&vm)?));
    }
    #[cfg(windows)]
    {
        #[repr(C)]
        struct MemoryStatusEx {
            length: u32,
            load: u32,
            total_phys: u64,
            avail_phys: u64,
            total_page: u64,
            avail_page: u64,
            total_virtual: u64,
            avail_virtual: u64,
            avail_ext_virtual: u64,
        }
        #[link(name = "kernel32")]
        extern "system" {
            fn GlobalMemoryStatusEx(m: *mut MemoryStatusEx) -> i32;
        }
        let mut m = MemoryStatusEx {
            length: std::mem::size_of::<MemoryStatusEx>() as u32,
            load: 0,
            total_phys: 0,
            avail_phys: 0,
            total_page: 0,
            avail_page: 0,
            total_virtual: 0,
            avail_virtual: 0,
            avail_ext_virtual: 0,
        };
        return (unsafe { GlobalMemoryStatusEx(&mut m) } != 0).then_some((m.total_phys, m.avail_phys));
    }
    #[allow(unreachable_code)]
    None
}

/// /proc/meminfo's MemTotal and MemAvailable, in bytes.
pub fn meminfo(text: &str) -> Option<(u64, u64)> {
    let kb = |key: &str| -> Option<u64> {
        text.lines().find(|l| l.starts_with(key))?.split_whitespace().nth(1)?.parse::<u64>().ok().map(|k| k * 1024)
    };
    Some((kb("MemTotal:")?, kb("MemAvailable:").or_else(|| kb("MemFree:"))?))
}

/// macOS's vm_stat: free, inactive and speculative pages, in bytes.
pub fn vm_stat_free(text: &str) -> Option<u64> {
    let page: u64 = text.lines().next()?.split("page size of ").nth(1)?.split_whitespace().next()?.parse().ok()?;
    let pages = |key: &str| -> u64 {
        text.lines()
            .find(|l| l.starts_with(key))
            .and_then(|l| l.split(':').nth(1))
            .and_then(|v| v.trim().trim_end_matches('.').parse().ok())
            .unwrap_or(0)
    };
    Some((pages("Pages free") + pages("Pages inactive") + pages("Pages speculative")) * page)
}

/// Bytes free to this user in the file system that holds `dir`.
pub fn disk_free(dir: &Path) -> Option<u64> {
    #[cfg(unix)]
    {
        use std::os::unix::ffi::OsStrExt;
        let c = std::ffi::CString::new(dir.as_os_str().as_bytes()).ok()?;
        let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
        if unsafe { libc::statvfs(c.as_ptr(), &mut s) } != 0 {
            return None;
        }
        #[allow(clippy::unnecessary_cast)]
        return Some(s.f_bavail as u64 * s.f_frsize as u64);
    }
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        #[link(name = "kernel32")]
        extern "system" {
            fn GetDiskFreeSpaceExW(dir: *const u16, free_to_caller: *mut u64, total: *mut u64, free: *mut u64) -> i32;
        }
        let w: Vec<u16> = dir.as_os_str().encode_wide().chain(std::iter::once(0)).collect();
        let (mut avail, mut total, mut free) = (0u64, 0u64, 0u64);
        return (unsafe { GetDiskFreeSpaceExW(w.as_ptr(), &mut avail, &mut total, &mut free) } != 0).then_some(avail);
    }
    #[allow(unreachable_code)]
    {
        let _ = dir;
        None
    }
}

/// Linux: whether the user may open the USB devices there are (None: none there).
fn usb_open() -> Option<bool> {
    #[cfg(target_os = "linux")]
    {
        let mut any = None;
        for bus in std::fs::read_dir("/dev/bus/usb").ok()?.flatten() {
            for dev in std::fs::read_dir(bus.path()).into_iter().flatten().flatten() {
                let ok = crate::usbhost::can_open(&dev.path());
                if ok {
                    return Some(true);
                }
                any = Some(false);
            }
        }
        return any;
    }
    #[allow(unreachable_code)]
    None
}

/// Windows: Defender's real-time scanning, read through PowerShell (read only); None when not told.
fn defender_realtime() -> Option<bool> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        let out = output_within(
            // (CREATE_NO_WINDOW: no console flashing up over the launcher)
            std::process::Command::new("powershell").creation_flags(0x0800_0000).args([
                "-NoProfile",
                "-NonInteractive",
                "-Command",
                "(Get-MpPreference).DisableRealtimeMonitoring",
            ]),
            Duration::from_secs(10),
        )?;
        return match out.trim() {
            "False" => Some(true),
            "True" => Some(false),
            _ => None,
        };
    }
    #[allow(unreachable_code)]
    None
}

/// macOS: whether this program carries the quarantine mark.
fn quarantined() -> Option<bool> {
    #[cfg(target_os = "macos")]
    {
        let me = paths::own_exe().ok()?;
        let s = std::process::Command::new("/usr/bin/xattr").arg("-p").arg("com.apple.quarantine").arg(&me).output().ok()?;
        return Some(s.status.success());
    }
    #[allow(unreachable_code)]
    None
}

/// Everything found about this computer (a few seconds; the emulators' timing ten more unless quick).
pub fn gather(o: &Options) -> Facts {
    let disk_dir = paths::work();
    let net = (!o.offline).then(|| std::thread::spawn(|| ask_hosts(&fetch_hosts())));
    let timing = (!o.quick).then(|| timing(true, None));
    Facts {
        os: std::env::consts::OS.into(),
        arch: std::env::consts::ARCH.into(),
        threads: std::thread::available_parallelism().map(|n| n.get()).unwrap_or(0),
        cpu: cpu_name(),
        mem: memory(),
        disk_free: disk_free(&existing(&disk_dir)),
        disk_dir,
        emulators: find_emulators(),
        internet: net.and_then(|t| t.join().ok()),
        proxy: crate::fetch::proxy_shown(),
        usb_open: usb_open(),
        notifications: o.notifications.or_else(|| {
            // without the window: the session's message bus at least is there (Linux)
            (cfg!(target_os = "linux") && std::env::var_os("DBUS_SESSION_BUS_ADDRESS").is_none()).then_some(false)
        }),
        graphics: o.graphics.clone(),
        defender_realtime: defender_realtime(),
        quarantined: quarantined(),
        timing,
    }
}

/// The chosen model's name, needs and board's emulator.
fn model_need(model: &str) -> anyhow::Result<(String, Needs, String)> {
    let m = crate::machine::model(model).ok_or_else(|| anyhow::anyhow!("unknown model {model} (see scribbler models --all)"))?;
    let emu = crate::board::Board::of_model(&m).map(|b| b.emulator().to_string()).unwrap_or_default();
    Ok((m["name"].as_str().unwrap_or(model).to_string(), Needs::of(&m), emu))
}

/// Where the last result is kept, for the printer report and the wizard's next start.
pub fn kept_path() -> PathBuf {
    paths::work().join("host-check.json")
}

/// The checks as JSON: {"checks", "exit", "model", "needs", "when", "facts": {...}, "timing_table"}.
pub fn as_json(f: &Facts, checks: &[Check], need: Option<&(String, Needs, String)>) -> Value {
    json!({
        "checks": checks.iter().map(Check::json).collect::<Vec<_>>(),
        "exit": exit_code(checks),
        "model": need.map(|n| n.0.clone()),
        "needs": need.map(|n| n.1.json()),
        "when": std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0),
        "version": env!("CARGO_PKG_VERSION"),
        "facts": {
            "os": f.os, "arch": f.arch, "threads": f.threads, "cpu": f.cpu,
            "mem_total": f.mem.map(|m| m.0), "mem_available": f.mem.map(|m| m.1),
            "disk_free": f.disk_free, "work": f.disk_dir.display().to_string(),
            "emulators": f.emulators.iter().map(|e| json!({"name": e.name, "path": e.found.as_ref().ok().map(|p| p.display().to_string()), "version": e.version})).collect::<Vec<_>>(),
            "proxy": f.proxy.is_some(),
        },
        "timing_table": f.timing.as_ref().map(|t| t.table.clone()).filter(|t| !t.is_empty()),
    })
}

/// Gathers, judges, keeps the result (`kept_path`) and gives it as JSON.
pub fn run(o: &Options) -> anyhow::Result<Value> {
    let need = o.model.as_deref().map(model_need).transpose()?;
    let f = gather(o);
    let checks = judge(&f, need.as_ref().map(|(n, x, e)| (n.as_str(), x, e.as_str())));
    let v = as_json(&f, &checks, need.as_ref());
    keep(&v);
    Ok(v)
}

/// The last result kept, written with a timing check of the GUI's background test put in.
pub fn keep(v: &Value) {
    let p = kept_path();
    if let Some(d) = p.parent() {
        let _ = std::fs::create_dir_all(d);
    }
    let _ = std::fs::write(&p, serde_json::to_string_pretty(v).unwrap_or_default());
}

/// The last result kept, if any.
pub fn kept() -> Option<Value> {
    serde_json::from_slice(&std::fs::read(kept_path()).ok()?).ok()
}

/// The timing check alone (the window runs it in the background while the user goes on), put
/// into the kept result.
pub fn run_timing(emulators: bool, table: Option<String>) -> Value {
    let f = Facts { timing: Some(timing(emulators, table)), ..Default::default() };
    let c = judge(&f, None).into_iter().find(|c| c.id == "timing").map(|c| c.json()).unwrap_or(Value::Null);
    let table = f.timing.as_ref().map(|t| t.table.clone()).unwrap_or_default();
    if let Some(mut k) = kept() {
        if let Some(list) = k["checks"].as_array_mut() {
            match list.iter_mut().find(|x| x["id"] == "timing") {
                Some(x) => *x = c.clone(),
                None => list.push(c.clone()),
            }
        }
        if !table.is_empty() {
            k["timing_table"] = json!(table);
        }
        let worst = k["checks"].as_array().into_iter().flatten().map(|x| match x["level"].as_str() {
            Some("stop") => 2,
            Some("warn") => 1,
            _ => 0,
        });
        k["exit"] = json!(worst.max().unwrap_or(0));
        keep(&k);
    }
    json!({"check": c, "timing_table": table})
}

#[cfg(test)]
mod tests;
