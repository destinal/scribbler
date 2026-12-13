//! The height check ("printing at the wrong height"): while a print lays plastic, how high the nozzle
//! truly is over the bed under it - the board's own physics, written into motion.log as "h" lines
//! (printer_boards.c motion_report: the bed's shape and the Z motors' tilt in it; on a printer whose
//! tool heads each have a dock, the carried head's nozzle, and "h <ms> -" with none carried) - against the
//! height the G-code asked for there. The G-code's height is read from the file being printed, at
//! the place Klipper's virtual_sdcard has reached (print_stats / virtual_sdcard, through Moonraker
//! or Klipper's own socket over adb): the Z of the last move there that extrudes, so a Z-hop or a
//! travel does not count. A bed mesh, the probe's Z offset and a little babystepping all keep the
//! nozzle within the tolerance of that height (0.5 mm unless the setting `height_check_mm` says
//! otherwise; `off` switches it off); a print laid in the air (a desync of Klipper's Z, a wrong
//! offset, a power-loss resume declaring a height the nozzle is not at) or pressed into the bed
//! is not. Only a sustained difference counts: 2 mm of filament laid beyond the tolerance in a row.
//!
//! What it finds is kept in the printer's folder (`FILE`), shown by `status` as "plastic_laid" and
//! in the printer window, and run-test fails a print it flags ("wrong-height"). It is the physics'
//! verdict, not the 3D view's drawing. It is a diagnostic: on by default.
//!
//! Place: Klipper reads the file a little ahead of the moves it is making (its queue of moves, up
//! to a couple of seconds), so at a layer change the G-code's height can be the next layer's for a
//! moment: one layer's height, within the tolerance.

use crate::machine::Machine;
use serde_json::{json, Value};
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;
use std::time::Duration;

/// The printer's setting: the tolerance in mm, or "off".
pub const KEY: &str = "height_check_mm";
/// The tolerance unless the setting says otherwise, mm.
pub const TOLERANCE_MM: f64 = 0.5;
/// How much filament must be laid beyond the tolerance in a row before it counts, mm.
pub const SUSTAINED_MM: f64 = 2.0;
/// The verdict, in the printer's folder (the current print's or the last one's).
pub const FILE: &str = "height-check.json";

/// The setting checked: Some(tolerance) or None for off.
pub fn check_setting(v: &Value) -> Result<Option<f64>, String> {
    let bad = || format!("{KEY}: the tolerance in mm (0.05 to 50; {TOLERANCE_MM} unless set), or off");
    match v {
        Value::Null => Ok(Some(TOLERANCE_MM)),
        Value::String(s) if s == "off" => Ok(None),
        Value::String(s) => s.trim().parse::<f64>().ok().filter(|t| (0.05..=50.0).contains(t)).map(Some).ok_or_else(bad),
        Value::Number(n) => n.as_f64().filter(|t| (0.05..=50.0).contains(t)).map(Some).ok_or_else(bad),
        _ => Err(bad()),
    }
}

/// The tolerance a printer has now (None: the check is off).
pub fn tolerance(m: &Machine) -> Option<f64> {
    check_setting(&m.meta["settings"][KEY]).unwrap_or(Some(TOLERANCE_MM))
}

// ---- the G-code's heights

/// Where the G-code's extruding height changes: (the byte after the line, Z of the last extruding
/// move, its layer from 1), in the file's order.
#[derive(Default, Debug)]
pub struct Plan {
    steps: Vec<(u64, f64, u32)>,
}

impl Plan {
    /// Reads a G-code file's moves: absolute and relative positions (G90/G91, M82/M83), G92, and
    /// which moves extrude (E forward with X or Y). A layer is a rise of the extruding height of
    /// at least 0.05 mm.
    pub fn parse(text: &[u8]) -> Plan {
        let (mut abs, mut abs_e) = (true, true);
        let (mut z, mut e) = (0.0f64, 0.0f64);
        let (mut layer, mut layer_z) = (0u32, f64::NEG_INFINITY);
        let mut plan = Plan::default();
        let mut at = 0u64;
        for raw in text.split(|b| *b == b'\n') {
            at += raw.len() as u64 + 1;
            let line = String::from_utf8_lossy(raw);
            let code = line.split(';').next().unwrap_or("").trim().to_ascii_uppercase();
            let mut words = code.split_whitespace();
            let Some(cmd) = words.next() else { continue };
            let val = |w: &str| w[1..].parse::<f64>().ok();
            match cmd {
                "G90" => abs = true,
                "G91" => abs = false,
                "M82" => abs_e = true,
                "M83" => abs_e = false,
                "G92" => {
                    for w in words {
                        match w.as_bytes()[0] {
                            b'Z' => z = val(w).unwrap_or(z),
                            b'E' => e = val(w).unwrap_or(e),
                            _ => {}
                        }
                    }
                }
                "G0" | "G1" | "G2" | "G3" => {
                    let (mut xy, mut de) = (false, 0.0);
                    for w in words {
                        let Some(v) = val(w) else { continue };
                        match w.as_bytes()[0] {
                            b'X' | b'Y' => xy = true,
                            b'Z' => z = if abs { v } else { z + v },
                            b'E' => {
                                de = if abs && abs_e { v - e } else { v };
                                e = if abs && abs_e { v } else { e + v };
                            }
                            _ => {}
                        }
                    }
                    if xy && de > 0.0 {
                        if z > layer_z + 0.05 {
                            layer += 1;
                            layer_z = z;
                        } else if z < layer_z - 0.05 {
                            layer_z = z; // (lower again: a part printed after another, not a new layer)
                        }
                        if plan.steps.last().is_none_or(|s| (s.1 - z).abs() > 1e-6 || s.2 != layer) {
                            plan.steps.push((at, z, layer));
                        }
                    }
                }
                _ => {}
            }
        }
        plan
    }

    /// The extruding height and layer the file has reached at byte `pos`; None before its first extruding move.
    pub fn at(&self, pos: u64) -> Option<(f64, u32)> {
        let i = self.steps.partition_point(|s| s.0 <= pos);
        (i > 0).then(|| (self.steps[i - 1].1, self.steps[i - 1].2))
    }

    /// Of the extruding heights between bytes `from` and `to` (the one in force at `from` and every
    /// one after it up to `to`), the nearest to `truth`, with its layer. Klipper reads the file ahead
    /// of the moves it makes: what is laid between two looks at its place was asked for somewhere
    /// in that stretch.
    pub fn nearest(&self, from: u64, to: u64, truth: f64) -> Option<(f64, u32)> {
        let i = self.steps.partition_point(|s| s.0 <= from.min(to));
        let j = self.steps.partition_point(|s| s.0 <= to);
        self.steps[i.saturating_sub(1)..j.max(i)]
            .iter()
            .map(|s| (s.1, s.2))
            .min_by(|a, b| (a.0 - truth).abs().total_cmp(&(b.0 - truth).abs()))
    }
}

// ---- the check

/// One print's check.
#[derive(Debug)]
pub struct Check {
    pub tolerance: f64,
    pub file: String,
    pub layers: u32,
    first_z: Option<f64>,
    first: Vec<f64>,
    /// the worst difference, true less asked (mm): its size, layer, G-code Z and true height
    worst: Option<(f64, u32, f64, f64)>,
    /// laid beyond the tolerance in a row: filament mm, and which way (1 above, -1 below)
    run: (f64, i32),
    /// the first sustained one: (way, layer, G-code Z, true height)
    pub flagged: Option<(i32, u32, f64, f64)>,
    pub samples: u64,
}

impl Check {
    pub fn new(file: &str, tolerance: f64) -> Check {
        Check {
            tolerance,
            file: file.to_string(),
            layers: 0,
            first_z: None,
            first: Vec::new(),
            worst: None,
            run: (0.0, 0),
            flagged: None,
            samples: 0,
        }
    }

    /// A moment that laid `de` mm of filament with the nozzle `truth` mm over the bed, where the
    /// G-code asked for `asked` on `layer`.
    pub fn sample(&mut self, truth: f64, asked: f64, layer: u32, de: f64) {
        self.samples += 1;
        self.layers = self.layers.max(layer);
        if layer == 1 {
            self.first_z.get_or_insert(asked);
            if self.first.len() < 50_000 {
                self.first.push(truth);
            }
        }
        let diff = truth - asked;
        if self.worst.is_none_or(|w| diff.abs() > w.0.abs()) {
            self.worst = Some((diff, layer, asked, truth));
        }
        // beyond the tolerance, or the nozzle at or under the bed's surface while it lays plastic
        let way = if diff > self.tolerance {
            1
        } else if diff < -self.tolerance || truth <= 0.0 {
            -1
        } else {
            0
        };
        if way == 0 || way != self.run.1 {
            self.run = (0.0, way);
        }
        if way != 0 {
            self.run.0 += de;
            if self.run.0 >= SUSTAINED_MM && self.flagged.is_none() {
                self.flagged = Some((way, layer, asked, truth));
            }
        }
    }

    pub fn verdict(&self) -> &'static str {
        match self.flagged {
            Some((1, ..)) => "floating",
            Some(_) => "digging",
            None if self.samples == 0 => "nothing laid yet",
            None => "ok",
        }
    }

    /// The warning, in words: None while all is well.
    pub fn warning(&self) -> Option<String> {
        let (way, layer, asked, truth) = self.flagged?;
        Some(if way > 0 {
            format!("Printing in the air: layer {layer} was laid {truth:.2} mm above the bed where the G-code asked for {asked:.2} mm ({:.2} mm too high)", truth - asked)
        } else if truth <= 0.0 {
            format!("Printing into the bed: on layer {layer} the nozzle was {:.2} mm into the bed where the G-code asked for {asked:.2} mm above it", -truth)
        } else {
            format!("Printing too low: layer {layer} was laid {truth:.2} mm above the bed where the G-code asked for {asked:.2} mm ({:.2} mm too low)", asked - truth)
        })
    }

    pub fn json(&self) -> Value {
        let mut f = self.first.clone();
        f.sort_by(|a, b| a.total_cmp(b));
        let r = |v: f64| (v * 1000.0).round() / 1000.0;
        json!({
            "file": self.file,
            "layers": self.layers,
            "first_layer": if f.is_empty() { Value::Null } else {
                json!({"gcode_z": self.first_z.map(r), "median": r(f[f.len() / 2]), "min": r(f[0]), "max": r(f[f.len() - 1])})
            },
            "worst": self.worst.map(|(d, l, a, t)| json!({"off_mm": r(d), "layer": l, "gcode_z": r(a), "true_height": r(t)})),
            "tolerance_mm": self.tolerance,
            "verdict": self.verdict(),
            "warning": self.warning(),
            "updated": crate::tools::unix_now(),
        })
    }
}

/// What the printer laid as the check saw it (status's "plastic_laid"): the current or last print's.
pub fn summary(m: &Machine) -> Value {
    std::fs::read(m.dir.join(FILE)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or(Value::Null)
}

/// The summary in one line, for the command line and the window.
pub fn line(v: &Value) -> Option<String> {
    if !v.is_object() {
        return None;
    }
    let first = &v["first_layer"];
    let first = if first.is_object() {
        format!(
            ", first layer {:.2} mm over the bed (G-code {:.2}; {:.2} to {:.2})",
            first["median"].as_f64().unwrap_or(0.0),
            first["gcode_z"].as_f64().unwrap_or(0.0),
            first["min"].as_f64().unwrap_or(0.0),
            first["max"].as_f64().unwrap_or(0.0)
        )
    } else {
        String::new()
    };
    let worst = v["worst"]["off_mm"].as_f64().map(|w| format!(", at most {w:+.2} mm from the G-code's height")).unwrap_or_default();
    Some(match v["warning"].as_str() {
        Some(w) => format!("{w}. {} layers{first}{worst}", v["layers"]),
        None => format!("Height check: {}; {} layers{first}{worst}", v["verdict"].as_str().unwrap_or("?"), v["layers"]),
    })
}

// ---- watching a run

/// The print's state: (printing, the file's path on the printer or its name, how far it has read).
fn print_state(m: &Machine) -> Option<(bool, String, u64)> {
    let net = m.meta["net_port"].as_u64().filter(|_| m.meta["settings"]["network"].as_str().unwrap_or("none") != "none");
    let o =
        net.and_then(|p| crate::moonraker::Moonraker::at(p as u16 + 3).objects(&["print_stats", "virtual_sdcard"]).ok()).or_else(|| {
            crate::adb::has(m)
                .then(|| {
                    crate::klippy_socket::call(
                        m,
                        "objects/query",
                        json!({"objects": {"print_stats": null, "virtual_sdcard": null}}),
                        Duration::from_secs(5),
                    )
                    .ok()
                    .flatten()
                    .map(|r| r["status"].clone())
                })
                .flatten()
        })?;
    let printing = o["print_stats"]["state"] == "printing" || o["virtual_sdcard"]["is_active"] == true;
    let path = o["virtual_sdcard"]["file_path"].as_str().or(o["print_stats"]["filename"].as_str()).unwrap_or("").to_string();
    Some((printing, path, o["virtual_sdcard"]["file_position"].as_u64().unwrap_or(0)))
}

/// The G-code file being printed, from the printer (adb), else through Moonraker.
fn fetch(m: &Machine, path: &str) -> Option<Vec<u8>> {
    if crate::adb::has(m) {
        if let Ok(c) = crate::adb::Connection::to(m) {
            let quoted = format!("'{}'", path.replace('\'', "'\\''"));
            // (a name alone - print_stats', where virtual_sdcard does not say its path: the stock KE's Klipper - in the
            // gcodes folder Klipper's virtual_sdcard reads)
            let cmd = if path.starts_with('/') {
                format!("cat {quoted}")
            } else {
                format!("for d in /usr/data/printer_data/gcodes /mnt/UDISK/printer_data/gcodes /home/*/printer_data/gcodes; do [ -f \"$d\"/{quoted} ] && exec cat \"$d\"/{quoted}; done; exit 1")
            };
            if let Ok((out, Some(0))) = c.run_status(&cmd) {
                return Some(out);
            }
        }
    }
    let net = m.meta["net_port"].as_u64()?;
    let name = path.rsplit_once("/gcodes/").map(|(_, n)| n).unwrap_or(path).trim_start_matches('/');
    crate::moonraker::Moonraker::at(net as u16 + 3).download(name).ok()
}

/// motion.log's lines since `offset`: (moment's height "h", then the axes' lines) -> samples of
/// filament laid with the height true at the time. `last` keeps the previous axes' line and height.
fn read_motion(path: &Path, offset: &mut u64, last: &mut (Option<[f64; 5]>, Option<f64>), out: &mut Vec<(f64, f64)>) {
    let Ok(mut f) = std::fs::File::open(path) else { return };
    let len = f.metadata().map(|x| x.len()).unwrap_or(0);
    if len < *offset {
        *offset = 0; // (a new run's record)
        *last = (None, None);
    }
    if f.seek(SeekFrom::Start(*offset)).is_err() {
        return;
    }
    let mut data = Vec::new();
    if f.take(32 << 20).read_to_end(&mut data).is_err() {
        return;
    }
    let end = data.iter().rposition(|b| *b == b'\n').map(|i| i + 1).unwrap_or(0);
    *offset += end as u64;
    for l in String::from_utf8_lossy(&data[..end]).lines() {
        let w: Vec<&str> = l.split_whitespace().collect();
        if w.first() == Some(&"h") {
            last.1 = w.get(2).and_then(|v| v.parse().ok());
            continue;
        }
        let v: Vec<f64> = w.iter().map_while(|x| x.parse().ok()).collect();
        if v.len() != 7 || w.len() != 7 {
            continue;
        }
        let p = [v[0], v[1], v[2], v[3], v[4]];
        if let (Some(q), Some(h)) = (last.0, last.1) {
            let (de, moved) = (p[4] - q[4], (p[1] - q[1]).abs() + (p[2] - q[2]).abs() > 1e-3);
            if p[0] >= q[0] && moved && de > 1e-5 {
                out.push((h, de));
            }
        }
        last.0 = Some(p);
    }
}

/// While the printer runs (a thread of its run): each print checked as it is laid, the verdict
/// kept in the printer's folder.
pub fn watch(m: &Machine) {
    let (id, dir, run) = (m.id.clone(), m.dir.clone(), m.run_dir());
    std::thread::spawn(move || {
        let motion = run.join("motion.log");
        let mut offset = std::fs::metadata(&motion).map(|x| x.len()).unwrap_or(0);
        let mut last = (None, None);
        let mut plan: Option<(String, Plan)> = None;
        let mut check: Option<Check> = None;
        let mut fresh = Vec::new();
        let mut last_pos: Option<u64> = None; // (where Klipper's reading was at the last look)
        let (began, mut was_running) = (std::time::Instant::now(), false);
        loop {
            let Ok(m) = Machine::open(&id) else { return };
            // (begun while the run starts: the printer counts as running a moment later; it ends with the run)
            if !m.running() || m.run_dir() != run {
                if was_running || began.elapsed() > Duration::from_secs(600) {
                    return;
                }
                std::thread::sleep(Duration::from_secs(2));
                continue;
            }
            was_running = true;
            let Some(tol) = tolerance(&m) else {
                std::thread::sleep(Duration::from_secs(5));
                continue;
            };
            let state = print_state(&m);
            fresh.clear();
            read_motion(&motion, &mut offset, &mut last, &mut fresh);
            match state {
                Some((true, path, pos)) if !path.is_empty() => {
                    if plan.as_ref().is_none_or(|p| p.0 != path) {
                        // a new print: its file read, the check begun anew
                        let Some(text) = fetch(&m, &path) else {
                            std::thread::sleep(Duration::from_secs(2));
                            continue;
                        };
                        plan = Some((path.clone(), Plan::parse(&text)));
                        let name = path.rsplit('/').next().unwrap_or(&path).to_string();
                        check = Some(Check::new(&name, tol));
                        fresh.clear();
                        last_pos = None;
                    }
                    if let (Some((_, p)), Some(c)) = (&plan, &mut check) {
                        for (truth, de) in &fresh {
                            if let Some((asked, layer)) = p.nearest(last_pos.unwrap_or(pos), pos, *truth) {
                                c.sample(*truth, asked, layer, *de);
                            }
                        }
                        last_pos = Some(pos);
                        let _ = std::fs::write(dir.join(FILE), serde_json::to_vec_pretty(&c.json()).unwrap_or_default());
                    }
                }
                _ => {
                    plan = None; // (the next print is checked from its start)
                }
            }
            std::thread::sleep(Duration::from_secs(if check.is_some() && plan.is_some() { 1 } else { 3 }));
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    const GCODE: &str = "; a test\nG28\nG90\nM83\nG1 Z0.2 F600\nG1 X10 Y10 E0.5 ; line\nG1 X20 E0.4\nG1 Z0.8\nG1 X30\nG1 Z0.2\n\
                         G1 X40 E0.4\nG1 Z0.4\nG1 X10 Y20 E0.6\nG91\nG1 Z5\nG90\n";

    #[test]
    fn the_g_code_s_height_is_the_last_extruding_move_s() {
        let p = Plan::parse(GCODE.as_bytes());
        let at = |needle: &str| GCODE.find(needle).unwrap() as u64 + needle.len() as u64 + 1;
        assert_eq!(p.at(0), None);
        assert_eq!(p.at(at("G1 X10 Y10 E0.5 ; line")), Some((0.2, 1)));
        // a Z-hop that does not extrude leaves the height as it was
        assert_eq!(p.at(at("G1 X30")), Some((0.2, 1)));
        assert_eq!(p.at(at("G1 X10 Y20 E0.6")), Some((0.4, 2)));
        // relative Z (the end's lift) extrudes nothing
        assert_eq!(p.at(GCODE.len() as u64), Some((0.4, 2)));
        // read ahead into layer 2 while layer 1's end is laid: layer 1's height is in the stretch
        assert_eq!(p.nearest(at("G1 X40 E0.4"), at("G1 X10 Y20 E0.6"), 0.21), Some((0.2, 1)));
        assert_eq!(p.nearest(at("G1 X40 E0.4"), at("G1 X10 Y20 E0.6"), 25.0), Some((0.4, 2)));
        // absolute E
        let q = Plan::parse(b"M82\nG92 E0\nG1 Z0.3\nG1 X1 Y1 E1\nG1 X2 E0.5\nG1 Z0.6\nG1 X3 E2\n");
        assert_eq!(q.steps.iter().map(|s| (s.1, s.2)).collect::<Vec<_>>(), vec![(0.3, 1), (0.6, 2)]);
    }

    #[test]
    fn only_a_sustained_difference_counts_either_way() {
        let mut c = Check::new("x.gcode", 0.5);
        for _ in 0..100 {
            c.sample(0.25, 0.2, 1, 0.05); // within: a mesh, an offset, babystepping
        }
        c.sample(25.2, 0.2, 1, 1.0); // one moment beyond: not yet
        c.sample(0.2, 0.2, 1, 0.05);
        assert_eq!(c.verdict(), "ok");
        for _ in 0..30 {
            c.sample(25.4, 0.4, 2, 0.1);
        }
        assert_eq!(c.verdict(), "floating");
        assert!(c.warning().unwrap().contains("layer 2 was laid 25.40 mm above the bed where the G-code asked for 0.40 mm"));
        let j = c.json();
        assert_eq!((j["layers"].clone(), j["first_layer"]["median"].clone()), (json!(2), json!(0.25)));
        let mut d = Check::new("x.gcode", 0.5);
        for _ in 0..30 {
            d.sample(-0.3, 0.2, 1, 0.1); // SET_GCODE_OFFSET Z=-0.5 on the first layer: into the bed
        }
        assert_eq!(d.verdict(), "digging");
        assert!(d.warning().unwrap().starts_with("Printing into the bed"));
        assert!(line(&d.json()).unwrap().contains("first layer -0.30 mm over the bed"));
        assert_eq!(check_setting(&json!("off")), Ok(None));
        assert_eq!(check_setting(&json!("0.8")), Ok(Some(0.8)));
        assert!(check_setting(&json!("abc")).is_err());
    }

    #[test]
    fn the_height_is_the_carried_nozzle_s_and_none_without_one() {
        // a Creator 5's record: the axes say the carriage (2.812), the "h" lines its carried nozzle (0.274);
        // with no head carried there is no nozzle ("h <ms> -") and nothing counts
        let dir = std::env::temp_dir().join(format!("scribbler-height-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("motion.log");
        std::fs::write(
            &p,
            "head 0 0 -1 0.000 0.000 -2.538\nh 0 0.274\n0 10.000 10.000 2.812 0.000 220.0 60.0\nh 4 0.274\n\
             4 20.000 10.000 2.812 0.400 220.0 60.0\nhead 6 -1 0 0.000 0.000 0.000\nh 8 -\n8 30.000 10.000 2.812 0.800 220.0 60.0\n",
        )
        .unwrap();
        let (mut offset, mut last, mut out) = (0, (None, None), Vec::new());
        read_motion(&p, &mut offset, &mut last, &mut out);
        assert_eq!(out.len(), 1, "{out:?}");
        assert!((out[0].0 - 0.274).abs() < 1e-9 && (out[0].1 - 0.4).abs() < 1e-9, "{out:?}");
        assert_eq!(last.1, None);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
