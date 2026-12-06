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

/// Starts recording into `file` (default: the printer's folder, vib/vib-SECONDS.csv). -> the file.
pub fn start(m: &Machine, file: Option<&Path>) -> Result<PathBuf> {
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
    std::fs::create_dir_all(folder(m))?;
    std::fs::write(folder(m).join("last"), text)?;
    Ok(path)
}

/// Stops it. -> the file it wrote, if it recorded.
pub fn stop(m: &Machine) -> Result<Option<PathBuf>> {
    let mut file = None;
    for (name, e, s) in chips(m)? {
        if s["recording"] == true {
            ask(&e, "qom-set", json!({"path": "/machine", "property": "vib", "value": "stop"})).with_context(|| format!("the {name} chip's emulator"))?;
            file = s["path"].as_str().map(PathBuf::from);
        }
    }
    Ok(file)
}

/// Whether it records, where, how many lines so far.
pub fn status(m: &Machine) -> Result<Value> {
    let chips = chips(m)?;
    let rec = chips.iter().find(|(_, _, s)| s["recording"] == true);
    Ok(match rec {
        Some((name, _, s)) => json!({"recording": true, "chip": name, "path": s["path"], "rows": s["rows"]}),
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

pub fn read(path: &Path) -> Result<Vec<Row>> {
    let text = std::fs::read_to_string(path).with_context(|| format!("{}", path.display()))?;
    let mut rows = Vec::new();
    for line in text.lines() {
        if line.starts_with('#') || line.trim().is_empty() {
            continue;
        }
        let v: Vec<f64> = line.split(',').map(|w| w.trim().parse::<f64>()).collect::<std::result::Result<_, _>>()
            .map_err(|_| anyhow!("{}: not a line of the recorder's: {line}", path.display()))?;
        if v.len() < 9 {
            // (the last line, cut off where the printer stopped)
            continue;
        }
        rows.push(Row { t: v[0], real: v[1], slow: v[2], x: v[3], y: v[4], dx: v[5], dy: v[6], ax: v[7], ay: v[8] });
    }
    Ok(rows)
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
    if s.time > 0.0 { [(s.energy[0] / s.time).sqrt(), (s.energy[1] / s.time).sqrt()] } else { [0.0; 2] }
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

/// The summary of a recording: {"file", "rows", "run": {...}, "moves": [...]}.
pub fn summary(path: &Path) -> Result<Value> {
    let rows = read(path)?;
    if rows.len() < 2 {
        bail!("{}: nothing recorded yet", path.display());
    }
    Ok(summarise(&rows, &path.display().to_string()))
}

pub fn summarise(rows: &[Row], file: &str) -> Value {
    let n = rows.len();
    // the moves: [first row that stepped, row of the last step], pauses under GAP_S within
    let mut moves: Vec<(usize, usize)> = Vec::new();
    for i in 1..n {
        if rows[i].x != rows[i - 1].x || rows[i].y != rows[i - 1].y {
            match moves.last_mut() {
                Some(m) if rows[i].t - rows[m.1].t <= GAP_S => m.1 = i,
                _ => moves.push((i, i)),
            }
        }
    }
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
    let dominant = settle_hz.iter().find(|h| {
        acc += h.1;
        acc >= half
    }).map(|h| r4(h.0));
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

/// `vib ID start [FILE] | stop | status | summary [FILE]`
pub fn cli(m: &Machine, args: &[String]) -> Result<Value> {
    match args.first().map(String::as_str) {
        Some("start") => {
            let p = start(m, args.get(1).map(Path::new))?;
            Ok(json!({"recording": true, "path": p}))
        }
        Some("stop") => {
            let Some(p) = stop(m)? else { bail!("it was not recording") };
            let s = summary(&p)?;
            Ok(json!({"stopped": true, "path": p, "summary": write_summary(&p, &s)?, "run": s["run"]}))
        }
        Some("status") | None => status(m),
        Some("summary") => {
            let p = match args.get(1) {
                Some(f) => PathBuf::from(f),
                None => last(m).ok_or_else(|| anyhow!("nothing recorded yet: vib ID start"))?,
            };
            let s = summary(&p)?;
            Ok(json!({"path": p, "summary": write_summary(&p, &s)?, "run": s["run"]}))
        }
        Some(other) => bail!("vib ID start [FILE] | stop | status | summary [FILE]: not \"{other}\""),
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
        (0..(dur * 1000.0) as usize).map(|k| {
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
        }).collect()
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
        let e_ana: f64 = (500..200500).map(|k| {
            let tau = (k as f64 + 0.5) * 1e-6;
            (u * (-a * tau).exp() * ((wd * tau).cos() + a / wd * (wd * tau).sin())).powi(2) * 1e-6
        }).sum();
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
}
