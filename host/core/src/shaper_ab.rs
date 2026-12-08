//! The A/B test of input shapers (`scribbler shaper-ab GOLDEN ...`): the same moves with no
//! shaper, with Klipper's SHAPER_CALIBRATE, and with a calibration of your own, each judged by the
//! vibration recorder (vib.rs). Once tools/shaper-ab.py, which now only calls this.
//!
//! For each variant and repeat, one after the other (one printer at a time):
//! 1. a copy of the golden printer (`create NAME from=GOLDEN` with the --set settings), marked
//!    `made_by: shaper-ab` and named `shaper-ab-<variant>-<repeat>-<n>`, started (or --start-cmd);
//! 2. the calibration, with the recorder on, and Klipper's own CPU time read from the printer's
//!    /proc before and after (over our adb):
//!    - none: `SET_INPUT_SHAPER SHAPER_FREQ_X=0 SHAPER_FREQ_Y=0` (shaping off);
//!    - klipper: `SHAPER_CALIBRATE` with its defaults, then its recommended shapers set with
//!      SET_INPUT_SHAPER (from Klipper's messages, else from printer.cfg's saved block, read only);
//!    - custom: your G-code lines (--custom-gcode) and/or your command (--custom-cmd, `{id}`: the
//!      copy's id), run through the platform's shell;
//! 3. the moves (--gcode FILE through `run-test`, else a built-in pattern of sharp moves and
//!    pauses) with the recorder on;
//! 4. stopped and deleted (--keep keeps them).
//!
//! The report (DIR/report.json and a table): per variant, each figure's mean, min, max and
//! spread over the repeats. What is measured is the model's vibration of the head, not a real
//! printer's; Klipper's CPU time is the emulated processor's. Shaper settings go only through
//! Klipper's own commands or yours: nothing here edits a printer's files.
//!
//! Progress: each step as an event (`--progress json`: a JSON line each on stdout). Stopping: a
//! line "stop-after" (after the run under way) or "stop-now" (the copy in use stopped and deleted)
//! on stdin; Ctrl+C counts as stop-now where the platform lets a program see it (not Windows).
//! One comparison at a time on this computer (a lock in the work folder). Copies a comparison
//! left behind (a crash) are found by their mark only: `--leftovers`, `--delete-leftovers`.

use crate::machine::{self, Machine};
use crate::tools::{self, Verdict, Waiting, Want};
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU8, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

/// The mark in a copy's metadata ("made_by").
pub const MARK: &str = "shaper-ab";
pub const CPU_LABEL: &str = "emulated CPU - not comparable to real hardware in absolute terms";
pub const VARIANTS: [&str; 3] = ["none", "klipper", "custom"];

#[derive(Clone, Debug)]
pub struct Options {
    pub golden: String,
    pub variants: Vec<String>,
    pub repeats: u32,
    pub custom_gcode: Option<PathBuf>,
    pub custom_cmd: Option<String>,
    pub gcode: Option<PathBuf>,
    /// settings of the copies, KEY=VALUE (as `scribbler set`)
    pub set: Vec<String>,
    pub start_cmd: Option<String>,
    pub cfg_path: String,
    pub center: [f64; 2],
    pub span: f64,
    pub speed: f64,
    pub accel: f64,
    pub ready_timeout: Duration,
    pub print_timeout: Duration,
    pub calibration_timeout: Duration,
    pub out: PathBuf,
    pub keep: bool,
    /// the synchronised export beside each recording (fsx.rs), and the VFA figures from it
    pub export: bool,
}

impl Default for Options {
    fn default() -> Options {
        Options {
            golden: String::new(),
            variants: vec!["none".into(), "klipper".into()],
            repeats: 3,
            custom_gcode: None,
            custom_cmd: None,
            gcode: None,
            set: Vec::new(),
            start_cmd: None,
            cfg_path: "/usr/data/printer_data/config/printer.cfg".into(),
            center: [110.0, 110.0],
            span: 60.0,
            speed: 250.0,
            accel: 10000.0,
            ready_timeout: Duration::from_secs(40 * 60),
            print_timeout: Duration::from_secs(2 * 3600),
            calibration_timeout: Duration::from_secs(7200),
            out: default_out(),
            keep: false,
            export: false,
        }
    }
}

/// Documents/scribbler/shaper-ab-<time> in the home folder, else in the current one.
pub fn default_out() -> PathBuf {
    let home = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")).map(PathBuf::from);
    let docs = home.map(|h| h.join("Documents")).filter(|d| d.is_dir());
    let name = format!("shaper-ab-{}", stamp());
    match docs {
        Some(d) => d.join("scribbler").join(name),
        None => PathBuf::from(name),
    }
}

/// Now as YYYYMMDD-HHMMSS (UTC: no time zone is known here without asking the system).
fn stamp() -> String {
    let s = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0);
    let (days, rest) = (s.div_euclid(86400), s.rem_euclid(86400));
    // (days since 1970-01-01 to a date: Howard Hinnant's civil_from_days)
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + i64::from(m <= 2);
    format!("{y:04}{m:02}{d:02}-{:02}{:02}{:02}", rest / 3600, rest / 60 % 60, rest % 60)
}

// ---- stopping

/// How a comparison is stopped from outside: after the run under way, or now (the copy in use
/// is stopped, then deleted by the run).
#[derive(Default)]
pub struct Control {
    flag: AtomicU8,
    current: Mutex<Option<String>>,
}

pub const GO: u8 = 0;
pub const STOP_AFTER: u8 = 1;
pub const STOP_NOW: u8 = 2;

impl Control {
    pub fn stop_after(&self) {
        let _ = self.flag.compare_exchange(GO, STOP_AFTER, Ordering::SeqCst, Ordering::SeqCst);
    }

    /// Stops now: the copy in use is switched off at once (what waits on it then ends).
    pub fn stop_now(&self) {
        self.flag.store(STOP_NOW, Ordering::SeqCst);
        let id = self.current.lock().unwrap().clone();
        if let Some(id) = id {
            if let Ok(m) = Machine::open(&id) {
                let _ = m.stop();
            }
        }
    }

    pub fn state(&self) -> u8 {
        self.flag.load(Ordering::SeqCst)
    }

    fn now(&self) -> bool {
        self.state() == STOP_NOW
    }

    fn using(&self, id: Option<&str>) {
        *self.current.lock().unwrap() = id.map(str::to_string);
    }

    /// Reads "stop-after" / "stop-now" lines from stdin until it ends (an end means nothing).
    pub fn listen_stdin(self: &Arc<Self>) {
        let c = Arc::clone(self);
        std::thread::spawn(move || {
            use std::io::BufRead;
            for line in std::io::stdin().lock().lines() {
                match line.as_deref().map(str::trim) {
                    Ok("stop-after") => c.stop_after(),
                    Ok("stop-now") => c.stop_now(),
                    Ok(_) => {}
                    Err(_) => break,
                }
            }
        });
    }

    /// Ctrl+C as stop-now (Unix; elsewhere it ends the program as it always does).
    pub fn listen_interrupt(self: &Arc<Self>) {
        #[cfg(unix)]
        {
            static HIT: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
            extern "C" fn on_int(_: libc::c_int) {
                HIT.store(true, Ordering::SeqCst);
            }
            // SAFETY: the handler only stores into an atomic, which is safe in a signal handler.
            unsafe {
                libc::signal(libc::SIGINT, on_int as *const () as libc::sighandler_t);
            }
            let c = Arc::clone(self);
            std::thread::spawn(move || loop {
                if HIT.swap(false, Ordering::SeqCst) {
                    eprintln!("shaper-ab: stopping now (Ctrl+C)");
                    c.stop_now();
                }
                std::thread::sleep(Duration::from_millis(200));
            });
        }
    }
}

// ---- one comparison at a time

/// The lock that lets one comparison run at a time: held while the returned file is open.
pub fn lock() -> Result<std::fs::File> {
    let path = crate::paths::work().join("shaper-ab.lock");
    if let Some(d) = path.parent() {
        std::fs::create_dir_all(d)?;
    }
    let f =
        std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(&path).with_context(|| format!("{}", path.display()))?;
    match f.try_lock() {
        Ok(()) => Ok(f),
        Err(std::fs::TryLockError::WouldBlock) => bail!("another input-shaper comparison is running on this computer: one at a time"),
        Err(std::fs::TryLockError::Error(e)) => Err(e).with_context(|| format!("{}", path.display())),
    }
}

/// Whether a comparison runs now (its lock is held).
pub fn running() -> bool {
    lock().is_err()
}

/// The copies a comparison made and left (found by their mark only): {"id", "name", "running"}.
pub fn leftovers() -> Vec<Value> {
    machine::list()
        .iter()
        .filter(|m| m.meta["made_by"] == MARK)
        .map(|m| json!({"id": m.id, "name": m.name(), "running": m.running()}))
        .collect()
}

/// Deletes the copies left (switched off first). Not while a comparison runs: its copy is one of them.
pub fn delete_leftovers(say: &mut dyn FnMut(&str)) -> Result<Vec<String>> {
    let _held = lock().context("not while a comparison runs")?;
    let mut gone = Vec::new();
    for l in leftovers() {
        let id = l["id"].as_str().unwrap_or("").to_string();
        let m = Machine::open(&id)?;
        if m.meta["made_by"] != MARK {
            continue;
        }
        if m.running() {
            say(&format!("{id}: switching off"));
            m.stop()?;
            tools::wait(&id, Want::Off, Waiting { timeout: Duration::from_secs(600), ..Waiting::default() }, &mut |_| {})?;
        }
        Machine::open(&id)?.delete()?;
        say(&format!("{id}: deleted"));
        gone.push(id);
    }
    Ok(gone)
}

// ---- the parts of a run

/// `--set KEY=VALUE` words as settings (as `scribbler set` reads them).
pub fn settings(set: &[String]) -> Result<Value> {
    let mut v = json!({});
    for a in set {
        let Some((k, val)) = a.split_once('=') else { bail!("--set {a}: KEY=VALUE") };
        v[k] = match val.parse::<f64>() {
            Ok(n) if val.parse::<i64>().is_ok() => json!(n as i64),
            Ok(n) => json!(n),
            Err(_) if val == "null" => Value::Null,
            Err(_) => json!(val),
        };
    }
    Ok(v)
}

/// The built-in moves: sharp out-and-back moves in X, Y and diagonally, each followed by a pause to settle in.
pub fn pattern(center: [f64; 2], span: f64, speed: f64, accel: f64) -> Vec<String> {
    let (cx, cy) = (center[0], center[1]);
    let f = speed * 60.0;
    let mut lines = vec![
        "G28".to_string(),
        "G90".into(),
        format!("M204 S{}", accel as i64),
        "G1 Z5 F600".into(),
        format!("G1 X{cx:.1} Y{cy:.1} F{}", f as i64),
        "G4 P500".into(),
    ];
    let moves = [(span, 0.0), (0.0, span), (span * 0.7, span * 0.7), (span * 0.7, -span * 0.7), (span / 4.0, 0.0), (0.0, span / 4.0)];
    for _ in 0..3 {
        for (dx, dy) in moves {
            for sign in [1.0, -1.0] {
                lines.push(format!("G1 X{:.2} Y{:.2} F{}", cx + sign * dx / 2.0, cy + sign * dy / 2.0, f as i64));
                lines.push("G4 P400".into());
            }
            lines.push(format!("G1 X{cx:.1} Y{cy:.1} F{}", f as i64));
            lines.push("G4 P400".into());
        }
    }
    lines.push("M400".into());
    lines
}

/// A command of the user's through the platform's shell ({id}: the copy's id, quoted for it).
fn shell(cmd: &str, id: &str) -> std::process::Command {
    if cfg!(windows) {
        let mut c = std::process::Command::new("cmd");
        c.arg("/C").arg(cmd.replace("{id}", &format!("\"{id}\"")));
        c
    } else {
        let mut c = std::process::Command::new("sh");
        c.arg("-c").arg(cmd.replace("{id}", &format!("'{}'", id.replace('\'', "'\\''"))));
        c
    }
}

/// Klipper's processor time so far, s (utime + stime of the klippy processes), from the printer's /proc over our adb; None: not readable.
fn klipper_cpu(m: &Machine) -> Option<f64> {
    let c = crate::adb::Connection::to(m).ok()?;
    let (out, code) = c.run_status("for d in /proc/[0-9]*; do grep -q klippy.py $d/cmdline 2>/dev/null && cat $d/stat; done; getconf CLK_TCK 2>/dev/null || echo 100").ok()?;
    let text = String::from_utf8_lossy(&out);
    let lines: Vec<&str> = text.lines().filter(|l| !l.trim().is_empty()).collect();
    if code.unwrap_or(0) != 0 || lines.is_empty() {
        return None;
    }
    let tck: f64 = lines[lines.len() - 1].trim().parse().unwrap_or(100.0);
    let mut total = 0u64;
    for l in &lines[..lines.len() - 1] {
        let f: Vec<&str> = l.rsplit_once(')').map(|(_, r)| r).unwrap_or("").split_whitespace().collect();
        if f.len() > 13 {
            total += f[11].parse::<u64>().unwrap_or(0) + f[12].parse::<u64>().unwrap_or(0);
            // utime, stime: fields 14 and 15 of stat
        }
    }
    Some(total as f64 / tck)
}

/// The shapers SHAPER_CALIBRATE recommended, from text (Klipper's messages): {axis: (type, freq)}.
pub fn recommended_in(text: &str) -> Vec<(String, String, f64)> {
    let re = regex::Regex::new(r"Recommended shaper_type_([xy]) = (\w+), shaper_freq_([xy]) = ([0-9.]+) Hz").unwrap();
    let mut out: Vec<(String, String, f64)> = Vec::new();
    for c in re.captures_iter(text) {
        if c[1] != c[3] {
            continue;
        }
        let f = c[4].parse().unwrap_or(0.0);
        out.retain(|(a, _, _)| a != &c[1]);
        out.push((c[1].to_string(), c[2].to_string(), f));
    }
    out.sort_by(|a, b| a.0.cmp(&b.0));
    out
}

/// ... from printer.cfg's saved block (#*# shaper_type_x = ...).
pub fn saved_in(text: &str) -> Vec<(String, String, f64)> {
    let re = regex::Regex::new(r"#\*#\s*shaper_(type|freq)_([xy])\s*=\s*(\S+)").unwrap();
    let mut out = Vec::new();
    for axis in ["x", "y"] {
        let (mut t, mut f) = (None, None);
        for c in re.captures_iter(text) {
            if &c[2] == axis {
                if &c[1] == "type" {
                    t = Some(c[3].to_string())
                } else {
                    f = c[3].parse::<f64>().ok()
                }
            }
        }
        if let (Some(t), Some(f)) = (t, f) {
            out.push((axis.to_string(), t, f));
        }
    }
    out
}

/// One figure over the repeats: {"mean", "min", "max", "sd", "n"}; null without any.
pub fn stats(vals: &[f64]) -> Value {
    if vals.is_empty() {
        return Value::Null;
    }
    let n = vals.len() as f64;
    let mean = vals.iter().sum::<f64>() / n;
    let sd = if vals.len() > 1 { (vals.iter().map(|v| (v - mean).powi(2)).sum::<f64>() / (n - 1.0)).sqrt() } else { 0.0 };
    let r4 = |x: f64| (x * 1e4).round() / 1e4;
    json!({"mean": r4(mean), "min": vals.iter().cloned().fold(f64::INFINITY, f64::min), "max": vals.iter().cloned().fold(f64::NEG_INFINITY, f64::max),
           "sd": r4(sd), "n": vals.len()})
}

/// The figures of the report: name, and where in a run's results it is.
pub const FIGURES: [(&str, &str); 16] = [
    ("calibration printer s", "/calibration/printer_s"),
    ("calibration host s", "/calibration/host_s"),
    ("calibration time factor", "/calibration/time_factor"),
    ("calibration slow % (max)", "/calibration/slow_pct/max"),
    ("Klipper CPU s (emulated *)", "/klipper_cpu_s"),
    ("moves: residual energy um^2 s", "/print/energy_um2s/settling"),
    ("moves: total energy um^2 s", "/print/energy_um2s/total"),
    ("moves: settling RMS um (mean)", "/print/settle_rms_um_mean"),
    ("moves: peak X um", "/print/peak_um/0"),
    ("moves: peak Y um", "/print/peak_um/1"),
    ("moves: dominant Hz", "/print/dominant_hz"),
    ("moves: printer s", "/print/printer_s"),
    ("moves: X into Y %", "/print/leakage_pct/x_to_y"),
    ("moves: Y into X %", "/print/leakage_pct/y_to_x"),
    // (with --export: the head against each motor's electrical phase; CoreXY: A and B)
    ("moves: VFA X/A um (electrical)", "/print/vfa_um/0"),
    ("moves: VFA Y/B um (electrical)", "/print/vfa_um/1"),
];

/// Per variant: {"runs", "failed", "figures": {name: stats}, "shapers": [...]}.
pub fn summarise(results: &[Value], variants: &[String]) -> Value {
    let mut out = serde_json::Map::new();
    for v in variants {
        let runs: Vec<&Value> = results.iter().filter(|r| r["variant"] == **v && r.get("error").is_none()).collect();
        let mut figs = serde_json::Map::new();
        for (name, at) in FIGURES {
            let vals: Vec<f64> = runs.iter().filter_map(|r| r.pointer(at).and_then(Value::as_f64)).collect();
            figs.insert(name.into(), stats(&vals));
        }
        out.insert(
            v.clone(),
            json!({
                "runs": runs.len(),
                "failed": results.iter().filter(|r| r["variant"] == **v && r.get("error").is_some()).count(),
                "figures": figs,
                "shapers": runs.iter().filter_map(|r| r.get("shapers").cloned()).collect::<Vec<_>>(),
            }),
        );
    }
    Value::Object(out)
}

/// The residual energy of each variant as a share of no shaping's, %: [(variant, %)].
pub fn shares(summary: &Value, variants: &[String]) -> Vec<(String, f64)> {
    let key = "moves: residual energy um^2 s";
    let Some(base) = summary["none"]["figures"][key]["mean"].as_f64().filter(|b| *b != 0.0) else { return Vec::new() };
    variants
        .iter()
        .filter(|v| *v != "none")
        .filter_map(|v| summary[v.as_str()]["figures"][key]["mean"].as_f64().map(|m| (v.clone(), 100.0 * m / base)))
        .collect()
}

/// The table, as tools/shaper-ab.py printed it.
pub fn table(summary: &Value, variants: &[String]) -> String {
    let w = FIGURES.iter().map(|(n, _)| n.len()).max().unwrap_or(0);
    let mut lines = vec![format!("{:<w$}  {}", "", variants.iter().map(|v| format!("{v:>22}")).collect::<Vec<_>>().join("  "))];
    for (name, _) in FIGURES {
        // (the VFA rows only where some run has them: --export)
        if name.starts_with("moves: VFA") && variants.iter().all(|v| summary[v.as_str()]["figures"][name].is_null()) {
            continue;
        }
        let cells: Vec<String> = variants
            .iter()
            .map(|v| {
                let st = &summary[v.as_str()]["figures"][name];
                format!(
                    "{:>22}",
                    match (st["mean"].as_f64(), st["sd"].as_f64()) {
                        (Some(m), Some(sd)) => format!("{} +- {}", g4(m), g2(sd)),
                        _ => "-".into(),
                    }
                )
            })
            .collect();
        lines.push(format!("{name:<w$}  {}", cells.join("  ")));
    }
    for (v, pct) in shares(summary, variants) {
        lines.push(format!("{v}: residual energy {pct:.1} % of none's"));
    }
    lines.push(format!("* {CPU_LABEL}"));
    lines.join("\n")
}

/// As C's %.4g / %.2g.
fn g(x: f64, digits: i32) -> String {
    if x == 0.0 || !x.is_finite() {
        return format!("{x}");
    }
    let e = x.abs().log10().floor() as i32;
    if e < -4 || e >= digits {
        let s = format!("{:.*e}", (digits - 1).max(0) as usize, x);
        // (Rust writes 1.2e5: as C, 1.2e+05)
        let (m, ex) = s.split_once('e').unwrap_or((&s, "0"));
        let m = if m.contains('.') { m.trim_end_matches('0').trim_end_matches('.') } else { m };
        let n: i32 = ex.parse().unwrap_or(0);
        format!("{m}e{}{:02}", if n < 0 { '-' } else { '+' }, n.abs())
    } else {
        let s = format!("{:.*}", (digits - 1 - e).max(0) as usize, x);
        if s.contains('.') {
            s.trim_end_matches('0').trim_end_matches('.').to_string()
        } else {
            s
        }
    }
}
fn g4(x: f64) -> String {
    g(x, 4)
}
fn g2(x: f64) -> String {
    g(x, 2)
}

// ---- the comparison

/// What a run tells as it goes: {"run", "of", "variant", "repeat", "step", "detail", "printer", "elapsed_s"}.
struct Teller<'a> {
    say: &'a mut dyn FnMut(&Value),
    began: Instant,
    run: usize,
    of: usize,
    variant: String,
    repeat: u32,
    printer: Option<String>,
}

impl Teller<'_> {
    fn step(&mut self, step: &str, detail: &str) {
        let v = json!({"run": self.run, "of": self.of, "variant": self.variant, "repeat": self.repeat, "step": step, "detail": detail,
                       "printer": self.printer, "elapsed_s": (self.began.elapsed().as_secs_f64() * 10.0).round() / 10.0});
        (self.say)(&v);
    }
}

struct Stopped;
impl std::fmt::Display for Stopped {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("stopped")
    }
}
impl std::fmt::Debug for Stopped {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("stopped")
    }
}
impl std::error::Error for Stopped {}

fn check(c: &Control) -> Result<()> {
    if c.now() {
        return Err(anyhow!(Stopped));
    }
    Ok(())
}

/// Waits until the copy is `want` (stopping now ends it at once).
fn wait_until(c: &Control, id: &str, want: Want, timeout: Duration) -> Result<()> {
    let o = tools::wait_for(
        id,
        Waiting { timeout, ..Waiting::default() },
        &mut |_| {},
        &mut |s| if c.now() { Verdict::There } else { tools::judge(want, s) },
        Duration::from_secs(if matches!(want, Want::Off) { 0 } else { 1 }).max(Duration::from_millis(250)),
    )?;
    check(c)?;
    match o {
        tools::Outcome::Reached(_) => Ok(()),
        tools::Outcome::TimedOut(s) => bail!("not {want:?} after {} s: {}", timeout.as_secs(), s.line()),
        tools::Outcome::Failed(why, _) => bail!("{why}"),
    }
}

/// A G-code command, and until Klipper has done it: over Creality's LAN service (a stock K1) the
/// answer comes before the command has run, so the printer is waited for until it is idle again.
fn gcode(c: &Control, id: &str, script: &str, timeout: Duration) -> Result<()> {
    check(c)?;
    Machine::open(id)?.gcode(script).with_context(|| script.split_whitespace().next().unwrap_or("").to_string())?;
    std::thread::sleep(Duration::from_secs(3));
    wait_until(c, id, Want::Idle, timeout)
        .with_context(|| format!("{}: the printer did not come back to idle", script.split_whitespace().next().unwrap_or("")))
}

/// The recorder on around body(); -> the run's summary ("run" of vib::summary).
fn recorded(c: &Control, id: &str, path: &Path, export: bool, body: &mut dyn FnMut() -> Result<()>) -> Result<Value> {
    check(c)?;
    let m = Machine::open(id)?;
    crate::vib::start_with(&m, Some(path), export.then(crate::vib::Export::default))?;
    let r = body();
    let stopped = crate::vib::stop(&Machine::open(id)?);
    r?;
    let file = stopped?.ok_or_else(|| anyhow!("the recorder had stopped"))?;
    let s = crate::vib::summary(&file)?;
    std::fs::write(file.with_extension("json"), serde_json::to_vec_pretty(&s)?)?;
    let mut run = s["run"].clone();
    // (per disturbance: how much of one axis's motion shows in the other; with the export, the part that follows each
    // motor's electrical phase)
    run["leakage_pct"] = crate::fsx::leakage(&file).unwrap_or(Value::Null);
    if export {
        if let Ok(v) = crate::fsx::vfa_metrics(&crate::fsx::index_of(&file)) {
            let first = |k: &str| v[k]["electrical_1"]["um"].clone();
            run["vfa_um"] = if v.get("a").is_some() { json!([first("a"), first("b")]) } else { json!([first("x"), first("y")]) };
            run["vfa"] = v;
        }
    }
    Ok(run)
}

fn one(o: &Options, c: &Control, t: &mut Teller, variant: &str, rep: u32, out: &Path) -> Value {
    let name = format!("{MARK}-{variant}-{rep}-{}", std::process::id());
    let mut res = json!({"variant": variant, "repeat": rep, "printer": Value::Null});
    let mut made: Option<String> = None;
    let r = (|| -> Result<()> {
        check(c)?;
        t.step("creating", &format!("a copy of {}", o.golden));
        let id = crate::snapshot::create_from(&name, &o.golden, &settings(&o.set)?, &|_| {})?;
        made = Some(id.clone());
        c.using(Some(&id));
        t.printer = Some(id.clone());
        res["printer"] = json!(id);
        {
            let mut m = Machine::open(&id)?;
            m.meta["made_by"] = json!(MARK);
            m.save()?;
            check(c)?;
            t.step("starting", "");
            match &o.start_cmd {
                Some(cmd) => {
                    shell(cmd, &id)
                        .stdin(std::process::Stdio::null())
                        .stdout(std::process::Stdio::null())
                        .stderr(std::process::Stdio::null())
                        .spawn()
                        .with_context(|| format!("--start-cmd: {cmd}"))?;
                }
                None => {
                    m.start()?;
                }
            }
        }
        t.step("waiting until idle", "");
        wait_until(c, &id, Want::Idle, o.ready_timeout).context("not idle")?;
        let (cpu0, t0) = (klipper_cpu(&Machine::open(&id)?), Instant::now());
        let cal_path = out.join(format!("{name}-calibration.csv"));
        let mut shapers = None;
        let mut calibrate = || -> Result<()> {
            match variant {
                "none" => {
                    t.step("calibrating", "shaping off");
                    gcode(c, &id, "SET_INPUT_SHAPER SHAPER_FREQ_X=0 SHAPER_FREQ_Y=0", o.calibration_timeout)
                }
                "klipper" => {
                    t.step("calibrating", "G28");
                    gcode(c, &id, "G28", Duration::from_secs(900))?;
                    let since = tools::unix_now() - 5.0;
                    t.step("calibrating", "SHAPER_CALIBRATE");
                    gcode(c, &id, "SHAPER_CALIBRATE", o.calibration_timeout)?;
                    let m = Machine::open(&id)?;
                    let mut rec = recommended_in(&tools::klipper_messages(&m, since).map(|v| v.to_string()).unwrap_or_default());
                    if rec.len() < 2 {
                        // printer.cfg's saved block: read only
                        let text = crate::adb::Connection::to(&m)
                            .and_then(|a| a.run(&format!("cat '{}'", o.cfg_path.replace('\'', "'\\''"))))
                            .map(|b| String::from_utf8_lossy(&b).into_owned())
                            .unwrap_or_default();
                        for s in saved_in(&text) {
                            if !rec.iter().any(|r| r.0 == s.0) {
                                rec.push(s);
                            }
                        }
                        rec.sort_by(|a, b| a.0.cmp(&b.0));
                    }
                    shapers = Some(json!(rec
                        .iter()
                        .map(|(a, ty, f)| (a.clone(), json!({"type": ty, "freq": f})))
                        .collect::<serde_json::Map<_, _>>()));
                    if rec.len() < 2 {
                        bail!("SHAPER_CALIBRATE: no recommended shapers found ({rec:?})");
                    }
                    let set = format!(
                        "SET_INPUT_SHAPER SHAPER_TYPE_X={} SHAPER_FREQ_X={:.1} SHAPER_TYPE_Y={} SHAPER_FREQ_Y={:.1}",
                        rec[0].1, rec[0].2, rec[1].1, rec[1].2
                    );
                    t.step("calibrating", &set);
                    gcode(c, &id, &set, Duration::from_secs(600))
                }
                _ => {
                    if let Some(f) = &o.custom_gcode {
                        let text = std::fs::read_to_string(f).with_context(|| format!("{}", f.display()))?;
                        for line in text.lines() {
                            let line = line.split(';').next().unwrap_or("").trim();
                            if !line.is_empty() {
                                t.step("calibrating", line);
                                gcode(c, &id, line, o.calibration_timeout)?;
                            }
                        }
                    }
                    if let Some(cmd) = &o.custom_cmd {
                        check(c)?;
                        t.step("calibrating", cmd);
                        let st =
                            shell(cmd, &id).stdin(std::process::Stdio::null()).status().with_context(|| format!("--custom-cmd: {cmd}"))?;
                        if !st.success() {
                            bail!("--custom-cmd: {st}");
                        }
                    }
                    Ok(())
                }
            }
        };
        let mut cal = recorded(c, &id, &cal_path, o.export, &mut calibrate)?;
        if let Some(s) = shapers {
            res["shapers"] = s;
        }
        cal["host_s"] = json!((t0.elapsed().as_secs_f64() * 10.0).round() / 10.0);
        res["calibration"] = cal;
        let cpu1 = klipper_cpu(&Machine::open(&id)?);
        res["klipper_cpu_s"] = match (cpu0, cpu1) {
            (Some(a), Some(b)) => json!(((b - a) * 100.0).round() / 100.0),
            _ => Value::Null,
        };
        let print_path = out.join(format!("{name}-print.csv"));
        let mut result = None;
        let mut moves = || -> Result<()> {
            match &o.gcode {
                Some(f) => {
                    t.step("moves", &format!("printing {}", f.display()));
                    let test = tools::Test {
                        file: f.clone(),
                        timeout: Some(o.print_timeout),
                        grace: None,
                        logs: Some(out.join(format!("{name}-logs"))),
                        start: None,
                        before: Vec::new(),
                        faults: Default::default(),
                    };
                    let r = tools::run_test(&id, &test, Some(&tools::klipper_messages), &mut |_| {})?;
                    check(c)?;
                    let ok = r["state"] == "complete";
                    result = Some(r);
                    if !ok {
                        bail!("run-test: {}", result.as_ref().map(|r| r["state"].to_string()).unwrap_or_default());
                    }
                    Ok(())
                }
                None => {
                    // (a line at a time: Creality's LAN service takes one command a call)
                    let lines = pattern(o.center, o.span, o.speed, o.accel);
                    t.step("moves", &format!("the built-in pattern, {} lines", lines.len()));
                    for line in &lines[..lines.len() - 1] {
                        check(c)?;
                        Machine::open(&id)?.gcode(line).with_context(|| line.clone())?;
                    }
                    gcode(c, &id, &lines[lines.len() - 1], Duration::from_secs(1800))
                }
            }
        };
        let pr = recorded(c, &id, &print_path, o.export, &mut moves);
        if let Some(r) = result {
            res["print_result"] = r;
        }
        res["print"] = pr?;
        Ok(())
    })();
    if let Err(e) = r {
        let stopped = e.downcast_ref::<Stopped>().is_some() || c.now();
        res["error"] = json!(if stopped { "stopped".to_string() } else { format!("{e:#}") });
        t.step(if stopped { "stopped" } else { "failed" }, res["error"].as_str().unwrap_or(""));
    }
    // (stopping now: the copy goes whatever --keep says)
    if let Some(id) = made {
        if !o.keep || c.now() {
            t.step("removing the copy", &id);
            if let Ok(m) = Machine::open(&id) {
                if m.running() {
                    let _ = m.stop();
                    let _ = tools::wait(&id, Want::Off, Waiting { timeout: Duration::from_secs(600), ..Waiting::default() }, &mut |_| {});
                }
            }
            if let Ok(m) = Machine::open(&id) {
                if let Err(e) = m.delete() {
                    t.step("failed", &format!("{id}: not deleted: {e:#}"));
                }
            }
        }
    }
    c.using(None);
    if res.get("error").is_none() {
        t.step("done", "");
    }
    res
}

/// The whole comparison: every run, the report (OUT/report.json, OUT/runs.json as it goes).
/// -> the report; `say` hears each step.
pub fn run(o: &Options, c: &Control, say: &mut dyn FnMut(&Value)) -> Result<Value> {
    for v in &o.variants {
        if !VARIANTS.contains(&v.as_str()) {
            bail!("variant \"{v}\": none, klipper or custom");
        }
    }
    if o.variants.is_empty() || o.repeats == 0 {
        bail!("nothing to run: no variant, or no repeat");
    }
    if o.variants.iter().any(|v| v == "custom") && o.custom_gcode.is_none() && o.custom_cmd.is_none() {
        bail!("custom: --custom-gcode FILE and/or --custom-cmd CMD");
    }
    if !crate::snapshot::list().iter().any(|s| s["name"] == o.golden.as_str()) {
        bail!("{}: no such golden printer (scribbler snapshots)", o.golden);
    }
    let _held = lock()?;
    std::fs::create_dir_all(&o.out).with_context(|| format!("{}", o.out.display()))?;
    let out = std::path::absolute(&o.out)?;
    let of = o.variants.len() * o.repeats as usize;
    let mut t = Teller { say, began: Instant::now(), run: 0, of, variant: String::new(), repeat: 0, printer: None };
    let mut results = Vec::new();
    'all: for rep in 1..=o.repeats {
        for v in &o.variants {
            if c.state() != GO {
                break 'all;
            }
            t.run += 1;
            t.variant = v.clone();
            t.repeat = rep;
            t.printer = None;
            results.push(one(o, c, &mut t, v, rep, &out));
            std::fs::write(out.join("runs.json"), serde_json::to_vec_pretty(&results)?)?;
        }
    }
    let summary = summarise(&results, &o.variants);
    let stopped = match c.state() {
        STOP_NOW => Some("now"),
        STOP_AFTER => Some("after a run"),
        _ => None,
    };
    let report = json!({
        "golden": o.golden, "settings": o.set, "variants": o.variants, "repeats": o.repeats,
        "moves": match &o.gcode {
            Some(f) => json!(f.display().to_string()),
            None => json!({"built_in": {"center": o.center, "span": o.span, "speed": o.speed, "accel": o.accel}}),
        },
        "measured": format!("the head's vibration in the emulator's resonance model (not a real printer's); Klipper's CPU time: {CPU_LABEL}"),
        "stopped": stopped,
        "summary": summary, "runs": results,
        "table": table(&summary, &o.variants),
    });
    std::fs::write(out.join("report.json"), serde_json::to_vec_pretty(&report)?)?;
    Ok(report)
}

// ---- the command line

pub const USAGE: &str =
    "shaper-ab GOLDEN [--variants none,klipper,custom] [--repeats 3] [--custom-gcode FILE] [--custom-cmd \"CMD {id}\"]\n\
    \x20         [--gcode FILE.gcode] [--set KEY=VALUE]... [--start-cmd \"CMD {id}\"] [--out DIR] [--keep] [--export] [--progress json]\n\
    \x20         [--center X Y] [--span MM] [--speed MM/S] [--accel MM/S^2] [--cfg-path PATH]\n\
    \x20         [--ready-timeout 40m] [--print-timeout 2h] [--calibration-timeout 2h]\n\
    shaper-ab --leftovers | --delete-leftovers";

fn duration(name: &str, v: &str) -> Result<Duration> {
    crate::snapshot::parse_duration(v).map(Duration::from_secs_f64).ok_or_else(|| anyhow!("--{name}: seconds, or as 90s, 40m, 1h30m"))
}

/// The command line's words (after "shaper-ab") as options; Ok(None): --leftovers or --delete-leftovers.
pub fn parse(args: &[String]) -> Result<(Options, bool)> {
    let mut o = Options::default();
    let mut json_progress = false;
    let mut it = args.iter();
    let mut golden = None;
    while let Some(a) = it.next() {
        let (name, inline) = match a.strip_prefix("--") {
            Some(n) => match n.split_once('=') {
                Some((n, v)) => (Some(n.to_string()), Some(v.to_string())),
                None => (Some(n.to_string()), None),
            },
            None => (None, None),
        };
        let Some(name) = name else {
            if golden.replace(a.clone()).is_some() {
                bail!("one golden printer: {USAGE}");
            }
            continue;
        };
        let mut val =
            |n: &str| -> Result<String> { inline.clone().or_else(|| it.next().cloned()).ok_or_else(|| anyhow!("--{n} needs a value")) };
        match name.as_str() {
            "variants" => o.variants = val("variants")?.split(',').map(str::trim).filter(|v| !v.is_empty()).map(str::to_string).collect(),
            "repeats" => o.repeats = val("repeats")?.parse().map_err(|_| anyhow!("--repeats: a whole number"))?,
            "custom-gcode" => o.custom_gcode = Some(PathBuf::from(val("custom-gcode")?)),
            "custom-cmd" => o.custom_cmd = Some(val("custom-cmd")?),
            "gcode" => o.gcode = Some(PathBuf::from(val("gcode")?)),
            "set" => o.set.push(val("set")?),
            "start-cmd" => o.start_cmd = Some(val("start-cmd")?),
            "cfg-path" => o.cfg_path = val("cfg-path")?,
            "center" => {
                let x = val("center")?;
                let y = it.next().cloned().ok_or_else(|| anyhow!("--center X Y"))?;
                o.center = [x.parse().map_err(|_| anyhow!("--center X Y: mm"))?, y.parse().map_err(|_| anyhow!("--center X Y: mm"))?];
            }
            "span" => o.span = val("span")?.parse().map_err(|_| anyhow!("--span: mm"))?,
            "speed" => o.speed = val("speed")?.parse().map_err(|_| anyhow!("--speed: mm/s"))?,
            "accel" => o.accel = val("accel")?.parse().map_err(|_| anyhow!("--accel: mm/s^2"))?,
            "ready-timeout" => o.ready_timeout = duration("ready-timeout", &val("ready-timeout")?)?,
            "print-timeout" => o.print_timeout = duration("print-timeout", &val("print-timeout")?)?,
            "calibration-timeout" => o.calibration_timeout = duration("calibration-timeout", &val("calibration-timeout")?)?,
            "out" => o.out = PathBuf::from(val("out")?),
            "keep" => o.keep = true,
            "export" => o.export = true,
            "progress" => match val("progress")?.as_str() {
                "json" => json_progress = true,
                "text" => json_progress = false,
                other => bail!("--progress json|text, not \"{other}\""),
            },
            "scribbler" => {
                val("scribbler")?; // (tools/shaper-ab.py's: which program; this one)
            }
            other => bail!("unknown option --{other}\n{USAGE}"),
        }
    }
    o.golden = golden.ok_or_else(|| anyhow!("which golden printer? (scribbler snapshots)\n{USAGE}"))?;
    Ok((o, json_progress))
}

/// `scribbler shaper-ab ...`: -> the exit status (0: every run done; 1: a run failed or it was stopped).
pub fn cli(args: &[String]) -> Result<i32> {
    if args.iter().any(|a| a == "--leftovers") {
        let l = leftovers();
        println!("{}", serde_json::to_string_pretty(&json!({"leftovers": l, "comparison_running": running()}))?);
        return Ok(0);
    }
    if args.iter().any(|a| a == "--delete-leftovers") {
        let gone = delete_leftovers(&mut |l| eprintln!("{l}"))?;
        println!("{}", serde_json::to_string_pretty(&json!({"deleted": gone}))?);
        return Ok(0);
    }
    let (o, json_progress) = parse(args)?;
    let c = Arc::new(Control::default());
    c.listen_stdin();
    c.listen_interrupt();
    let mut say = |v: &Value| {
        if json_progress {
            println!("{v}");
        } else {
            eprintln!(
                "{:>7.1}s  run {}/{} {} {}: {}{}",
                v["elapsed_s"].as_f64().unwrap_or(0.0),
                v["run"],
                v["of"],
                v["variant"].as_str().unwrap_or(""),
                v["repeat"],
                v["step"].as_str().unwrap_or(""),
                match v["detail"].as_str() {
                    Some(d) if !d.is_empty() => format!(" ({d})"),
                    _ => String::new(),
                }
            );
        }
    };
    let report = run(&o, &c, &mut say)?;
    let report_file = std::path::absolute(&o.out)?.join("report.json");
    if json_progress {
        let shares: serde_json::Map<String, Value> =
            shares(&report["summary"], &o.variants).into_iter().map(|(v, p)| (v, json!((p * 10.0).round() / 10.0))).collect();
        println!(
            "{}",
            json!({"done": true, "report": report_file, "stopped": report["stopped"], "summary": report["summary"],
                              "residual_pct_of_none": shares, "table": report["table"]})
        );
    } else {
        println!("{}", report["table"].as_str().unwrap_or(""));
        println!("report: {}", report_file.display());
    }
    let failed = report["runs"].as_array().into_iter().flatten().any(|r| r.get("error").is_some());
    Ok(if failed || !report["stopped"].is_null() { 1 } else { 0 })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn run_of(variant: &str, settling: f64, peak: [f64; 2], cpu: Option<f64>) -> Value {
        json!({"variant": variant, "repeat": 1, "klipper_cpu_s": cpu,
               "calibration": {"printer_s": 10.0, "host_s": 12.0, "time_factor": 1.2, "slow_pct": {"max": 100}},
               "print": {"energy_um2s": {"settling": settling, "total": settling * 3.0}, "settle_rms_um_mean": 1.0,
                         "peak_um": peak, "dominant_hz": 52.0, "printer_s": 20.0}})
    }

    #[test]
    fn figures_over_the_repeats() {
        assert_eq!(stats(&[]), Value::Null);
        let s = stats(&[1.0, 2.0, 3.0]);
        assert_eq!(
            (s["mean"].as_f64(), s["min"].as_f64(), s["max"].as_f64(), s["sd"].as_f64(), s["n"].as_u64()),
            (Some(2.0), Some(1.0), Some(3.0), Some(1.0), Some(3))
        );
        assert_eq!(stats(&[5.0])["sd"], 0.0);
        let variants: Vec<String> = vec!["none".into(), "klipper".into()];
        let mut failed = run_of("klipper", 0.0, [0.0, 0.0], None);
        failed["error"] = json!("boom");
        let results = vec![
            run_of("none", 11520.0, [40.0, 30.0], Some(100.0)),
            run_of("none", 11520.0, [42.0, 30.0], None),
            run_of("klipper", 601.0, [5.0, 4.0], Some(150.0)),
            failed,
        ];
        let s = summarise(&results, &variants);
        assert_eq!(s["none"]["runs"], 2);
        assert_eq!(s["klipper"]["failed"], 1);
        assert_eq!(s["none"]["figures"]["moves: peak X um"]["mean"], 41.0);
        // a figure some runs lack: the mean of those that have it
        assert_eq!(s["none"]["figures"]["Klipper CPU s (emulated *)"]["n"], 1);
        let sh = shares(&s, &variants);
        assert_eq!(sh.len(), 1);
        assert!((sh[0].1 - 5.217).abs() < 0.01, "{sh:?}");
        let t = table(&s, &variants);
        assert!(t.contains("klipper: residual energy 5.2 % of none's"), "{t}");
        assert!(t.contains("1.152e+04 +- 0"), "{t}");
        assert!(t.lines().last().unwrap().contains("emulated CPU"));
    }

    #[test]
    #[expect(clippy::approx_constant, reason = "1.4142 is a number to print, not an approximation of SQRT_2")]
    fn numbers_as_c_prints_them() {
        assert_eq!(g4(11520.0), "1.152e+04");
        assert_eq!(g4(601.0), "601");
        assert_eq!(g4(1.25), "1.25");
        assert_eq!(g4(0.000012), "1.2e-05");
        assert_eq!(g2(1.4142), "1.4");
        assert_eq!(g2(0.0), "0");
        assert_eq!(g4(52.4), "52.4");
    }

    #[test]
    fn shapers_from_klipper_and_from_the_saved_block() {
        let msg = "Recommended shaper_type_x = ei, shaper_freq_x = 63.6 Hz\nRecommended shaper_type_y = mzv, shaper_freq_y = 52.4 Hz";
        assert_eq!(recommended_in(msg), vec![("x".to_string(), "ei".to_string(), 63.6), ("y".to_string(), "mzv".to_string(), 52.4)]);
        // (inside a JSON dump of the messages, as klipper_messages gives them)
        assert_eq!(recommended_in(&json!({"messages": [{"message": msg}]}).to_string()).len(), 2);
        let cfg =
            "#*# [input_shaper]\n#*# shaper_type_y = zv\n#*# shaper_freq_y = 43.2\n#*# shaper_type_x = mzv\n#*# shaper_freq_x = 53.6\n";
        assert_eq!(saved_in(cfg), vec![("x".to_string(), "mzv".to_string(), 53.6), ("y".to_string(), "zv".to_string(), 43.2)]);
    }

    #[test]
    fn the_command_line() {
        let a: Vec<String> = [
            "gold",
            "--variants",
            "none,klipper,custom",
            "--repeats=2",
            "--custom-cmd",
            "fs {id}",
            "--set",
            "fast_heat=on",
            "--set",
            "resonance=p.json",
            "--center",
            "100",
            "90",
            "--progress",
            "json",
            "--keep",
            "--ready-timeout",
            "10m",
        ]
        .iter()
        .map(|s| s.to_string())
        .collect();
        let (o, j) = parse(&a).unwrap();
        assert!(j && o.keep);
        assert_eq!((o.golden.as_str(), o.repeats, o.center), ("gold", 2, [100.0, 90.0]));
        assert_eq!(o.variants, ["none", "klipper", "custom"]);
        assert_eq!(o.set, ["fast_heat=on", "resonance=p.json"]);
        assert_eq!(o.ready_timeout, Duration::from_secs(600));
        assert_eq!(settings(&o.set).unwrap(), json!({"fast_heat": "on", "resonance": "p.json"}));
        assert!(parse(&["gold".to_string(), "--nope".to_string()]).is_err());
        assert!(parse(&["--repeats".to_string(), "2".to_string()]).is_err());
        // the built-in moves end waiting for them all
        let p = pattern([110.0, 110.0], 60.0, 250.0, 10000.0);
        assert_eq!((p[0].as_str(), p.last().unwrap().as_str(), p[2].as_str()), ("G28", "M400", "M204 S10000"));
        assert_eq!(p[6], "G1 X140.00 Y110.00 F15000");
        assert_eq!(p.len(), 6 + 3 * 6 * 6 + 1);
        assert_eq!(stamp().len(), 15);
    }

    #[test]
    fn stopping() {
        let c = Control::default();
        assert_eq!(c.state(), GO);
        c.stop_after();
        assert_eq!(c.state(), STOP_AFTER);
        assert!(check(&c).is_ok());
        c.stop_now();
        assert_eq!(c.state(), STOP_NOW);
        assert!(check(&c).unwrap_err().downcast_ref::<Stopped>().is_some());
        // a stop-after after a stop-now changes nothing
        c.stop_after();
        assert_eq!(c.state(), STOP_NOW);
    }
}
