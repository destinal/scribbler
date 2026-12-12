//! The synchronised export beside a vibration recording (`scribbler vib ID start [FILE] --export`), for
//! tools that work with phase - a FieldShaper-like motor-phase correction or an input-shaper fit. Off
//! unless asked: it costs the emulators a write per step and per sensor sample.
//!
//! What it writes, beside the recording `<stem>.csv`:
//! - `<stem>-export.json`: the index - which file is which chip's, the clock, the units, what the
//!   printer ran with;
//! - `<stem>-export-chipN.fsx`: what chip N's emulator saw (qemu/hw/arm/fieldshaper.c.inc says the
//!   format: a header with a JSON text, then 32-byte little-endian records): every step pulse of the
//!   motors on that chip with its direction and the driver's electrical phase (MSCNT, MSCURACT), every
//!   accelerometer sample as the chip made it (raw, and the same without noise) and when the firmware
//!   read it, the true head position from the resonance model (the chip that steps X), and the
//!   chip's own clock against the shared one;
//! - `<stem>-export-klipper.jsonl`: Klipper's own view, from its API socket through our adb: the
//!   toolhead's trapezoid queue (motion_report/dump_trapq: the commanded trajectory) and each
//!   stepper's step queue (motion_report/dump_stepper), the messages as Klipper sent them, and the
//!   MCUs' constants (CLOCK_FREQ). A Klipper print time maps onto the shared clock through the main
//!   MCU's CLOCK records (Klipper's print time is that chip's clock over its CLOCK_FREQ).
//!
//! Every time in the .fsx files is in ns on the printer's shared clock - the logic analyzer's
//! (`scribbler capture`) - so step pulses line up with a capture of the same run exactly.
//!
//! tools/fsx.py reads all of it (numpy or plain Python) and turns it into CSV.

use crate::machine::Machine;
use crate::qmp::ask;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

pub const RECORD: usize = 32;
pub const MAGIC: &[u8; 13] = b"SCRIBBLER-FSX";

/// One record of a chip's file (fieldshaper.c.inc).
#[derive(Clone, Debug, PartialEq)]
pub enum Rec {
    /// a step pulse: motor (0 X/A, 1 Y/B, 2 Z, 3 E), DIR high, the count went up, the count did not change,
    /// MSCNT is a driver's; MSCNT, CUR_A, CUR_B after it; the count after it; MSCNT's change a pulse; the motor's
    /// own position error (um)
    Step {
        t: i64,
        motor: u8,
        dir_high: bool,
        up: bool,
        held: bool,
        driver: bool,
        mscnt: u16,
        cur_a: i16,
        cur_b: i16,
        count: i64,
        per_pulse: u16,
        err_um: f32,
    },
    /// an accelerometer's sample as made: raw on the printer's axes, without noise (mm/s^2), mm/s^2 per raw unit
    Sample { t: i64, sensor: u8, raw: [i16; 3], ideal: [f32; 3], lsb: f32 },
    /// the firmware took a sample out: its SAMPLE's time, raw as read
    Read { t: i64, sensor: u8, sample_t: i64, raw: [i16; 3] },
    /// the head: where the steps put it (mm), the true head less that (um), Z, the time factor (%)
    Head { t: i64, slow_pct: u16, x: f32, y: f32, dev_x_um: f32, dev_y_um: f32, z: f32 },
    /// a chip's clock: its frequency, its cycle counter (Klipper's clock for it), the emulator's own time
    Clock { t: i64, chip: u8, hz: u32, cycles: u64, virt_ns: i64 },
}

impl Rec {
    pub fn t(&self) -> i64 {
        match self {
            Rec::Step { t, .. } | Rec::Sample { t, .. } | Rec::Read { t, .. } | Rec::Head { t, .. } | Rec::Clock { t, .. } => *t,
        }
    }
}

fn u16_at(b: &[u8], i: usize) -> u16 {
    u16::from_le_bytes([b[i], b[i + 1]])
}
fn i16_at(b: &[u8], i: usize) -> i16 {
    u16_at(b, i) as i16
}
fn u32_at(b: &[u8], i: usize) -> u32 {
    u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]])
}
fn f32_at(b: &[u8], i: usize) -> f32 {
    f32::from_bits(u32_at(b, i))
}
fn u64_at(b: &[u8], i: usize) -> u64 {
    u64::from_le_bytes(b[i..i + 8].try_into().unwrap())
}
fn i64_at(b: &[u8], i: usize) -> i64 {
    u64_at(b, i) as i64
}

/// One record from its 32 bytes; None: a kind this reader does not know (skipped).
pub fn record(b: &[u8]) -> Option<Rec> {
    let t = i64_at(b, 0);
    Some(match b[8] {
        1 => {
            let f = u16_at(b, 10);
            Rec::Step {
                t,
                motor: b[9],
                dir_high: f & 1 != 0,
                up: f & 2 != 0,
                held: f & 4 != 0,
                driver: f & 8 != 0,
                mscnt: u16_at(b, 12),
                cur_a: i16_at(b, 14),
                count: i64_at(b, 16),
                cur_b: i16_at(b, 24),
                per_pulse: u16_at(b, 26),
                err_um: f32_at(b, 28),
            }
        }
        2 => Rec::Sample {
            t,
            sensor: b[9],
            raw: [i16_at(b, 10), i16_at(b, 12), i16_at(b, 14)],
            ideal: [f32_at(b, 16), f32_at(b, 20), f32_at(b, 24)],
            lsb: f32_at(b, 28),
        },
        3 => Rec::Read { t, sensor: b[9], sample_t: i64_at(b, 16), raw: [i16_at(b, 24), i16_at(b, 26), i16_at(b, 28)] },
        4 => Rec::Head {
            t,
            slow_pct: u16_at(b, 10),
            x: f32_at(b, 12),
            y: f32_at(b, 16),
            dev_x_um: f32_at(b, 20),
            dev_y_um: f32_at(b, 24),
            z: f32_at(b, 28),
        },
        5 => Rec::Clock { t, chip: b[9], hz: u32_at(b, 12), cycles: u64_at(b, 16), virt_ns: i64_at(b, 24) },
        _ => return None,
    })
}

/// A chip's file: its header's JSON and its records (a last record cut off where the emulator stopped is left out).
pub fn read(path: &Path) -> Result<(Value, Vec<Rec>)> {
    let mut b = Vec::new();
    std::fs::File::open(path).with_context(|| format!("{}", path.display()))?.read_to_end(&mut b)?;
    if b.len() < 32 || &b[..13] != MAGIC {
        bail!("{}: not a scribbler export file", path.display());
    }
    let (version, size, len) = (u32_at(&b, 16), u32_at(&b, 20) as usize, u32_at(&b, 24) as usize);
    if version != 1 || size != RECORD || 32 + len > b.len() {
        bail!("{}: export format {version}, records of {size} bytes: this reader knows 1 and {RECORD}", path.display());
    }
    let header: Value = serde_json::from_slice(&b[32..32 + len]).with_context(|| format!("{}: its header", path.display()))?;
    let recs = b[32 + len..].chunks_exact(RECORD).filter_map(record).collect();
    Ok((header, recs))
}

/// The files of an export: its index (`<stem>-export.json`) and each chip's file, by the index.
pub fn index_of(rec: &Path) -> PathBuf {
    let stem = rec.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_else(|| "vib".into());
    rec.with_file_name(format!("{stem}-export.json"))
}

fn stem_of(rec: &Path) -> PathBuf {
    let stem = rec.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_else(|| "vib".into());
    rec.with_file_name(format!("{stem}-export"))
}

/// Starts the export in every chip's emulator, beside the recording `rec` whose first line is at `t0` (shared clock,
/// ns); the Klipper capture in a process of its own, unless `klipper` is false. -> the index's path.
pub fn start(m: &Machine, rec: &Path, t0: i64, head_us: u32, klipper: bool) -> Result<PathBuf> {
    let eps = m.endpoints();
    let stem = stem_of(rec);
    let stem_text = stem.to_str().ok_or_else(|| anyhow!("{}: not a path the emulator can take", stem.display()))?;
    let mut chips = Vec::new();
    for (i, name) in m.chip_names().into_iter().enumerate() {
        let Some(e) = eps.find(&format!("{name}-qmp")) else { continue };
        let cmd = format!("export {stem_text} {t0} head_us={head_us}");
        if let Err(err) = ask(&e, "qom-set", json!({"path": "/machine", "property": "vib", "value": cmd})) {
            return Err(err).with_context(|| format!("the {name} chip's emulator: the export (an emulator from before it?)"));
        }
        let file = PathBuf::from(format!("{stem_text}-chip{i}.fsx"));
        chips.push(json!({"chip": i, "name": name, "file": file.file_name().map(|f| f.to_string_lossy().into_owned())}));
    }
    if chips.is_empty() {
        bail!("no chip's emulator answers");
    }
    let klipper_file = format!("{}-klipper.jsonl", stem.file_name().map(|f| f.to_string_lossy().into_owned()).unwrap_or_default());
    let desc = m.desc();
    let index = json!({
        "format": "scribbler-export", "version": 1,
        "printer": m.id, "model": m.meta["model"],
        "recording": rec.file_name().map(|f| f.to_string_lossy().into_owned()),
        "t0_ns": t0, "head_us": head_us,
        "clock": "every time in the .fsx files: ns on the printer's shared clock (the logic analyzer's); t0_ns is the recording's first line",
        "chips": chips,
        "klipper": if klipper { json!(klipper_file) } else { Value::Null },
        "corexy": desc["kinematics"] == "corexy" || desc["corexy"] == true,
        "settings": {"accel_ideal": desc["accel_ideal"] == true, "accel_exact": desc["accel_exact"] == true,
                     "resonance": if desc["resonance_setting"].is_null() { json!("model") } else { desc["resonance_setting"].clone() }},
        "units": {"t": "ns", "count": "microsteps", "mscnt": "0..1023, one electrical turn (four full steps)",
                  "err_um": "um of the motor's own travel", "raw": "the chip's data registers on the printer's axes",
                  "ideal": "mm/s^2, gravity in", "x, y, z": "mm", "dev": "um", "cycles": "the chip's cycle counter (Klipper's clock)"},
        "started_unix": crate::tools::unix_now(),
    });
    let path = index_of(rec);
    std::fs::write(&path, serde_json::to_vec_pretty(&index)?)?;
    if klipper {
        let out = rec.with_file_name(&klipper_file);
        let cli = crate::paths::cli();
        let out_text = out.to_string_lossy().into_owned();
        let mut cmd = crate::detach::command(&cli, &["vib", &m.id, "klipper", &out_text], &format!("scribbler vib klipper {}", m.id));
        cmd.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        crate::detach::spawn(&mut cmd).with_context(|| format!("{}: the Klipper capture", cli.display()))?;
    }
    Ok(path)
}

/// Whether some chip's emulator still exports.
pub fn exporting(m: &Machine) -> bool {
    let eps = m.endpoints();
    m.chip_names().iter().any(|name| {
        eps.find(&format!("{name}-qmp"))
            .and_then(|e| ask(&e, "qom-get", json!({"path": "/machine", "property": "vib"})).ok())
            .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
            .is_some_and(|v| v["export"].is_object())
    })
}

/// Klipper's API requests of the capture, each ended by 0x03.
fn klipper_requests() -> Vec<u8> {
    let mut out = Vec::new();
    let mut put = |v: Value| {
        out.extend(v.to_string().into_bytes());
        out.push(3);
    };
    put(json!({"id": 1, "method": "objects/list", "params": {}}));
    put(
        json!({"id": 2, "method": "motion_report/dump_trapq", "params": {"name": "toolhead", "response_template": {"q": "trapq toolhead"}}}),
    );
    for (i, s) in ["stepper_x", "stepper_y", "stepper_z", "extruder"].iter().enumerate() {
        put(json!({"id": 10 + i, "method": "motion_report/dump_stepper",
                   "params": {"name": s, "response_template": {"q": format!("stepper {s}")}}}));
    }
    out
}

/// The MCUs' objects (Klipper's "mcu", "mcu NAME"), asked once the list is known.
fn mcu_query(list: &Value) -> Option<Vec<u8>> {
    let names: Vec<&str> =
        list["result"]["objects"].as_array()?.iter().filter_map(Value::as_str).filter(|n| *n == "mcu" || n.starts_with("mcu ")).collect();
    let objects: serde_json::Map<String, Value> = names.iter().map(|n| (n.to_string(), Value::Null)).collect();
    let mut b = json!({"id": 3, "method": "objects/query", "params": {"objects": objects}}).to_string().into_bytes();
    b.push(3);
    Some(b)
}

/// The Klipper capture (`vib ID klipper FILE`): Klipper's motion_report dumps and its MCUs' constants into FILE, a JSON
/// line each as Klipper sent them, while the export goes on (asked every second) and `more()` says so. Again after
/// Klipper restarts. -> the messages written.
pub fn klipper_capture(m: &Machine, out: &Path, more: &dyn Fn() -> bool) -> Result<u64> {
    let mut f = std::io::BufWriter::new(std::fs::File::create(out).with_context(|| format!("{}", out.display()))?);
    writeln!(f, "{}", json!({"scribbler": "klipper capture", "printer": m.id, "started_unix": crate::tools::unix_now()}))?;
    let mut n = 0u64;
    // (asked of the emulators once a second; once the export has ended, it stays ended)
    let mut asked = (Instant::now(), true);
    let going = |asked: &mut (Instant, bool)| -> bool {
        if asked.1 && asked.0.elapsed() >= Duration::from_secs(1) {
            *asked = (Instant::now(), more() && exporting(m));
        }
        asked.1
    };
    // (the export is told to start in each emulator before this runs: wait for it a little)
    std::thread::sleep(Duration::from_millis(500));
    while going(&mut asked) {
        let Ok(conn) = crate::adb::Connection::to(m) else {
            std::thread::sleep(Duration::from_secs(1));
            continue;
        };
        let Some(mut s) = crate::tools::open_klippy_socket(&conn) else {
            writeln!(f, "{}", json!({"scribbler": "Klipper's socket does not open", "unix": crate::tools::unix_now()}))?;
            conn.close();
            std::thread::sleep(Duration::from_secs(2));
            continue;
        };
        use crate::qmp::Stream;
        let _ = s.set_timeout(Some(Duration::from_millis(300)));
        if s.write_all(&klipper_requests()).is_err() {
            conn.close();
            continue;
        }
        let mut pending = Vec::new();
        let mut buf = vec![0u8; 1 << 16];
        loop {
            if !going(&mut asked) {
                break;
            }
            let k = match s.read(&mut buf) {
                Ok(0) => break,
                Ok(k) => k,
                Err(e) if matches!(e.kind(), std::io::ErrorKind::TimedOut | std::io::ErrorKind::WouldBlock) => continue,
                Err(_) => break,
            };
            pending.extend_from_slice(&buf[..k]);
            while let Some(i) = pending.iter().position(|&b| b == 3) {
                let msg: Vec<u8> = pending.drain(..=i).collect();
                let msg = &msg[..msg.len() - 1];
                f.write_all(msg)?;
                f.write_all(b"\n")?;
                n += 1;
                if let Ok(v) = serde_json::from_slice::<Value>(msg) {
                    if v["id"] == 1 {
                        if let Some(q) = mcu_query(&v) {
                            let _ = s.write_all(&q);
                        }
                    }
                }
            }
        }
        f.flush()?;
        conn.close();
    }
    writeln!(f, "{}", json!({"scribbler": "klipper capture ended", "unix": crate::tools::unix_now(), "messages": n}))?;
    f.flush()?;
    Ok(n)
}

/// A chip's file as read: its number, its header, its records.
pub type ChipFile = (u64, Value, Vec<Rec>);

/// The export's chips' files, as its index names them.
pub fn load(index: &Path) -> Result<(Value, Vec<ChipFile>)> {
    let ix: Value = serde_json::from_slice(&std::fs::read(index).with_context(|| format!("{}", index.display()))?)?;
    let dir = index.parent().unwrap_or(Path::new("."));
    let mut out = Vec::new();
    for c in ix["chips"].as_array().into_iter().flatten() {
        let Some(file) = c["file"].as_str() else { continue };
        let p = dir.join(file);
        if p.is_file() {
            let (h, r) = read(&p)?;
            out.push((c["chip"].as_u64().unwrap_or(0), h, r));
        }
    }
    Ok((ix, out))
}

/// The amplitude (um) and phase (deg) of `dev` at the angle `ang` (rad): a lock-in, 2 |sum dev e^-i ang| / n.
pub fn lock_in(dev: &[f64], ang: &[f64]) -> Option<(f64, f64)> {
    if dev.len() < 16 || dev.len() != ang.len() {
        return None;
    }
    let (mut c, mut s) = (0.0, 0.0);
    for (d, a) in dev.iter().zip(ang) {
        c += d * a.cos();
        s += d * a.sin();
    }
    let n = dev.len() as f64;
    // dev = A sin(ang + psi): A cos(psi) sin(ang) + A sin(psi) cos(ang)
    Some((2.0 * (c * c + s * s).sqrt() / n, c.atan2(s).to_degrees()))
}

/// Per motor (X/A, Y/B), the head's deviation along that motor's travel (CoreXY: dev_x + dev_y for A, dev_x - dev_y
/// for B) against the motor's electrical phase (MSCNT) at harmonics 1, 2 and 4, and against a belt's 2 mm teeth: a
/// lock-in over the head records while that motor turns (its MSCNT moved since the record before). um.
pub fn vfa_metrics(index: &Path) -> Result<Value> {
    let (ix, chips) = load(index)?;
    let corexy = ix["corexy"] == true || chips.iter().any(|(_, h, _)| h["corexy"] == true);
    let mut steps: [Vec<(i64, u16, i64)>; 2] = [Vec::new(), Vec::new()];
    let mut heads = Vec::new();
    let mut spm = [0.0f64; 2];
    for (_, h, recs) in &chips {
        for mo in h["motors"].as_array().into_iter().flatten() {
            if let (Some(k), Some(s)) = (mo["motor"].as_u64(), mo["steps_per_mm"].as_f64()) {
                if k < 2 {
                    spm[k as usize] = s;
                }
            }
        }
        for r in recs {
            match r {
                Rec::Step { t, motor, mscnt, count, .. } if *motor < 2 => steps[*motor as usize].push((*t, *mscnt, *count)),
                Rec::Head { t, dev_x_um, dev_y_um, .. } => heads.push((*t, *dev_x_um as f64, *dev_y_um as f64)),
                _ => {}
            }
        }
    }
    let mut out = serde_json::Map::new();
    for k in 0..2 {
        let st = &steps[k];
        let name = if corexy { ["a", "b"][k] } else { ["x", "y"][k] };
        let (mut dev, mut ph, mut mm) = (Vec::new(), Vec::new(), Vec::new());
        let mut i = 0;
        let mut last: Option<u16> = None;
        for &(t, dx, dy) in &heads {
            while i < st.len() && st[i].0 <= t {
                i += 1;
            }
            if i == 0 {
                continue;
            }
            let (_, msc, cnt) = st[i - 1];
            if last.is_some_and(|l| l != msc) {
                dev.push(if corexy {
                    if k == 0 {
                        dx + dy
                    } else {
                        dx - dy
                    }
                } else if k == 0 {
                    dx
                } else {
                    dy
                });
                ph.push(2.0 * std::f64::consts::PI * msc as f64 / 1024.0);
                mm.push(if spm[k] > 0.0 { cnt as f64 / spm[k] } else { 0.0 });
            }
            last = Some(msc);
        }
        let mut m = serde_json::Map::new();
        for h in [1.0, 2.0, 4.0] {
            let a: Vec<f64> = ph.iter().map(|p| p * h).collect();
            m.insert(
                format!("electrical_{h}"),
                lock_in(&dev, &a).map(|(a, p)| json!({"um": r3(a), "phase_deg": r3(p)})).unwrap_or(Value::Null),
            );
        }
        let belt: Vec<f64> = mm.iter().map(|x| 2.0 * std::f64::consts::PI * x / 2.0).collect();
        m.insert("belt_2mm".into(), lock_in(&dev, &belt).map(|(a, p)| json!({"um": r3(a), "phase_deg": r3(p)})).unwrap_or(Value::Null));
        m.insert("samples".into(), json!(dev.len()));
        out.insert(name.into(), Value::Object(m));
    }
    Ok(Value::Object(out))
}

fn r3(x: f64) -> f64 {
    (x * 1e3).round() / 1e3
}

/// Cross-axis leakage from a vibration recording (vib.rs's CSV): while only X is stepped (it moved in the last 0.2 s, Y
/// not in the last 0.3 s: a 40 Hz mode at damping 0.07 has rung down to 1/200 by then), the RMS of the head's Y deviation as a share of its X deviation's, % - and the other way
/// round. {"x_to_y": %, "y_to_x": %, "ms": [X's, Y's]}; null where an axis never moved alone.
pub fn leakage(csv: &Path) -> Result<Value> {
    let text = std::fs::read_to_string(csv).with_context(|| format!("{}", csv.display()))?;
    let (mut last_x, mut last_y) = (f64::NEG_INFINITY, f64::NEG_INFINITY);
    // (an axis moves once it is 0.02 mm from where it was last seen moving: on CoreXY the stepped X and Y each wobble
    // by a microstep while only the other moves, as the two motors step in turn)
    let mut at: Option<(f64, f64)> = None;
    let mut sums = [[0.0f64; 2]; 2];
    let mut counts = [0u64; 2];
    for line in text.lines() {
        let f: Vec<f64> = line.split(',').map(|x| x.trim().parse().unwrap_or(f64::NAN)).collect();
        if f.len() < 7 || f.iter().take(7).any(|x| x.is_nan()) {
            continue;
        }
        let (t, x, y, dx, dy) = (f[0], f[3], f[4], f[5], f[6]);
        let (ax, ay) = at.get_or_insert((x, y));
        if (x - *ax).abs() > 0.02 {
            (last_x, *ax) = (t, x);
        }
        if (y - *ay).abs() > 0.02 {
            (last_y, *ay) = (t, y);
        }
        for (k, (mine, other)) in [(last_x, last_y), (last_y, last_x)].into_iter().enumerate() {
            if t - mine <= 0.2 && t - other > 0.3 {
                let (own, cross) = if k == 0 { (dx, dy) } else { (dy, dx) };
                sums[k][0] += own * own;
                sums[k][1] += cross * cross;
                counts[k] += 1;
            }
        }
    }
    let pct = |k: usize| {
        if counts[k] < 50 || sums[k][0] <= 0.0 {
            Value::Null
        } else {
            json!(r3(100.0 * (sums[k][1] / sums[k][0]).sqrt()))
        }
    };
    Ok(json!({"x_to_y": pct(0), "y_to_x": pct(1), "ms": counts}))
}

/// `vib ID export-summary INDEX` and the A/B's figures: what each chip wrote, and the VFA lock-ins.
pub fn summary(index: &Path) -> Result<Value> {
    let (ix, chips) = load(index)?;
    let mut per = Vec::new();
    for (chip, h, recs) in &chips {
        let count = |k: u8| {
            recs.iter()
                .filter(|r| {
                    matches!(
                        (k, r),
                        (1, Rec::Step { .. })
                            | (2, Rec::Sample { .. })
                            | (3, Rec::Read { .. })
                            | (4, Rec::Head { .. })
                            | (5, Rec::Clock { .. })
                    )
                })
                .count()
        };
        per.push(json!({"chip": chip, "motors": h["motors"], "sensors": h["sensors"], "steps": count(1), "samples": count(2),
                        "reads": count(3), "head": count(4), "clock": count(5),
                        "span_s": match (recs.first(), recs.last()) { (Some(a), Some(b)) => r3((b.t() - a.t()) as f64 / 1e9), _ => 0.0 }}));
    }
    Ok(json!({"index": index, "printer": ix["printer"], "chips": per, "vfa": vfa_metrics(index)?}))
}

/// A resonance profile's "disturbances" (planted terms, all off unless a profile has them) and "sensor" (its timing),
/// checked for resonance::check_profile; into `out` as the emulator takes them (qemu/hw/arm/fieldshaper_desc.c.inc).
pub fn check_profile(o: &serde_json::Map<String, Value>, out: &mut serde_json::Map<String, Value>) -> Result<()> {
    let num = |v: &Value, w: &str| v.as_f64().filter(|x| x.is_finite()).ok_or_else(|| anyhow!("{w}: a number, not {v}"));
    let vec3 = |v: &Value, w: &str| -> Result<Value> {
        let a = v.as_array().filter(|a| (2..=3).contains(&a.len())).ok_or_else(|| anyhow!("{w}: [x, y, z]"))?;
        let mut r = a.iter().enumerate().map(|(i, x)| num(x, &format!("{w}[{i}]")).map(|x| json!(x))).collect::<Result<Vec<_>>>()?;
        r.resize(3, json!(0.0));
        Ok(Value::Array(r))
    };
    // a planted table: [[mm/s, um, phase_deg], ...], the speeds rising
    let speeds = |v: &Value, w: &str| -> Result<Value> {
        let a = v.as_array().filter(|a| (1..=32).contains(&a.len())).ok_or_else(|| anyhow!("{w}: 1 to 32 points [mm/s, um, phase_deg]"))?;
        let mut last = -1.0;
        let mut out = Vec::new();
        for (i, p) in a.iter().enumerate() {
            let wp = format!("{w}[{i}]");
            let p = p.as_array().filter(|p| p.len() == 3).ok_or_else(|| anyhow!("{wp}: [mm/s, um, phase_deg]"))?;
            let (s, um, ph) = (num(&p[0], &wp)?, num(&p[1], &wp)?, num(&p[2], &wp)?);
            if s < 0.0 || s <= last || s > 2000.0 {
                bail!("{wp}: speeds rising from 0 to 2000 mm/s, not {s} after {last}");
            }
            if um.abs() > 1e6 {
                bail!("{wp}: a size up to 1000000 (um, or mm/s^2 on a ripple term), not {um}");
            }
            last = s;
            out.push(json!([s, um, ph]));
        }
        Ok(Value::Array(out))
    };
    if let Some(m) = o.get("motors") {
        let m = m.as_object().ok_or_else(|| anyhow!("resonance.motors: an object {{\"a\": {{\"friction_deg\", ...}}, ...}}"))?;
        let mut n = serde_json::Map::new();
        for (name, v) in m {
            let w = format!("resonance.motors.{name}");
            let key = name.to_ascii_lowercase();
            if !matches!(key.as_str(), "x" | "y" | "a" | "b" | "z" | "e") {
                bail!("{w}: a motor, x, y, z or e (a, b: CoreXY's motors)");
            }
            let v =
                v.as_object().ok_or_else(|| anyhow!("{w}: an object {{\"friction_deg\", \"drag_deg\", \"corner_mms\", \"lag_us\"}}"))?;
            let mut mm = serde_json::Map::new();
            for (k, x) in v {
                let wk = format!("{w}.{k}");
                let (lo, hi) = match k.as_str() {
                    "friction_deg" | "drag_deg" => (0.0, 60.0),
                    "corner_mms" => (0.0, 5000.0),
                    "lag_us" => (0.0, 10_000.0),
                    "about" => {
                        mm.insert(k.clone(), x.clone());
                        continue;
                    }
                    _ => bail!("{wk}: no such key (friction_deg, drag_deg, corner_mms, lag_us)"),
                };
                let x = num(x, &wk)?;
                if !(lo..=hi).contains(&x) {
                    bail!("{wk}: {lo} to {hi}, not {x}");
                }
                mm.insert(k.clone(), json!(x));
            }
            n.insert(key, Value::Object(mm));
        }
        out.insert("motors".into(), Value::Object(n));
    }
    if let Some(l) = o.get("disturbances") {
        let l = l.as_array().ok_or_else(|| anyhow!("resonance.disturbances: a list of terms"))?;
        if l.len() > 16 {
            bail!("resonance.disturbances: 16 terms at most, not {}", l.len());
        }
        let mut terms = Vec::new();
        for (i, d) in l.iter().enumerate() {
            let w = format!("resonance.disturbances[{i}]");
            let d = d.as_object().ok_or_else(|| anyhow!("{w}: an object {{\"kind\", ...}}"))?;
            let kind = d.get("kind").map(|k| k.as_str().unwrap_or("?")).unwrap_or("motor");
            let keys: &[&str] = match kind {
                "motor" => &["kind", "motor", "per", "period_mm", "harmonic", "um", "phase_deg", "source", "moving", "speeds", "about"],
                "belt" => &["kind", "motor", "period_mm", "harmonic", "um", "phase_deg", "about"],
                "ripple" => {
                    &["kind", "motor", "per", "period_mm", "harmonic", "mms2", "phase_deg", "dir", "source", "moving", "speeds", "about"]
                }
                "extruder" => &["kind", "per", "period_mm", "harmonic", "mms2", "phase_deg", "dir", "about"],
                "fan" => &["kind", "fan", "hz", "harmonic", "mms2", "phase_deg", "plane", "about"],
                _ => bail!("{w}.kind: motor (a position error), belt (a belt's teeth), ripple (torque ripple), extruder (the extruder's stepping) or fan (a fan's imbalance), not {kind}"),
            };
            let mut n = serde_json::Map::new();
            for (k, v) in d {
                if !keys.contains(&k.as_str()) {
                    bail!("{w}: no key \"{k}\" for a {kind} term ({})", keys.join(", "));
                }
                let wk = format!("{w}.{k}");
                let v = match k.as_str() {
                    "kind" | "about" => v.clone(),
                    "motor" => {
                        let m = v.as_str().map(str::to_ascii_lowercase).unwrap_or_default();
                        if !matches!(m.as_str(), "x" | "y" | "a" | "b" | "z" | "e") {
                            bail!("{wk}: x, y, z or e (a, b: CoreXY's motors), not {v}");
                        }
                        json!(m)
                    }
                    "per" => {
                        if !matches!(v.as_str(), Some("electrical" | "rev" | "mm")) {
                            bail!("{wk}: electrical (MSCNT's turn, four full steps), rev (a turn of the pulley: period_mm) or mm (period_mm of travel), not {v}");
                        }
                        v.clone()
                    }
                    "period_mm" => json!(num(v, &wk)?)
                        .as_f64()
                        .filter(|x| *x > 0.0 && *x <= 1000.0)
                        .map(|x| json!(x))
                        .ok_or_else(|| anyhow!("{wk}: more than 0, up to 1000 mm"))?,
                    "harmonic" => json!(num(v, &wk)?)
                        .as_f64()
                        .filter(|x| *x > 0.0 && *x <= 64.0)
                        .map(|x| json!(x))
                        .ok_or_else(|| anyhow!("{wk}: more than 0, up to 64"))?,
                    "um" => json!(num(v, &wk)?)
                        .as_f64()
                        .filter(|x| x.abs() <= 1000.0)
                        .map(|x| json!(x))
                        .ok_or_else(|| anyhow!("{wk}: up to 1000 um"))?,
                    "mms2" => json!(num(v, &wk)?)
                        .as_f64()
                        .filter(|x| x.abs() <= 1e6)
                        .map(|x| json!(x))
                        .ok_or_else(|| anyhow!("{wk}: up to 1000000 mm/s^2"))?,
                    "phase_deg" => json!(num(v, &wk)?),
                    "hz" => json!(num(v, &wk)?)
                        .as_f64()
                        .filter(|x| *x > 0.0 && *x <= 2000.0)
                        .map(|x| json!(x))
                        .ok_or_else(|| anyhow!("{wk}: more than 0, up to 2000 Hz"))?,
                    "fan" => json!(v.as_u64().filter(|x| *x < 8).ok_or_else(|| anyhow!("{wk}: the fan's number, 0 to 7"))?),
                    "source" => {
                        if !matches!(v.as_str(), Some("drive" | "rotor" | "emf")) {
                            bail!("{wk}: drive (the driver's waveform: the same at every speed), rotor (detent torque: moves with the load angle) or emf (the back-EMF's: grows with speed), not {v}");
                        }
                        v.clone()
                    }
                    "moving" => {
                        if !matches!(v.as_str(), Some("+" | "-")) {
                            bail!("{wk}: \"+\" (only while the motor's count goes up) or \"-\", not {v}");
                        }
                        v.clone()
                    }
                    "speeds" => speeds(v, &wk)?,
                    "dir" => vec3(v, &wk)?,
                    "plane" => {
                        let a =
                            v.as_array().filter(|a| a.len() == 2).ok_or_else(|| anyhow!("{wk}: two directions [[x, y, z], [x, y, z]]"))?;
                        json!([vec3(&a[0], &format!("{wk}[0]"))?, vec3(&a[1], &format!("{wk}[1]"))?])
                    }
                    _ => unreachable!(),
                };
                n.insert(k.clone(), v);
            }
            let amp = if matches!(kind, "motor" | "belt") { "um" } else { "mms2" };
            if !n.contains_key(amp) {
                bail!("{w}: its size, \"{amp}\" ({})", if amp == "um" { "um of position error" } else { "mm/s^2 of force on the head" });
            }
            n.entry("kind").or_insert(json!(kind));
            terms.push(Value::Object(n));
        }
        out.insert("disturbances".into(), Value::Array(terms));
    }
    if let Some(s) = o.get("sensor") {
        let s = s.as_object().ok_or_else(|| anyhow!("resonance.sensor: an object {{\"odr_error_ppm\", \"delay_us\", \"jitter_us\"}}"))?;
        let mut n = serde_json::Map::new();
        for (k, v) in s {
            let w = format!("resonance.sensor.{k}");
            let (lo, hi) = match k.as_str() {
                "odr_error_ppm" => (-200_000.0, 200_000.0),
                "delay_us" => (-100_000.0, 100_000.0),
                "jitter_us" => (0.0, 100_000.0),
                "about" => {
                    n.insert(k.clone(), v.clone());
                    continue;
                }
                _ => bail!("{w}: no such key (odr_error_ppm, delay_us, jitter_us)"),
            };
            let x = num(v, &w)?;
            if !(lo..=hi).contains(&x) {
                bail!("{w}: {lo} to {hi}, not {x}");
            }
            n.insert(k.clone(), json!(x));
        }
        out.insert("sensor".into(), Value::Object(n));
    }
    Ok(())
}

/// What a profile adds to the model (resonance::say): ", 2 planted disturbances, the sensor's timing" or "".
pub fn say_profile(p: &Value) -> String {
    let mut s = String::new();
    if let Some(n) = p["disturbances"].as_array().map(Vec::len).filter(|n| *n > 0) {
        s += &format!(", {n} planted disturbance{}", if n == 1 { "" } else { "s" });
    }
    if p["sensor"].as_object().is_some_and(|o| o.keys().any(|k| k != "about")) {
        s += ", its own sensor timing";
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rec(t: i64, kind: u8, src: u8, rest: &[(usize, &[u8])]) -> Vec<u8> {
        let mut b = vec![0u8; RECORD];
        b[..8].copy_from_slice(&t.to_le_bytes());
        b[8] = kind;
        b[9] = src;
        for (at, v) in rest {
            b[*at..*at + v.len()].copy_from_slice(v);
        }
        b
    }

    #[test]
    fn records_as_the_emulator_writes_them() {
        let b = rec(
            1_000_000_123,
            1,
            1,
            &[
                (10, &11u16.to_le_bytes()),
                (12, &1008u16.to_le_bytes()),
                (14, &(-17i16).to_le_bytes()),
                (16, &(-5i64).to_le_bytes()),
                (24, &246i16.to_le_bytes()),
                (26, &16u16.to_le_bytes()),
                (28, &2.5f32.to_le_bytes()),
            ],
        );
        assert_eq!(
            record(&b),
            Some(Rec::Step {
                t: 1_000_000_123,
                motor: 1,
                dir_high: true,
                up: true,
                held: false,
                driver: true,
                mscnt: 1008,
                cur_a: -17,
                cur_b: 246,
                count: -5,
                per_pulse: 16,
                err_um: 2.5
            })
        );
        let b = rec(
            7,
            2,
            0,
            &[
                (10, &(-3i16).to_le_bytes()),
                (12, &4i16.to_le_bytes()),
                (14, &256i16.to_le_bytes()),
                (16, &1.5f32.to_le_bytes()),
                (24, &9806.65f32.to_le_bytes()),
                (28, &38.24f32.to_le_bytes()),
            ],
        );
        assert_eq!(record(&b), Some(Rec::Sample { t: 7, sensor: 0, raw: [-3, 4, 256], ideal: [1.5, 0.0, 9806.65], lsb: 38.24 }));
        let b = rec(9, 3, 1, &[(16, &7i64.to_le_bytes()), (24, &(-3i16).to_le_bytes()), (28, &1i16.to_le_bytes())]);
        assert_eq!(record(&b), Some(Rec::Read { t: 9, sensor: 1, sample_t: 7, raw: [-3, 0, 1] }));
        let b = rec(11, 5, 2, &[(12, &120_000_000u32.to_le_bytes()), (16, &(1u64 << 33).to_le_bytes()), (24, &5i64.to_le_bytes())]);
        assert_eq!(record(&b), Some(Rec::Clock { t: 11, chip: 2, hz: 120_000_000, cycles: 1 << 33, virt_ns: 5 }));
        assert_eq!(record(&rec(1, 9, 0, &[])), None);
    }

    #[test]
    fn a_file_with_its_header_and_a_cut_last_record() {
        let dir = std::env::temp_dir().join(format!("scribbler-fsx-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("x-chip0.fsx");
        let mut json = br#"{"chip": 0, "motors": [{"motor": 0, "steps_per_mm": 80}]}"#.to_vec();
        while !(32 + json.len()).is_multiple_of(32) {
            json.push(b' ');
        }
        let mut b = MAGIC.to_vec();
        b.resize(16, 0);
        b.extend(1u32.to_le_bytes());
        b.extend(32u32.to_le_bytes());
        b.extend((json.len() as u32).to_le_bytes());
        b.extend(0u32.to_le_bytes());
        b.extend(&json);
        b.extend(rec(5, 4, 0, &[(10, &100u16.to_le_bytes()), (12, &10.0f32.to_le_bytes()), (20, &(-1.25f32).to_le_bytes())]));
        b.extend(&rec(6, 4, 0, &[])[..20]);
        std::fs::write(&p, &b).unwrap();
        let (h, r) = read(&p).unwrap();
        assert_eq!(h["motors"][0]["steps_per_mm"], 80);
        assert_eq!(r, vec![Rec::Head { t: 5, slow_pct: 100, x: 10.0, y: 0.0, dev_x_um: -1.25, dev_y_um: 0.0, z: 0.0 }]);
        std::fs::write(&p, b"not this").unwrap();
        assert!(read(&p).is_err());
        std::fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn a_profiles_disturbances_and_sensor_are_checked() {
        let ok = crate::resonance::check_profile(&json!({"modes": [{"hz": 50, "drive": [1, 0], "sense": [1, 0]}],
            "disturbances": [{"kind": "motor", "motor": "A", "harmonic": 4, "um": 3, "phase_deg": 30},
                             {"kind": "fan", "mms2": 500, "hz": 80}, {"kind": "belt", "um": 2}],
            "sensor": {"odr_error_ppm": 300, "jitter_us": 5}}))
        .unwrap();
        assert_eq!(ok["disturbances"][0]["motor"], "a");
        assert_eq!(ok["disturbances"][1]["kind"], "fan");
        assert_eq!(ok["sensor"]["odr_error_ppm"], 300.0);
        assert_eq!(crate::resonance::say(&ok), "own profile, 1 mode, 3 planted disturbances, its own sensor timing");
        let ok = crate::resonance::check_profile(&json!({"modes": [{"hz": 50, "drive": [1, 0], "sense": [1, 0]}],
            "motors": {"A": {"friction_deg": 3, "drag_deg": 6, "corner_mms": 150, "lag_us": 40}},
            "disturbances": [{"kind": "motor", "motor": "a", "harmonic": 4, "um": 1.2, "phase_deg": 120, "source": "rotor"},
                             {"kind": "motor", "motor": "a", "harmonic": 2, "um": 1, "source": "emf", "moving": "+"},
                             {"kind": "motor", "motor": "b", "um": 1, "speeds": [[10, 2, 30], [100, 3, 60]]}]}))
        .unwrap();
        assert_eq!(ok["motors"]["a"]["corner_mms"], 150.0);
        assert_eq!(ok["disturbances"][0]["source"], "rotor");
        assert_eq!(ok["disturbances"][2]["speeds"][1], json!([100.0, 3.0, 60.0]));
        for bad in [
            json!({"disturbances": [{"kind": "wobble", "um": 1}]}),
            json!({"disturbances": [{"kind": "motor"}]}),
            json!({"disturbances": [{"kind": "belt", "mms2": 1}]}),
            json!({"disturbances": [{"kind": "motor", "motor": "q", "um": 1}]}),
            json!({"sensor": {"jitter_us": -1}}),
            json!({"sensor": {"late": 1}}),
            json!({"disturbances": [{"kind": "motor", "um": 1, "source": "wind"}]}),
            json!({"disturbances": [{"kind": "belt", "um": 1, "source": "rotor"}]}),
            json!({"disturbances": [{"kind": "motor", "um": 1, "speeds": [[50, 1, 0], [20, 1, 0]]}]}),
            json!({"disturbances": [{"kind": "motor", "um": 1, "moving": "up"}]}),
            json!({"motors": {"q": {"lag_us": 1}}}),
            json!({"motors": {"a": {"slip": 1}}}),
        ] {
            let mut p = bad.as_object().unwrap().clone();
            p.insert("modes".into(), json!([{"hz": 50, "drive": [1, 0], "sense": [1, 0]}]));
            assert!(crate::resonance::check_profile(&Value::Object(p)).is_err(), "{bad}");
        }
    }

    #[test]
    fn leakage_from_a_recording() {
        let dir = std::env::temp_dir().join(format!("scribbler-leak-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("v.csv");
        let mut text = "printer_s,real_s,slow_pct,x_mm,y_mm,dev_x_um,dev_y_um,acc_x,acc_y\n".to_string();
        for k in 0..3000 {
            let t = k as f64 / 1000.0;
            // X moves for the first second (10 um ringing, 1 um in Y), then Y alone (8 um, 4 um in X)
            let (x, y, dx, dy) = if t < 1.0 {
                (t * 10.0, 0.0, 10.0, 1.0)
            } else if t < 1.6 {
                (10.0, 0.0, 0.0, 0.0)
            } else {
                (10.0, t, 4.0, 8.0)
            };
            text += &format!("{t},{t},100,{x},{y},{dx},{dy},0,0\n");
        }
        std::fs::write(&p, text).unwrap();
        let l = leakage(&p).unwrap();
        assert_eq!((l["x_to_y"].as_f64(), l["y_to_x"].as_f64()), (Some(10.0), Some(50.0)), "{l}");
        std::fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn a_lock_in_finds_a_planted_sine() {
        let ang: Vec<f64> = (0..5000).map(|k| k as f64 * 0.0731).collect();
        let dev: Vec<f64> = ang.iter().map(|a| 3.0 * (a + 40f64.to_radians()).sin() + 0.5 * (2.0 * a).cos()).collect();
        let (amp, ph) = lock_in(&dev, &ang).unwrap();
        assert!((amp - 3.0).abs() < 0.01 && (ph - 40.0).abs() < 0.3, "{amp} {ph}");
    }
}
