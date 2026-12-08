//! The vibration recorder (`scribbler vib ID start [FILE] | stop | status | summary [FILE]`): what
//! the emulator's resonance model says the head truly does, to judge an input shaper by. It only
//! looks: nothing of the printer changes, and it is off unless asked.
//!
//! The emulator of the chip that steps X (qemu/hw/arm/printer_boards.c, VibRec; its machine's
//! "vib" property) writes a CSV line each millisecond of the printer's time:
//! `printer_s,real_s,slow_pct,x_mm,y_mm,dev_x_um,dev_y_um,acc_x,acc_y` - the printer's time and the
//! host's since the first line, the factor the printer's time is slowed by (100: not), the stepped
//! place, how far the model's modes put the head from it (um) and its acceleration there (mm/s^2).
//! The summary here cuts it into moves (the stepped place changing, gaps under GAP_S) and the
//! settling after each (SETTLE_S, or to the next move) and says, per move and for the run:
//! deviation RMS and peak, the residual energy (the integral of dev_x^2 + dev_y^2, um^2 s) in the
//! settling, its dominant frequency, and the printer's and the host's time.
//!
//! Beside it, each accelerometer's readings as the printer's firmware took them out of the chip
//! (the emulator of the chip it is on; the "vib" property's "accel STEM T0"): one file per sensor,
//! `<stem>-accel-<chip>.csv` (a second one on the same chip: `-2`), a line per reading:
//! `printer_s,raw_x,raw_y,raw_z,x_mms2,y_mms2,z_mms2` - the time on the recorder's scale, the data
//! registers as read and in mm/s^2, on the printer's axes. Lines only while the firmware reads the
//! sensor (a test). The summary adds per sensor: readings, readings a second, and the noise RMS
//! while the head is still (outside the moves and their settling).

use crate::machine::Machine;
use crate::qmp::ask;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

/// A move goes on across pauses of its steps shorter than this (s): a slow move steps seldom.
pub const GAP_S: f64 = 0.02;
/// The settling judged after a move's last step (s), unless the next move starts sooner.
pub const SETTLE_S: f64 = 0.2;

fn folder(m: &Machine) -> PathBuf {
    m.dir.join("vib")
}

/// The chips' emulators, each with what its "vib" says: [(name, endpoint, state)].
fn chips(m: &Machine) -> Result<Vec<(String, crate::qmp::Endpoint, Value)>> {
    if !m.running() {
        bail!("the printer is not running");
    }
    let eps = m.endpoints();
    let mut out = Vec::new();
    for name in m.chip_names() {
        let Some(e) = eps.find(&format!("{name}-qmp")) else { continue };
        let state = ask(&e, "qom-get", json!({"path": "/machine", "property": "vib"}))
            .ok()
            .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
            .unwrap_or(Value::Null);
        out.push((name, e, state));
    }
    Ok(out)
}

/// The stem of a sensor's readings beside the recording `rec`: `<rec's stem>-accel-<chip>` (the emulator adds .csv).
pub fn sensor_stem(rec: &Path, chip: &str) -> PathBuf {
    let chip: String = chip.chars().map(|c| if c.is_ascii_alphanumeric() || c == '-' || c == '_' { c } else { '_' }).collect();
    let stem = rec.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_else(|| "vib".into());
    rec.with_file_name(format!("{stem}-accel-{chip}"))
}

/// The sensors' readings written beside the recording `rec` (sensor_stem()), by name.
pub fn sensor_files(rec: &Path) -> Vec<PathBuf> {
    let Some(stem) = rec.file_stem().map(|s| format!("{}-accel-", s.to_string_lossy())) else { return Vec::new() };
    let dir = rec.parent().filter(|d| !d.as_os_str().is_empty()).unwrap_or(Path::new("."));
    let mut out: Vec<PathBuf> = std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with(&stem) && n.ends_with(".csv")))
        .collect();
    out.sort();
    out
}

/// Starts recording into `file` (default: the printer's folder, vib/vib-SECONDS.csv), and every
/// accelerometer's readings beside it (sensor_stem()). -> the file.
pub fn start(m: &Machine, file: Option<&Path>) -> Result<PathBuf> {
    start_with(m, file, None)
}

/// The synchronised export beside a recording (fsx.rs): the head's model every `head_us`, Klipper's
/// motion_report captured unless `klipper` is false.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Export {
    pub head_us: u32,
    pub klipper: bool,
}

impl Default for Export {
    fn default() -> Export {
        Export { head_us: 1000, klipper: true }
    }
}

/// `start`, with the export (fsx.rs) if asked.
pub fn start_with(m: &Machine, file: Option<&Path>, export: Option<Export>) -> Result<PathBuf> {
    let chips = chips(m)?;
    let (name, e, _) = chips.iter().find(|(_, _, s)| s["steps_x"] == true).ok_or_else(|| {
        anyhow!("no chip's emulator of this printer has the vibration recorder (an emulator from before it, or none steps X): install a newer scribbler and start the printer again")
    })?;
    let path = match file {
        Some(f) => std::path::absolute(f)?,
        None => {
            let secs = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
            folder(m).join(format!("vib-{secs}.csv"))
        }
    };
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir).with_context(|| format!("{}", dir.display()))?;
    }
    let text = path.to_str().ok_or_else(|| anyhow!("{}: not a path the emulator can take", path.display()))?;
    ask(e, "qom-set", json!({"path": "/machine", "property": "vib", "value": format!("start {text}")}))
        .with_context(|| format!("the {name} chip's emulator"))?;
    // the sensors, on the recorder's time scale: its first line's time in the clock the emulators share
    let t0 = ask(e, "qom-get", json!({"path": "/machine", "property": "vib"}))
        .ok()
        .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
        .and_then(|v| v["t0"].as_i64());
    if let Some(t0) = t0 {
        for (chip, ce, state) in &chips {
            if state["accels"].as_u64().unwrap_or(0) == 0 {
                continue;
            }
            let stem = sensor_stem(&path, chip);
            let stem = stem.to_str().ok_or_else(|| anyhow!("{}: not a path the emulator can take", stem.display()))?;
            if let Err(err) = ask(ce, "qom-set", json!({"path": "/machine", "property": "vib", "value": format!("accel {stem} {t0}")})) {
                let _ = ask(e, "qom-set", json!({"path": "/machine", "property": "vib", "value": "stop"}));
                return Err(err).with_context(|| format!("the {chip} chip's emulator: its accelerometer's readings"));
            }
        }
    }
    if let Some(x) = export {
        let t0 = t0.ok_or_else(|| anyhow!("the export needs the recording's start time from the emulator: install a newer scribbler"));
        if let Err(err) = t0.and_then(|t0| crate::fsx::start(m, &path, t0, x.head_us, x.klipper)) {
            let _ = stop(m);
            return Err(err);
        }
    }
    std::fs::create_dir_all(folder(m))?;
    std::fs::write(folder(m).join("last"), text)?;
    Ok(path)
}

/// Stops it, and the sensors' readings. -> the file it wrote, if it recorded.
pub fn stop(m: &Machine) -> Result<Option<PathBuf>> {
    let mut file = None;
    for (name, e, s) in chips(m)? {
        let sensors = s["sensors"].as_array().is_some_and(|a| !a.is_empty());
        if s["recording"] == true || sensors || s["export"].is_object() {
            ask(&e, "qom-set", json!({"path": "/machine", "property": "vib", "value": "stop"}))
                .with_context(|| format!("the {name} chip's emulator"))?;
        }
        if s["recording"] == true {
            file = s["path"].as_str().map(PathBuf::from);
        }
    }
    Ok(file)
}

/// Whether it records, where, how many lines so far; the sensors' files ({"chip", "path", "kind", "rows"}).
pub fn status(m: &Machine) -> Result<Value> {
    let chips = chips(m)?;
    let rec = chips.iter().find(|(_, _, s)| s["recording"] == true);
    let sensors: Vec<Value> = chips
        .iter()
        .flat_map(|(name, _, s)| {
            s["sensors"].as_array().cloned().unwrap_or_default().into_iter().map(move |mut x| {
                x["chip"] = json!(name);
                x
            })
        })
        .collect();
    let export: Vec<Value> = chips
        .iter()
        .filter(|(_, _, s)| s["export"].is_object())
        .map(|(name, _, s)| {
            let mut x = s["export"].clone();
            x["chip"] = json!(name);
            x
        })
        .collect();
    Ok(match rec {
        Some((name, _, s)) => {
            json!({"recording": true, "chip": name, "path": s["path"], "rows": s["rows"], "sensors": sensors, "export": export})
        }
        None => json!({"recording": false, "available": chips.iter().any(|(_, _, s)| s["steps_x"] == true), "last": last(m)}),
    })
}

/// The file the last `start` wrote into.
pub fn last(m: &Machine) -> Option<PathBuf> {
    std::fs::read_to_string(folder(m).join("last")).ok().map(|s| PathBuf::from(s.trim()))
}

/// One line of the recording.
#[derive(Clone, Copy, Debug, Default)]
pub struct Row {
    pub t: f64,
    pub real: f64,
    pub slow: f64,
    pub x: f64,
    pub y: f64,
    pub dx: f64,
    pub dy: f64,
    pub ax: f64,
    pub ay: f64,
}

/// A line's numbers; None: a comment or an empty line. (The files' one parser: the recorder's and the sensors'.)
fn numbers(path: &Path, line: &str) -> Result<Option<Vec<f64>>> {
    if line.starts_with('#') || line.trim().is_empty() {
        return Ok(None);
    }
    line.split(',')
        .map(|w| w.trim().parse::<f64>())
        .collect::<std::result::Result<Vec<_>, _>>()
        .map(Some)
        .map_err(|_| anyhow!("{}: not a line of the recorder's: {line}", path.display()))
}

fn row_of(v: &[f64]) -> Option<Row> {
    // (fewer: the last line, cut off where the printer stopped)
    (v.len() >= 9).then(|| Row { t: v[0], real: v[1], slow: v[2], x: v[3], y: v[4], dx: v[5], dy: v[6], ax: v[7], ay: v[8] })
}

pub fn read(path: &Path) -> Result<Vec<Row>> {
    let text = std::fs::read_to_string(path).with_context(|| format!("{}", path.display()))?;
    let mut rows = Vec::new();
    for line in text.lines() {
        if let Some(r) = numbers(path, line)?.as_deref().and_then(row_of) {
            rows.push(r);
        }
    }
    Ok(rows)
}

/// One reading of an accelerometer's, as the firmware took it: the time on the recorder's scale
/// (s), the data registers as read and in mm/s^2, on the printer's X, Y and Z.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Reading {
    pub t: f64,
    pub raw: [i32; 3],
    pub a: [f64; 3],
}

fn reading_of(v: &[f64]) -> Option<Reading> {
    (v.len() >= 7).then(|| Reading { t: v[0], raw: [v[1] as i32, v[2] as i32, v[3] as i32], a: [v[4], v[5], v[6]] })
}

/// The whole lines of a file that may still grow, from byte `offset`, at most `max` of them:
/// (the lines, the offset after the last one taken). A line not ended yet waits for the next call.
fn lines_from(path: &Path, offset: u64, max: usize) -> Result<(Vec<String>, u64)> {
    use std::io::{Read, Seek, SeekFrom};
    let mut f = std::fs::File::open(path).with_context(|| format!("{}", path.display()))?;
    // (from the byte before: an offset inside a line - a window's guess at the last minute of a
    // long file - begins at the next line)
    let from = offset.saturating_sub(1);
    f.seek(SeekFrom::Start(from))?;
    let mut buf = Vec::new();
    // (about 70 bytes a line: enough for max lines, and at most 16 MB at once)
    f.take((max as u64).saturating_mul(96).clamp(4096, 16 << 20) + 1).read_to_end(&mut buf)?;
    let mut used = if offset == 0 {
        0
    } else if buf.first() == Some(&b'\n') {
        1
    } else {
        match buf.iter().position(|&b| b == b'\n') {
            Some(n) => n + 1,
            None => return Ok((Vec::new(), offset)),
        }
    };
    let mut out = Vec::new();
    while out.len() < max {
        let Some(n) = buf[used..].iter().position(|&b| b == b'\n') else { break };
        out.push(String::from_utf8_lossy(&buf[used..used + n]).trim_end_matches('\r').to_string());
        used += n + 1;
    }
    Ok((out, from + used as u64))
}

/// A recording's rows from byte `offset` (see lines_from()): (rows, the next offset).
pub fn read_from(path: &Path, offset: u64, max: usize) -> Result<(Vec<Row>, u64)> {
    let (lines, next) = lines_from(path, offset, max)?;
    let mut rows = Vec::new();
    for l in &lines {
        if let Some(r) = numbers(path, l)?.as_deref().and_then(row_of) {
            rows.push(r);
        }
    }
    Ok((rows, next))
}

/// A sensor's readings from byte `offset` (see lines_from()): (readings, the next offset).
pub fn read_accel_from(path: &Path, offset: u64, max: usize) -> Result<(Vec<Reading>, u64)> {
    let (lines, next) = lines_from(path, offset, max)?;
    let mut out = Vec::new();
    for l in &lines {
        if let Some(r) = numbers(path, l)?.as_deref().and_then(reading_of) {
            out.push(r);
        }
    }
    Ok((out, next))
}

/// For a window's live graph: a recording's or a sensor's lines from byte `offset`, at most `max` (its comments count):
/// {"kind": "recording" | "sensor", "rows": [[...], ...], "next": OFFSET}. A recording's row:
/// [printer_s, real_s, slow_pct, x, y, dev_x, dev_y, acc_x, acc_y]; a sensor's: [printer_s, raw_x,
/// raw_y, raw_z, x_mms2, y_mms2, z_mms2]. Told apart by the file's first line.
pub fn rows_json(path: &Path, offset: u64, max: usize) -> Result<Value> {
    if sensor_kind(path).is_some() {
        let (r, next) = read_accel_from(path, offset, max)?;
        let rows: Vec<Value> = r.iter().map(|r| json!([r.t, r.raw[0], r.raw[1], r.raw[2], r.a[0], r.a[1], r.a[2]])).collect();
        Ok(json!({"kind": "sensor", "rows": rows, "next": next}))
    } else {
        let (r, next) = read_from(path, offset, max)?;
        let rows: Vec<Value> = r.iter().map(|r| json!([r.t, r.real, r.slow, r.x, r.y, r.dx, r.dy, r.ax, r.ay])).collect();
        Ok(json!({"kind": "recording", "rows": rows, "next": next}))
    }
}

/// A sensor's file whole.
pub fn read_accel(path: &Path) -> Result<Vec<Reading>> {
    Ok(read_accel_from(path, 0, usize::MAX)?.0)
}

/// The sensor a readings file is of ("ADXL345", "LIS2DW12", "LSM6DSO"), from its first line; None: not a sensor's file.
pub fn sensor_kind(path: &Path) -> Option<String> {
    let (lines, _) = lines_from(path, 0, 1).ok()?;
    let rest = lines.first()?.strip_prefix("# scribbler accelerometer readings: ")?;
    Some(rest.split([' ', '(', ',']).next().unwrap_or("").to_string())
}

/// The figures of a stretch of rows [a, b): each row stands for the time since the one before it.
struct Stretch {
    time: f64,
    energy: [f64; 2],
    peak: [f64; 2],
}

fn stretch(rows: &[Row], a: usize, b: usize) -> Stretch {
    let mut s = Stretch { time: 0.0, energy: [0.0; 2], peak: [0.0; 2] };
    for i in a.max(1)..b {
        let (r, dt) = (&rows[i], rows[i].t - rows[i - 1].t);
        s.time += dt;
        s.energy[0] += r.dx * r.dx * dt;
        s.energy[1] += r.dy * r.dy * dt;
        s.peak[0] = s.peak[0].max(r.dx.abs());
        s.peak[1] = s.peak[1].max(r.dy.abs());
    }
    s
}

fn rms(s: &Stretch) -> [f64; 2] {
    if s.time > 0.0 {
        [(s.energy[0] / s.time).sqrt(), (s.energy[1] / s.time).sqrt()]
    } else {
        [0.0; 2]
    }
}

/// The frequency a decaying ring has, by its zero crossings (of the axis with more energy), Hz; None: too few.
fn ring_hz(rows: &[Row], a: usize, b: usize, s: &Stretch) -> Option<f64> {
    let axis = if s.energy[0] >= s.energy[1] { 0 } else { 1 };
    let v = |r: &Row| if axis == 0 { r.dx } else { r.dy };
    let (mut first, mut lastc, mut n) = (None, 0.0, 0);
    for i in (a + 1).max(1)..b {
        let (p, q) = (v(&rows[i - 1]), v(&rows[i]));
        if (p < 0.0) != (q < 0.0) && p != q {
            let t = rows[i - 1].t + (rows[i].t - rows[i - 1].t) * p / (p - q);
            if first.is_none() {
                first = Some(t);
            } else {
                n += 1;
            }
            lastc = t;
        }
    }
    let first = first?;
    (n >= 2 && lastc > first).then(|| n as f64 / (2.0 * (lastc - first)))
}

fn r4(x: f64) -> f64 {
    (x * 1e4).round() / 1e4
}

/// The summary of a recording: {"file", "rows", "run": {...}, "moves": [...], "sensors": [...]}.
pub fn summary(path: &Path) -> Result<Value> {
    let rows = read(path)?;
    if rows.len() < 2 {
        bail!("{}: nothing recorded yet", path.display());
    }
    let mut s = summarise(&rows, &path.display().to_string());
    let mut sensors = Vec::new();
    for f in sensor_files(path) {
        let readings = read_accel(&f)?;
        let mut v = sensor_summary(&rows, &readings);
        v["file"] = json!(f.display().to_string());
        v["kind"] = json!(sensor_kind(&f));
        sensors.push(v);
    }
    s["sensors"] = json!(sensors);
    Ok(s)
}

/// The moves: [first row that stepped, row of the last step], pauses under GAP_S within.
fn cut_moves(rows: &[Row]) -> Vec<(usize, usize)> {
    let mut moves: Vec<(usize, usize)> = Vec::new();
    for i in 1..rows.len() {
        if rows[i].x != rows[i - 1].x || rows[i].y != rows[i - 1].y {
            match moves.last_mut() {
                Some(m) if rows[i].t - rows[m.1].t <= GAP_S => m.1 = i,
                _ => moves.push((i, i)),
            }
        }
    }
    moves
}

/// A sensor's figures against the recording: its readings, how many a second (over the span they
/// cover), and the noise while the head is still - outside the moves and SETTLE_S after each, within
/// the recording - as the RMS about the mean of each axis (mm/s^2; null: no reading while still).
pub fn sensor_summary(rows: &[Row], readings: &[Reading]) -> Value {
    let busy: Vec<(f64, f64)> = cut_moves(rows).iter().map(|&(a, b)| (rows[a - 1].t, rows[b].t + SETTLE_S)).collect();
    let (from, to) = (rows.first().map(|r| r.t).unwrap_or(0.0), rows.last().map(|r| r.t).unwrap_or(0.0));
    let still: Vec<&Reading> =
        readings.iter().filter(|r| r.t >= from && r.t <= to && !busy.iter().any(|&(a, b)| r.t >= a && r.t <= b)).collect();
    let noise = (still.len() >= 2).then(|| {
        let n = still.len() as f64;
        let mut out = [0.0; 3];
        for (k, o) in out.iter_mut().enumerate() {
            let mean = still.iter().map(|r| r.a[k]).sum::<f64>() / n;
            *o = r4((still.iter().map(|r| (r.a[k] - mean).powi(2)).sum::<f64>() / n).sqrt());
        }
        out
    });
    let span = match (readings.first(), readings.last()) {
        (Some(a), Some(b)) if b.t > a.t => b.t - a.t,
        _ => 0.0,
    };
    json!({
        "readings": readings.len(),
        "per_s": if span > 0.0 { Some(r4((readings.len() - 1) as f64 / span)) } else { None },
        "first_s": readings.first().map(|r| r4(r.t)), "last_s": readings.last().map(|r| r4(r.t)),
        "still": still.len(), "still_rms_mms2": noise,
    })
}

pub fn summarise(rows: &[Row], file: &str) -> Value {
    let n = rows.len();
    let moves = cut_moves(rows);
    let mut out = Vec::new();
    let (mut e_moves, mut e_settle) = ([0.0; 2], [0.0; 2]);
    let mut settle_hz: Vec<(f64, f64)> = Vec::new();
    let mut settle_rms_sum = 0.0;
    for (k, &(a, b)) in moves.iter().enumerate() {
        let next = moves.get(k + 1).map(|m| m.0).unwrap_or(n);
        let end_t = rows[b].t;
        let mut c = b + 1;
        while c < next && rows[c].t - end_t <= SETTLE_S {
            c += 1;
        }
        let mv = stretch(rows, a, b + 1);
        let st = stretch(rows, b + 1, c);
        let hz = ring_hz(rows, b, c, &st);
        let dist: f64 = (a..=b).map(|i| ((rows[i].x - rows[i - 1].x).powi(2) + (rows[i].y - rows[i - 1].y).powi(2)).sqrt()).sum();
        for j in 0..2 {
            e_moves[j] += mv.energy[j];
            e_settle[j] += st.energy[j];
        }
        let st_energy = st.energy[0] + st.energy[1];
        if let Some(h) = hz {
            settle_hz.push((h, st_energy));
        }
        let st_rms = rms(&st);
        settle_rms_sum += (st_rms[0].powi(2) + st_rms[1].powi(2)).sqrt();
        let mr = rms(&mv);
        out.push(json!({
            "start": r4(rows[a - 1].t), "end": r4(end_t), "real_start": r4(rows[a - 1].real), "real_end": r4(rows[b].real),
            "from": [r4(rows[a - 1].x), r4(rows[a - 1].y)], "to": [r4(rows[b].x), r4(rows[b].y)], "distance_mm": r4(dist),
            "rms_um": [r4(mr[0]), r4(mr[1])], "peak_um": [r4(mv.peak[0]), r4(mv.peak[1])],
            "settle": {"time": r4(st.time), "energy_um2s": r4(st_energy), "rms_um": [r4(st_rms[0]), r4(st_rms[1])],
                       "peak_um": [r4(st.peak[0]), r4(st.peak[1])], "hz": hz.map(r4)},
        }));
    }
    let all = stretch(rows, 0, n);
    let rest = [all.energy[0] - e_moves[0] - e_settle[0], all.energy[1] - e_moves[1] - e_settle[1]];
    // the run's dominant frequency: the settlings' rings, the middle one by energy
    settle_hz.sort_by(|a, b| a.0.total_cmp(&b.0));
    let half = settle_hz.iter().map(|h| h.1).sum::<f64>() / 2.0;
    let mut acc = 0.0;
    let dominant = settle_hz
        .iter()
        .find(|h| {
            acc += h.1;
            acc >= half
        })
        .map(|h| r4(h.0));
    let (printer, real) = (rows[n - 1].t - rows[0].t, rows[n - 1].real - rows[0].real);
    let slows: Vec<f64> = rows.iter().map(|r| r.slow).collect();
    let r = rms(&all);
    let total = |e: [f64; 2]| r4(e[0] + e[1]);
    json!({
        "file": file,
        "rows": n,
        "run": {
            "printer_s": r4(printer), "real_s": r4(real), "time_factor": if printer > 0.0 { Some(r4(real / printer)) } else { None },
            "slow_pct": {"min": slows.iter().cloned().fold(f64::INFINITY, f64::min), "max": slows.iter().cloned().fold(0.0, f64::max),
                         "mean": r4(slows.iter().sum::<f64>() / n as f64)},
            "moves": moves.len(),
            "rms_um": [r4(r[0]), r4(r[1])], "peak_um": [r4(all.peak[0]), r4(all.peak[1])],
            "energy_um2s": {"total": total(all.energy), "moves": total(e_moves), "settling": total(e_settle), "rest": total(rest),
                            "x": r4(all.energy[0]), "y": r4(all.energy[1])},
            "settle_rms_um_mean": if moves.is_empty() { 0.0 } else { r4(settle_rms_sum / moves.len() as f64) },
            "dominant_hz": dominant,
            "settle_s": SETTLE_S, "gap_s": GAP_S,
        },
        "moves": out,
    })
}

/// `vib ID start`'s words after "start": [FILE] [--export] [--head-us N] [--no-klipper] -> (FILE, the export).
pub fn start_args(args: &[String]) -> Result<(Option<PathBuf>, Option<Export>)> {
    let (mut file, mut export, mut x) = (None, false, Export::default());
    let mut it = args.iter();
    while let Some(a) = it.next() {
        match a.as_str() {
            "--export" => export = true,
            "--no-klipper" => x.klipper = false,
            "--head-us" => {
                let v = it.next().ok_or_else(|| anyhow!("--head-us: microseconds, 50 to 1000000"))?;
                x.head_us =
                    v.parse().ok().filter(|n| (50..=1_000_000).contains(n)).ok_or_else(|| anyhow!("--head-us: 50 to 1000000, not {v}"))?;
            }
            o if o.starts_with("--") => bail!("vib ID start [FILE] [--export [--head-us N] [--no-klipper]]: not \"{o}\""),
            f if file.is_none() => file = Some(PathBuf::from(f)),
            f => bail!("vib ID start: one file, not also \"{f}\""),
        }
    }
    if !export && (x != Export::default()) {
        bail!("--head-us and --no-klipper go with --export");
    }
    Ok((file, export.then_some(x)))
}

/// `vib ID start [FILE] [--export ...] | stop | status | summary [FILE] | export-summary [INDEX] | klipper FILE`
pub fn cli(m: &Machine, args: &[String]) -> Result<Value> {
    match args.first().map(String::as_str) {
        Some("start") => {
            let (file, export) = start_args(&args[1..])?;
            let p = start_with(m, file.as_deref(), export)?;
            let st = status(m).unwrap_or(Value::Null);
            let mut out = json!({"recording": true, "path": p, "sensors": st["sensors"].clone()});
            if export.is_some() {
                out["export"] = json!(crate::fsx::index_of(&p));
            }
            Ok(out)
        }
        Some("stop") => {
            let Some(p) = stop(m)? else { bail!("it was not recording") };
            let s = summary(&p)?;
            let mut out = json!({"stopped": true, "path": p, "summary": write_summary(&p, &s)?, "run": s["run"], "sensors": s["sensors"]});
            let ix = crate::fsx::index_of(&p);
            if ix.is_file() {
                // (the emulators have closed their files: what they wrote)
                out["export"] = crate::fsx::summary(&ix).unwrap_or_else(|e| json!({"index": ix, "error": format!("{e:#}")}));
            }
            Ok(out)
        }
        Some("export-summary") => {
            let p = match args.get(1) {
                Some(f) => PathBuf::from(f),
                None => crate::fsx::index_of(&last(m).ok_or_else(|| anyhow!("nothing recorded yet: vib ID start --export"))?),
            };
            crate::fsx::summary(&p)
        }
        Some("klipper") => {
            let out = args.get(1).ok_or_else(|| anyhow!("vib ID klipper FILE"))?;
            let n = crate::fsx::klipper_capture(m, Path::new(out), &|| true)?;
            Ok(json!({"klipper": out, "messages": n}))
        }
        Some("status") | None => status(m),
        Some("summary") => {
            let p = match args.get(1) {
                Some(f) => PathBuf::from(f),
                None => last(m).ok_or_else(|| anyhow!("nothing recorded yet: vib ID start"))?,
            };
            let s = summary(&p)?;
            Ok(json!({"path": p, "summary": write_summary(&p, &s)?, "run": s["run"], "sensors": s["sensors"]}))
        }
        Some(other) => bail!("vib ID start [FILE] [--export] | stop | status | summary [FILE] | export-summary [INDEX]: not \"{other}\""),
    }
}

/// Beside the recording: FILE.json.
fn write_summary(p: &Path, s: &Value) -> Result<PathBuf> {
    let out = p.with_extension("json");
    std::fs::write(&out, serde_json::to_vec_pretty(s)?)?;
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One mode (52 Hz, damping 0.07) after a step of 0.1 mm at t0: the deviation is the analytic one.
    fn step_rows(steps_at: &[f64], dur: f64) -> Vec<Row> {
        let (w, z, u) = (2.0 * std::f64::consts::PI * 52.0, 0.07, 100.0);
        let (a, wd) = (z * w, w * (1.0f64 - z * z).sqrt());
        (0..(dur * 1000.0) as usize)
            .map(|k| {
                let t = k as f64 / 1000.0;
                let mut row = Row { t, real: 2.0 * t, slow: 100.0, ..Default::default() };
                for (i, &t0) in steps_at.iter().enumerate() {
                    if t >= t0 {
                        let tau = t - t0;
                        row.x = (i + 1) as f64 * 0.1;
                        row.dx += -u * (-a * tau).exp() * ((wd * tau).cos() + a / wd * (wd * tau).sin());
                    }
                }
                row
            })
            .collect()
    }

    #[test]
    fn a_step_s_ring_is_measured_as_it_is() {
        let rows = step_rows(&[0.1], 1.0);
        let s = summarise(&rows, "test");
        assert_eq!(s["run"]["moves"], 1);
        let m = &s["moves"][0];
        // the ring's frequency: wd/2pi
        let hz = m["settle"]["hz"].as_f64().unwrap();
        let want = 52.0 * (1.0f64 - 0.07 * 0.07).sqrt();
        assert!((hz - want).abs() < 0.01 * want, "{hz} against {want}");
        // its energy over the settling (the rows 1 to 200 ms after the step, each standing for the millisecond
        // before it): the integral of the analytic deviation squared from 0.5 to 200.5 ms
        let (w, z, u) = (2.0 * std::f64::consts::PI * 52.0, 0.07, 100.0f64);
        let (a, wd) = (z * w, w * (1.0f64 - z * z).sqrt());
        let e_ana: f64 = (500..200500)
            .map(|k| {
                let tau = (k as f64 + 0.5) * 1e-6;
                (u * (-a * tau).exp() * ((wd * tau).cos() + a / wd * (wd * tau).sin())).powi(2) * 1e-6
            })
            .sum();
        let e = m["settle"]["energy_um2s"].as_f64().unwrap();
        assert!((e - e_ana).abs() < 0.03 * e_ana, "{e} against {e_ana}");
        assert_eq!(s["run"]["time_factor"], 2.0);
        assert_eq!(m["peak_um"][0], 100.0);
    }

    #[test]
    fn the_energies_add_up() {
        let rows = step_rows(&[0.1, 0.15, 0.6], 1.2);
        let s = summarise(&rows, "test");
        let e = &s["run"]["energy_um2s"];
        let parts = e["moves"].as_f64().unwrap() + e["settling"].as_f64().unwrap() + e["rest"].as_f64().unwrap();
        assert!((parts - e["total"].as_f64().unwrap()).abs() < 1e-3, "{e}");
        let by_move: f64 = s["moves"].as_array().unwrap().iter().map(|m| m["settle"]["energy_um2s"].as_f64().unwrap()).sum();
        assert!((by_move - e["settling"].as_f64().unwrap()).abs() < 1e-3, "{by_move} {e}");
        // three steps, the first two 50 ms apart (more than GAP_S): three moves; the second's settling ends where the third starts
        assert_eq!(s["run"]["moves"], 3);
        assert!(s["moves"][0]["settle"]["time"].as_f64().unwrap() < 0.051);
        assert!((s["moves"][1]["settle"]["time"].as_f64().unwrap() - SETTLE_S).abs() < 0.0015);
    }

    #[test]
    fn a_recording_is_read_with_its_last_line_cut_off() {
        let dir = std::env::temp_dir().join(format!("scribbler-vib-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let f = dir.join("v.csv");
        std::fs::write(&f, "# scribbler vibration recorder\n#printer_s,real_s,slow_pct,x_mm,y_mm,dev_x_um,dev_y_um,acc_x,acc_y\n\
                            0.000000,0.000000,100,10.0000,20.0000,0.000,0.000,0.0,0.0\n0.001000,0.001100,100,10.0100,20.0000,-0.500,0.000,1000.0,0.0\n0.0020").unwrap();
        let rows = read(&f).unwrap();
        assert_eq!(rows.len(), 2);
        assert_eq!((rows[1].x, rows[1].dx, rows[1].ax), (10.01, -0.5, 1000.0));
        assert!(summary(&f).is_ok());
        std::fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn a_growing_file_is_read_a_whole_line_at_a_time() {
        let dir = std::env::temp_dir().join(format!("scribbler-vib-grow-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let f = dir.join("v.csv");
        let head = "# scribbler vibration recorder\n#printer_s,real_s,slow_pct,x_mm,y_mm,dev_x_um,dev_y_um,acc_x,acc_y\n";
        let one = "0.001000,0.001100,100,10.0100,20.0000,-0.500,0.000,1000.0,0.0\n";
        std::fs::write(&f, format!("{head}{one}0.0020")).unwrap();
        let (rows, next) = read_from(&f, 0, 100).unwrap();
        assert_eq!(rows.len(), 1);
        assert_eq!(next as usize, head.len() + one.len());
        // the cut line is taken once it is whole
        std::fs::write(&f, format!("{head}{one}0.002000,0.002200,100,10.0200,20.0000,-0.250,0.000,500.0,0.0\n")).unwrap();
        let (rows, next2) = read_from(&f, next, 100).unwrap();
        assert_eq!((rows.len(), rows[0].x), (1, 10.02));
        assert_eq!(read_from(&f, next2, 100).unwrap().0.len(), 0);
        // from inside a line: from the next one
        let (rows, next3) = read_from(&f, head.len() as u64 + 5, 100).unwrap();
        assert_eq!((rows.len(), rows[0].x, next3), (1, 10.02, next2));
        assert_eq!(read_from(&f, next, 100).unwrap().0[0].x, 10.02);
        // at most max lines
        assert_eq!(read_from(&f, 0, 3).unwrap().0.len(), 1);
        std::fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn sensors_beside_a_recording() {
        let dir = std::env::temp_dir().join(format!("scribbler-vib-sensors-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let rec = dir.join("vib-1.csv");
        assert_eq!(sensor_stem(&rec, "noz"), dir.join("vib-1-accel-noz"));
        assert_eq!(sensor_stem(&rec, "a b"), dir.join("vib-1-accel-a_b"));
        // one step at 0.1 s: moving from 0.1 to 0.1 + SETTLE_S; still before and after
        let rows = step_rows(&[0.1], 1.0);
        let mut text = String::from("# scribbler vibration recorder\n");
        for r in &rows {
            text += &format!("{:.6},{:.6},100,{:.4},{:.4},{:.3},{:.3},0.0,0.0\n", r.t, r.real, r.x, r.y, r.dx, r.dy);
        }
        std::fs::write(&rec, text).unwrap();
        // readings every 1/400 s; +-10 mm/s^2 alternating in X while still, 1000 while moving
        let mut acc = String::from("# scribbler accelerometer readings: LIS2DW12 (accelerometer 0 of the printer's), ...\n#printer_s,raw_x,raw_y,raw_z,x_mms2,y_mms2,z_mms2\n\
                                    # LIS2DW12 at 1600 a second, +-16 g: 0.478 mm/s^2 a unit of raw\n");
        for k in 0..400 {
            let t = k as f64 / 400.0;
            let busy = (0.099..=0.301).contains(&t);
            let x = if busy {
                1000.0
            } else if k % 2 == 0 {
                10.0
            } else {
                -10.0
            };
            acc += &format!("{t:.6},{},0,{},{x:.1},0.0,9806.6\n", (x / 0.478) as i32, (9806.6 / 0.478) as i32);
        }
        std::fs::write(dir.join("vib-1-accel-noz.csv"), acc).unwrap();
        std::fs::write(dir.join("vib-10-accel-noz.csv"), "not this recording's").unwrap();
        assert_eq!(sensor_files(&rec), [dir.join("vib-1-accel-noz.csv")]);
        assert_eq!(sensor_kind(&dir.join("vib-1-accel-noz.csv")).as_deref(), Some("LIS2DW12"));
        let r = rows_json(&dir.join("vib-1-accel-noz.csv"), 0, 5).unwrap();
        assert_eq!((r["kind"].as_str(), r["rows"].as_array().unwrap().len(), r["rows"][1][4].as_f64()), (Some("sensor"), 2, Some(-10.0)));
        let r = rows_json(&rec, 0, 5).unwrap();
        assert_eq!((r["kind"].as_str(), r["rows"].as_array().unwrap().len()), (Some("recording"), 4));
        let s = summary(&rec).unwrap();
        let v = &s["sensors"][0];
        assert_eq!(v["readings"], 400);
        assert!((v["per_s"].as_f64().unwrap() - 400.0).abs() < 1e-6, "{v}");
        assert_eq!(v["kind"], "LIS2DW12");
        // still: the readings outside 0.1-0.3 s; their X swings +-10 about 0
        assert!((v["still_rms_mms2"][0].as_f64().unwrap() - 10.0).abs() < 0.05, "{v}");
        assert_eq!(v["still_rms_mms2"][1], 0.0);
        assert!(v["still"].as_u64().unwrap() > 300 && v["still"].as_u64().unwrap() < 330, "{v}");
        std::fs::remove_dir_all(&dir).ok();
    }
}
