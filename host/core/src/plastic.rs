//! The printed plastic, phase 1: the head's true path (`scribbler plastic ID start | stop | status |
//! export FILE | ringing | wall FILE.png`). A simulation of the plastic from the emulated motion:
//! as accurate as the printer's resonance profile (the default profiles are guesses). It only
//! looks: nothing of the printer changes, and it is off unless asked: by hand, or with the setting
//! `plastic` on (the Tweaks tab's "Simulated plastic"), when every print is recorded by itself (the
//! runner's follow thread: `Auto`), keeping the last `plastic_keep` recordings (5; 0: all).
//!
//! The stream. The emulator of the chip that steps X (qemu/hw/arm/plastic_rec.c.inc, its machine's
//! "plastic" property) writes a 512-byte header and then a 32-byte record each millisecond of the
//! printer's time while anything moves: the stepped place (where the motors' steps put the head),
//! the resonance model's deviation of the head from it (the vibration recorder's model) and the
//! extruder's count at the same instant (from E's step history, even when another chip steps E).
//!
//! The model (`Builder`), fed the records in order:
//! 1. join: a strand is a run of records that lay plastic (E goes forward while X/Y move); each
//!    record's commanded direction t (from the stepped path), its left normal n, and the deviation
//!    split into e_n = d.n (what changes the wall) and e_t = d.t;
//! 2. layers: a new layer where the next strand starts more than LAYER_STEP_MM above the last one
//!    ended (a lift that does not come back); its height from the layer below;
//! 3. width of each strand from its filament over its length (as the 3D view's strands);
//! 4. outer walls: when a layer is complete, its strands are drawn into an occupancy grid
//!    (CELL_MM) and a record lies on an outer wall where the grid is empty on one side of it at
//!    w/2 + PROBE_MM: that side is outward. Only outer walls are seen, so only they get the detail;
//! 5. detail tiers (streaming Douglas-Peucker, per strand): tier 0 keeps the vertices the
//!    commanded path needs (EPS_MM[0], today's straight strands); on outer walls tier 1 and 2 keep
//!    those the true path needs at EPS_MM[1] and EPS_MM[2]. Each vertex carries the tier it first
//!    appears in, so one list serves every tier.
//!
//! The result, `plastic.bin` beside the stream (written by the printer's own `scribbler run` while it
//! records, `follow`; else by `export`): a 64-byte header and a 28-byte `Vertex` each, layer by
//! layer as they are completed. The window reads it (`Reader`, the FFI's nvm_plastic_*).
//!
//! Exports (`export`): PLY with a `deviation_um` per vertex (CloudCompare shows it as a scalar
//! field) and colours, STL (plain), 3MF with per-vertex colours (Materials extension colorgroup).
//! The deviation is against the steps: the outward normal deviation e_n the model added (outer
//! walls; 0 elsewhere). Each bead is a closed tube (a stadium of 8 points), the union overlaps:
//! fine for viewing, measuring and comparing, not watertight.

use crate::machine::Machine;
use crate::qmp::ask;
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::io::{BufWriter, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;

pub const MAGIC: &[u8; 8] = b"SCRBPLS1";
pub const HEADER_LEN: usize = 512;
pub const REC_LEN: usize = 32;
pub const BIN_MAGIC: &[u8; 8] = b"SCRBPLB1";
pub const BIN_HEADER_LEN: usize = 64;
pub const VERTEX_LEN: usize = 28;

/// The detail tiers' tolerances, mm: 0 the commanded path (on the stepped place), 1 and 2 the true path (outer walls).
pub const EPS_MM: [f64; 3] = [0.03, 0.010, 0.002];
/// A strand ends where the head has gone this far without a step of E forward (a travel: printing, it goes at most
/// about 0.13 mm a microstep of filament), mm, or stood this long, ms; or where E went back this far (a retraction,
/// beyond pressure advance's), mm of filament. What follows its last step forward is cut off.
pub const TRAVEL_MM: f64 = 0.5;
pub const STALL_MS: u32 = 1000;
pub const RETRACT_MM: f64 = 0.3;
/// A new layer: the next strand starts this much above where the last one ended, mm.
pub const LAYER_STEP_MM: f64 = 0.05;
/// The occupancy grid's cell, and how far beside a bead's edge a wall looks for plastic, mm.
pub const CELL_MM: f64 = 0.1;
pub const PROBE_MM: f64 = 0.25;
/// 1.75 mm filament's cross-section, mm^2.
pub const FILAMENT_AREA: f64 = std::f64::consts::PI * 0.875 * 0.875;

// record flags (the emulator's PL_...)
pub const PL_E_HIST: u8 = 1;
pub const PL_XY_HIST: u8 = 2;
pub const PL_E_LATE: u8 = 4;
pub const PL_E_COUNT: u8 = 8;
pub const PL_RESUMED: u8 = 16;

// vertex flags
pub const V_START: u8 = 1;
pub const V_LAYER: u8 = 2;
pub const V_OUTER: u8 = 4;
pub const V_OUT_RIGHT: u8 = 8;
pub const V_BOTH: u8 = 16;

// ---- the stream

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Mode {
    pub hz: f32,
    pub damping: f32,
    pub drive: [f32; 2],
}

#[derive(Clone, Debug, Default)]
pub struct Header {
    pub version: u32,
    pub corexy: bool,
    pub e_spm: f64,
    pub t0: i64,
    /// the models that give X's and Y's deviation
    pub modes: [Vec<Mode>; 2],
}

impl Header {
    pub fn parse(b: &[u8]) -> Result<Header> {
        if b.len() < HEADER_LEN || &b[..8] != MAGIC {
            bail!("not a plastic recording (no {} header)", String::from_utf8_lossy(MAGIC));
        }
        if u32le(b, 8) != 0x0102_0304 {
            bail!("a plastic recording made on a computer of the other byte order");
        }
        let (version, rec) = (u32le(b, 12), u32le(b, 16) as usize);
        if rec != REC_LEN {
            bail!("a plastic recording with {rec}-byte records (version {version}): this scribbler reads {REC_LEN}");
        }
        let mut h = Header {
            version,
            corexy: u32le(b, 20) != 0,
            e_spm: f64::from_le_bytes(b[24..32].try_into()?),
            t0: i64::from_le_bytes(b[32..40].try_into()?),
            modes: [Vec::new(), Vec::new()],
        };
        for (j, modes) in h.modes.iter_mut().enumerate() {
            let n = (u32le(b, 40 + 4 * j) as usize).min(8);
            for i in 0..n {
                let o = 48 + (j * 8 + i) * 16;
                modes.push(Mode { hz: f32le(b, o), damping: f32le(b, o + 4), drive: [f32le(b, o + 8), f32le(b, o + 12)] });
            }
        }
        Ok(h)
    }

    /// The main "steps" mode of an axis (0 X, 1 Y): the one it drives most.
    pub fn main_mode(&self, axis: usize) -> Option<Mode> {
        self.modes[axis].iter().copied().max_by(|a, b| a.drive[axis].abs().total_cmp(&b.drive[axis].abs()))
    }

    pub fn bytes(&self) -> Vec<u8> {
        let mut b = vec![0u8; HEADER_LEN];
        b[..8].copy_from_slice(MAGIC);
        b[8..12].copy_from_slice(&0x0102_0304u32.to_le_bytes());
        b[12..16].copy_from_slice(&self.version.to_le_bytes());
        b[16..20].copy_from_slice(&(REC_LEN as u32).to_le_bytes());
        b[20..24].copy_from_slice(&(self.corexy as u32).to_le_bytes());
        b[24..32].copy_from_slice(&self.e_spm.to_le_bytes());
        b[32..40].copy_from_slice(&self.t0.to_le_bytes());
        for (j, modes) in self.modes.iter().enumerate() {
            b[40 + 4 * j..44 + 4 * j].copy_from_slice(&(modes.len().min(8) as u32).to_le_bytes());
            for (i, m) in modes.iter().take(8).enumerate() {
                let o = 48 + (j * 8 + i) * 16;
                for (k, v) in [m.hz, m.damping, m.drive[0], m.drive[1]].iter().enumerate() {
                    b[o + 4 * k..o + 4 * k + 4].copy_from_slice(&v.to_le_bytes());
                }
            }
        }
        b
    }
}

fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

fn f32le(b: &[u8], o: usize) -> f32 {
    f32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

/// One millisecond of the stream.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Rec {
    pub ms: u32,
    /// the stepped place, mm
    pub u: [f32; 3],
    /// the model's deviation of the head from it, mm
    pub d: [f32; 2],
    /// the extruder's count, microsteps
    pub e: i32,
    /// the hot end, C
    pub hotend: f32,
    pub fan: u8,
    pub flags: u8,
}

impl Rec {
    pub fn parse(b: &[u8]) -> Rec {
        Rec {
            ms: u32le(b, 0),
            u: [f32le(b, 4), f32le(b, 8), f32le(b, 12)],
            d: [f32le(b, 16), f32le(b, 20)],
            e: u32le(b, 24) as i32,
            hotend: i16::from_le_bytes([b[28], b[29]]) as f32 / 10.0,
            fan: b[30],
            flags: b[31],
        }
    }

    pub fn bytes(&self) -> [u8; REC_LEN] {
        let mut b = [0u8; REC_LEN];
        b[0..4].copy_from_slice(&self.ms.to_le_bytes());
        for (k, v) in [self.u[0], self.u[1], self.u[2], self.d[0], self.d[1]].iter().enumerate() {
            b[4 + 4 * k..8 + 4 * k].copy_from_slice(&v.to_le_bytes());
        }
        b[24..28].copy_from_slice(&self.e.to_le_bytes());
        b[28..30].copy_from_slice(&((self.hotend * 10.0).round() as i16).to_le_bytes());
        b[30] = self.fan;
        b[31] = self.flags;
        b
    }
}

/// A whole recording: its header and records (a record cut off at the end, while it is written: left out).
pub fn read_raw(path: &Path) -> Result<(Header, Vec<Rec>)> {
    let b = std::fs::read(path).with_context(|| format!("{}", path.display()))?;
    let h = Header::parse(&b).with_context(|| format!("{}", path.display()))?;
    Ok((h, b[HEADER_LEN..].chunks_exact(REC_LEN).map(Rec::parse).collect()))
}

// ---- the model

/// A vertex of the printed plastic (plastic.bin).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vertex {
    pub ms: u32,
    /// the stepped place, mm (the commanded path; the true one: `true_xy`)
    pub x: f32,
    pub y: f32,
    /// the layer's top, mm
    pub z: f32,
    /// the deviation along the left normal and along the path, um
    pub en_um: f32,
    pub et_um: f32,
    /// the left normal's angle, radians
    pub nang: f32,
    /// the bead's width and height, mm
    pub w: f32,
    pub h: f32,
    /// the detail tier it first appears in (0, 1, 2)
    pub level: u8,
    pub flags: u8,
}

impl Vertex {
    pub fn normal(&self) -> [f64; 2] {
        [(self.nang as f64).cos(), (self.nang as f64).sin()]
    }

    /// Where the head truly was: the stepped place plus the deviation, `exaggerate` times (1: as it is).
    pub fn true_xy(&self, exaggerate: f64) -> [f64; 2] {
        let [nx, ny] = self.normal();
        let (en, et) = (self.en_um as f64 * 1e-3 * exaggerate, self.et_um as f64 * 1e-3 * exaggerate);
        // (t is n turned right: n = t turned left)
        [self.x as f64 + en * nx + et * ny, self.y as f64 + en * ny - et * nx]
    }

    /// The deviation outward (into the air beside an outer wall), um; 0 off the outer walls.
    pub fn outward_um(&self) -> f32 {
        if self.flags & V_OUTER == 0 {
            0.0
        } else if self.flags & V_OUT_RIGHT != 0 {
            -self.en_um
        } else {
            self.en_um
        }
    }

    pub fn bytes(&self) -> [u8; VERTEX_LEN] {
        let mut b = [0u8; VERTEX_LEN];
        b[0..4].copy_from_slice(&self.ms.to_le_bytes());
        b[4..8].copy_from_slice(&self.x.to_le_bytes());
        b[8..12].copy_from_slice(&self.y.to_le_bytes());
        b[12..16].copy_from_slice(&self.z.to_le_bytes());
        let q = |v: f32, s: f32| ((v * s).round().clamp(-32767.0, 32767.0) as i16).to_le_bytes();
        b[16..18].copy_from_slice(&q(self.en_um, 10.0));
        b[18..20].copy_from_slice(&q(self.et_um, 10.0));
        b[20..22].copy_from_slice(&q(self.nang, 10000.0));
        b[22..24].copy_from_slice(&((self.w * 1000.0).round().clamp(0.0, 65535.0) as u16).to_le_bytes());
        b[24..26].copy_from_slice(&((self.h * 1000.0).round().clamp(0.0, 65535.0) as u16).to_le_bytes());
        b[26] = self.level;
        b[27] = self.flags;
        b
    }

    pub fn parse(b: &[u8]) -> Vertex {
        let i = |o: usize| i16::from_le_bytes([b[o], b[o + 1]]) as f32;
        let u = |o: usize| u16::from_le_bytes([b[o], b[o + 1]]) as f32;
        Vertex {
            ms: u32le(b, 0),
            x: f32le(b, 4),
            y: f32le(b, 8),
            z: f32le(b, 12),
            en_um: i(16) / 10.0,
            et_um: i(18) / 10.0,
            nang: i(20) / 10000.0,
            w: u(22) / 1000.0,
            h: u(24) / 1000.0,
            level: b[26],
            flags: b[27],
        }
    }
}

/// A record turned into a point of a strand.
#[derive(Clone, Copy, Debug)]
struct Pt {
    ms: u32,
    u: [f64; 3],
    d: [f64; 2],
    e: f64,
}

/// A run of records that lays plastic.
#[derive(Clone, Debug, Default)]
struct Strand {
    pts: Vec<Pt>,
}

impl Strand {
    fn len(&self) -> f64 {
        self.pts.windows(2).map(|w| dist2(&w[0].u, &w[1].u)).sum()
    }

    fn filament(&self) -> f64 {
        match (self.pts.first(), self.pts.last()) {
            (Some(a), Some(b)) => (b.e - a.e).max(0.0),
            _ => 0.0,
        }
    }

    fn z(&self) -> f64 {
        let mut z: Vec<f64> = self.pts.iter().map(|p| p.u[2]).collect();
        z.sort_by(f64::total_cmp);
        z.get(z.len() / 2).copied().unwrap_or(0.0)
    }
}

fn dist2(a: &[f64; 3], b: &[f64; 3]) -> f64 {
    ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2)).sqrt()
}

/// A completed layer of the model.
#[derive(Clone, Debug, Default)]
pub struct Layer {
    pub z: f32,
    pub h: f32,
    /// its vertices, strand after strand (V_START at each strand's first), every tier's
    pub verts: Vec<Vertex>,
}

/// Counts for the summary.
#[derive(Clone, Copy, Debug, Default)]
pub struct Counts {
    pub records: u64,
    pub e_hist: u64,
    pub e_late: u64,
    pub e_count: u64,
    pub strands: u64,
    pub layers: u64,
    pub verts: [u64; 3],
}

/// The model, fed records in order (`feed`), giving layers as they are completed.
#[derive(Debug, Default)]
pub struct Builder {
    e_spm: f64,
    prev: Option<Rec>,
    cur: Strand,
    /// the strand's last point where E stepped forward, and the furthest E went in it
    cur_e: usize,
    cur_emax: i32,
    layer: Vec<Strand>,
    /// the layer's first strand's start height, the height the last strand ended at, the layer below's
    layer_z: Option<f64>,
    last_end_z: f64,
    below_z: f64,
    last_h: f64,
    first_layer: bool,
    pub counts: Counts,
}

impl Builder {
    pub fn new(h: &Header) -> Builder {
        Builder { e_spm: if h.e_spm > 0.0 { h.e_spm } else { 1.0 }, first_layer: true, ..Default::default() }
    }

    /// One record; a layer completed by it.
    pub fn feed(&mut self, r: &Rec) -> Option<Layer> {
        let c = &mut self.counts;
        c.records += 1;
        c.e_hist += (r.flags & PL_E_HIST != 0) as u64;
        c.e_late += (r.flags & PL_E_LATE != 0) as u64;
        c.e_count += (r.flags & PL_E_COUNT != 0) as u64;
        let pt = Pt {
            ms: r.ms,
            u: [r.u[0] as f64, r.u[1] as f64, r.u[2] as f64],
            d: [r.d[0] as f64, r.d[1] as f64],
            e: r.e as f64 / self.e_spm,
        };
        let mut done = None;
        let Some(p) = self.prev else {
            self.prev = Some(*r);
            return None;
        };
        let gap = r.ms.wrapping_sub(p.ms) != 1 || r.flags & PL_RESUMED != 0;
        let moved = ((r.u[0] - p.u[0]) as f64).hypot((r.u[1] - p.u[1]) as f64) > 1e-4;
        let de = r.e - p.e;
        if self.cur.pts.is_empty() {
            if !gap && moved && de > 0 {
                let start = Pt {
                    ms: p.ms,
                    u: [p.u[0] as f64, p.u[1] as f64, p.u[2] as f64],
                    d: [p.d[0] as f64, p.d[1] as f64],
                    e: p.e as f64 / self.e_spm,
                };
                done = self.strand_starts(start.u[2]);
                self.cur.pts.push(start);
                self.cur.pts.push(pt);
                self.cur_e = 1;
                self.cur_emax = r.e;
            }
        } else if gap {
            self.end_strand();
        } else {
            // (slow corners step E less often than each millisecond; pressure advance steps it back a little there)
            self.cur.pts.push(pt);
            if de > 0 {
                self.cur_e = self.cur.pts.len() - 1;
                self.cur_emax = self.cur_emax.max(r.e);
            }
            let last = self.cur.pts[self.cur_e];
            let travel = dist2(&last.u, &pt.u) > TRAVEL_MM || r.ms.wrapping_sub(last.ms) > STALL_MS;
            if travel || (self.cur_emax - r.e) as f64 > RETRACT_MM * self.e_spm {
                self.end_strand();
            }
        }
        self.prev = Some(*r);
        done
    }

    /// A strand starts at height z: the layer it is in completed, if it starts a new one.
    fn strand_starts(&mut self, z: f64) -> Option<Layer> {
        match self.layer_z {
            Some(_) if z > self.last_end_z + LAYER_STEP_MM => {
                let done = self.close_layer();
                self.layer_z = Some(z);
                done
            }
            Some(_) => None,
            None => {
                self.layer_z = Some(z);
                None
            }
        }
    }

    fn end_strand(&mut self) {
        // (up to its last step of E: what follows is a travel)
        self.cur.pts.truncate(self.cur_e + 1);
        if self.cur.pts.len() >= 2 {
            self.last_end_z = self.cur.pts.last().map(|p| p.u[2]).unwrap_or(0.0);
            self.counts.strands += 1;
            self.layer.push(std::mem::take(&mut self.cur));
        }
        self.cur.pts.clear();
    }

    /// Everything fed so far: the last layer too.
    pub fn finish(&mut self) -> Option<Layer> {
        self.end_strand();
        self.close_layer()
    }

    fn close_layer(&mut self) -> Option<Layer> {
        let strands = std::mem::take(&mut self.layer);
        if strands.is_empty() {
            return None;
        }
        let mut zs: Vec<f64> = strands.iter().map(Strand::z).collect();
        zs.sort_by(f64::total_cmp);
        let z = zs[zs.len() / 2];
        let h = if self.first_layer {
            z
        } else if z - self.below_z < LAYER_STEP_MM {
            self.last_h // (the layer below's rest, after a pause that completed it: `finish`)
        } else {
            z - self.below_z
        }
        .clamp(0.04, 1.2);
        if self.first_layer || z - self.below_z >= LAYER_STEP_MM {
            self.below_z = z;
        }
        self.first_layer = false;
        self.last_h = h;
        self.counts.layers += 1;
        let layer = build_layer(&strands, z, h, &mut self.counts);
        Some(layer)
    }
}

/// Each point's commanded direction (unit, from the stepped path k points either side).
fn directions(pts: &[Pt]) -> Vec<[f64; 2]> {
    let n = pts.len();
    let mut out = Vec::with_capacity(n);
    let mut last = [1.0, 0.0];
    for i in 0..n {
        let mut dir = None;
        for k in [2usize, 4, 8] {
            let (a, b) = (i.saturating_sub(k), (i + k).min(n - 1));
            let (dx, dy) = (pts[b].u[0] - pts[a].u[0], pts[b].u[1] - pts[a].u[1]);
            let l = dx.hypot(dy);
            if l > 0.02 {
                dir = Some([dx / l, dy / l]);
                break;
            }
        }
        last = dir.unwrap_or(last);
        out.push(last);
    }
    out
}

/// The occupancy grid of a layer's plastic.
struct Grid {
    x0: f64,
    y0: f64,
    nx: usize,
    ny: usize,
    bits: Vec<bool>,
}

impl Grid {
    fn of(strands: &[Strand], widths: &[f64]) -> Grid {
        let (mut x0, mut y0, mut x1, mut y1) = (f64::MAX, f64::MAX, f64::MIN, f64::MIN);
        for p in strands.iter().flat_map(|s| &s.pts) {
            x0 = x0.min(p.u[0]);
            y0 = y0.min(p.u[1]);
            x1 = x1.max(p.u[0]);
            y1 = y1.max(p.u[1]);
        }
        let m = 3.0;
        let (x0, y0) = (x0 - m, y0 - m);
        let nx = (((x1 + m - x0) / CELL_MM).ceil() as usize).clamp(1, 20000);
        let ny = (((y1 + m - y0) / CELL_MM).ceil() as usize).clamp(1, 20000);
        let mut g = Grid { x0, y0, nx, ny, bits: vec![false; nx * ny] };
        for (s, &w) in strands.iter().zip(widths) {
            let r = w / 2.0;
            for seg in s.pts.windows(2) {
                let (a, b) = (seg[0].u, seg[1].u);
                let l = dist2(&a, &b);
                let steps = (l / (CELL_MM / 2.0)).ceil().max(1.0) as usize;
                for k in 0..=steps {
                    let f = k as f64 / steps as f64;
                    g.disk(a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, r);
                }
            }
        }
        g
    }

    fn disk(&mut self, x: f64, y: f64, r: f64) {
        let (cx, cy) = ((x - self.x0) / CELL_MM, (y - self.y0) / CELL_MM);
        let rc = r / CELL_MM;
        let (i0, i1) = ((cx - rc).floor().max(0.0) as usize, ((cx + rc).ceil() as usize).min(self.nx - 1));
        let (j0, j1) = ((cy - rc).floor().max(0.0) as usize, ((cy + rc).ceil() as usize).min(self.ny - 1));
        for j in j0..=j1 {
            for i in i0..=i1 {
                if (i as f64 + 0.5 - cx).powi(2) + (j as f64 + 0.5 - cy).powi(2) <= rc * rc {
                    self.bits[j * self.nx + i] = true;
                }
            }
        }
    }

    fn at(&self, x: f64, y: f64) -> bool {
        let (i, j) = ((x - self.x0) / CELL_MM, (y - self.y0) / CELL_MM);
        if i < 0.0 || j < 0.0 || i >= self.nx as f64 || j >= self.ny as f64 {
            return false;
        }
        self.bits[j as usize * self.nx + i as usize]
    }
}

/// The importance of each point of a polyline (Douglas-Peucker): how far it lies from the chord of
/// the stretch it splits, never more than the stretch's own; the ends infinite.
fn importance(pts: &[[f64; 2]], floor: f64) -> Vec<f64> {
    let n = pts.len();
    let mut imp = vec![0.0; n];
    if n == 0 {
        return imp;
    }
    imp[0] = f64::INFINITY;
    imp[n - 1] = f64::INFINITY;
    let mut stack = vec![(0usize, n - 1, f64::INFINITY)];
    while let Some((a, b, cap)) = stack.pop() {
        if b <= a + 1 {
            continue;
        }
        let (mut best, mut at) = (-1.0, a);
        for (i, p) in pts.iter().enumerate().take(b).skip(a + 1) {
            let d = seg_dist(p, &pts[a], &pts[b]);
            if d > best {
                best = d;
                at = i;
            }
        }
        if best < floor {
            continue;
        }
        let v = best.min(cap);
        imp[at] = v;
        stack.push((a, at, v));
        stack.push((at, b, v));
    }
    imp
}

fn seg_dist(p: &[f64; 2], a: &[f64; 2], b: &[f64; 2]) -> f64 {
    let (dx, dy) = (b[0] - a[0], b[1] - a[1]);
    let l2 = dx * dx + dy * dy;
    let t = if l2 > 0.0 { (((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2).clamp(0.0, 1.0) } else { 0.0 };
    (p[0] - a[0] - t * dx).hypot(p[1] - a[1] - t * dy)
}

/// A completed layer's strands into vertices: width, outer walls, tiers.
fn build_layer(strands: &[Strand], z: f64, h: f64, counts: &mut Counts) -> Layer {
    let widths: Vec<f64> = strands
        .iter()
        .map(|s| {
            let l = s.len();
            if l > 0.0 {
                (s.filament() * FILAMENT_AREA / (l * h)).clamp(0.15, 1.6)
            } else {
                0.4
            }
        })
        .collect();
    let grid = Grid::of(strands, &widths);
    let mut verts = Vec::new();
    for (s, &w) in strands.iter().zip(&widths) {
        let dirs = directions(&s.pts);
        let n = s.pts.len();
        // outward sides: 1 left, -1 right, 2 both, 0 inside
        let side: Vec<i8> = s
            .pts
            .iter()
            .zip(&dirs)
            .map(|(p, t)| {
                let nrm = [-t[1], t[0]];
                let open = |sgn: f64| {
                    [w / 2.0 + PROBE_MM, w / 2.0 + 2.0 * PROBE_MM]
                        .iter()
                        .all(|r| !grid.at(p.u[0] + sgn * nrm[0] * r, p.u[1] + sgn * nrm[1] * r))
                };
                match (open(1.0), open(-1.0)) {
                    (true, true) => 2,
                    (true, false) => 1,
                    (false, true) => -1,
                    _ => 0,
                }
            })
            .collect();
        // (a few points between outer-wall ones, or at a strand's end beside them, are outer too: a corner's probe
        // runs along a wall)
        let mut side = side;
        let mut k = 0;
        while k < n {
            if side[k] != 0 {
                k += 1;
                continue;
            }
            let j = (k..n).find(|&i| side[i] != 0).unwrap_or(n);
            let (a, b) = (k.checked_sub(1).map(|i| side[i]), side.get(j).copied());
            if j - k <= 4 && (a.is_some() || b.is_some()) {
                let fill = a.or(b).unwrap_or(0);
                side[k..j].iter_mut().for_each(|x| *x = fill);
            }
            k = j;
        }
        // tier 0: the commanded path
        let cmd: Vec<[f64; 2]> = s.pts.iter().map(|p| [p.u[0], p.u[1]]).collect();
        let imp0 = importance(&cmd, EPS_MM[0]);
        let mut level: Vec<u8> = imp0.iter().map(|&v| if v >= EPS_MM[0] { 0 } else { 255 }).collect();
        // tiers 1 and 2: the true path, on each run of outer-wall points
        let mut i = 0;
        while i < n {
            if side[i] == 0 {
                i += 1;
                continue;
            }
            let j = (i..n).find(|&k| side[k] == 0).unwrap_or(n);
            let tru: Vec<[f64; 2]> = s.pts[i..j].iter().map(|p| [p.u[0] + p.d[0], p.u[1] + p.d[1]]).collect();
            let imp = importance(&tru, EPS_MM[2]);
            for (k, &v) in imp.iter().enumerate() {
                let t = if v >= EPS_MM[1] {
                    1
                } else if v >= EPS_MM[2] {
                    2
                } else {
                    255
                };
                level[i + k] = level[i + k].min(t);
            }
            i = j;
        }
        let mut first = true;
        for k in 0..n {
            if level[k] == 255 {
                continue;
            }
            let p = &s.pts[k];
            let t = dirs[k];
            let nrm = [-t[1], t[0]];
            let (en, et) = (p.d[0] * nrm[0] + p.d[1] * nrm[1], p.d[0] * t[0] + p.d[1] * t[1]);
            let mut flags = 0;
            if first {
                flags |= V_START;
                if verts.is_empty() {
                    flags |= V_LAYER;
                }
            }
            match side[k] {
                1 => flags |= V_OUTER,
                -1 => flags |= V_OUTER | V_OUT_RIGHT,
                2 => flags |= V_OUTER | V_BOTH,
                _ => {}
            }
            first = false;
            counts.verts[level[k] as usize] += 1;
            verts.push(Vertex {
                ms: p.ms,
                x: p.u[0] as f32,
                y: p.u[1] as f32,
                z: z as f32,
                en_um: (en * 1000.0) as f32,
                et_um: (et * 1000.0) as f32,
                nang: nrm[1].atan2(nrm[0]) as f32,
                w: w as f32,
                h: h as f32,
                level: level[k],
                flags,
            });
        }
    }
    Layer { z: z as f32, h: h as f32, verts }
}

/// The whole model of a recording.
pub fn model(path: &Path) -> Result<(Header, Vec<Layer>, Counts)> {
    let (h, recs) = read_raw(path)?;
    let mut b = Builder::new(&h);
    let mut layers = Vec::new();
    for r in &recs {
        layers.extend(b.feed(r));
    }
    layers.extend(b.finish());
    Ok((h, layers, b.counts))
}

// ---- plastic.bin

pub fn bin_header(h: &Header) -> [u8; BIN_HEADER_LEN] {
    let mut b = [0u8; BIN_HEADER_LEN];
    b[..8].copy_from_slice(BIN_MAGIC);
    b[8..12].copy_from_slice(&1u32.to_le_bytes());
    b[12..16].copy_from_slice(&(VERTEX_LEN as u32).to_le_bytes());
    for (k, e) in EPS_MM.iter().enumerate() {
        b[16 + 4 * k..20 + 4 * k].copy_from_slice(&(*e as f32).to_le_bytes());
    }
    for axis in 0..2 {
        let hz = h.main_mode(axis).map(|m| m.hz).unwrap_or(0.0);
        b[28 + 4 * axis..32 + 4 * axis].copy_from_slice(&hz.to_le_bytes());
    }
    b
}

/// plastic.bin beside a recording.
pub fn bin_path(raw: &Path) -> PathBuf {
    raw.with_extension("bin")
}

/// Brings plastic.bin up to date with its recording, from where `state` left off (`follow`). -> layers written.
pub struct Follower {
    raw: PathBuf,
    offset: u64,
    builder: Option<Builder>,
    out: Option<std::fs::File>,
    tail: Vec<u8>,
}

impl Follower {
    pub fn new(raw: &Path) -> Follower {
        Follower { raw: raw.to_path_buf(), offset: 0, builder: None, out: None, tail: Vec::new() }
    }

    /// New records into the model; completed layers appended to plastic.bin. `finish`: the last layer too.
    pub fn step(&mut self, finish: bool) -> Result<usize> {
        let mut f = std::fs::File::open(&self.raw)?;
        let len = f.metadata()?.len();
        if len < self.offset {
            // (started again: from the beginning)
            *self = Follower::new(&self.raw);
        }
        if self.builder.is_none() {
            if len < HEADER_LEN as u64 {
                return Ok(0);
            }
            let mut hb = vec![0u8; HEADER_LEN];
            f.read_exact(&mut hb)?;
            let h = Header::parse(&hb)?;
            let mut out = std::fs::File::create(bin_path(&self.raw))?;
            out.write_all(&bin_header(&h))?;
            self.out = Some(out);
            self.builder = Some(Builder::new(&h));
            self.offset = HEADER_LEN as u64;
        }
        f.seek(SeekFrom::Start(self.offset))?;
        let mut buf = Vec::new();
        f.take(len - self.offset).read_to_end(&mut buf)?;
        self.offset += buf.len() as u64;
        self.tail.extend_from_slice(&buf);
        let whole = self.tail.len() / REC_LEN * REC_LEN;
        let (b, out) = (self.builder.as_mut().unwrap(), self.out.as_mut().unwrap());
        let mut n = 0;
        let mut data = Vec::new();
        for c in self.tail[..whole].chunks_exact(REC_LEN) {
            if let Some(l) = b.feed(&Rec::parse(c)) {
                data.extend(l.verts.iter().flat_map(Vertex::bytes));
                n += 1;
            }
        }
        self.tail.drain(..whole);
        if finish {
            if let Some(l) = b.finish() {
                data.extend(l.verts.iter().flat_map(Vertex::bytes));
                n += 1;
            }
        }
        out.write_all(&data)?;
        Ok(n)
    }
}

/// In the printer's own `scribbler run`: while a recording grows, plastic.bin beside it follows
/// (each second, one look at the folder's "last"; nothing else while nothing records).
pub fn follow(id: String) {
    std::thread::spawn(move || {
        let Ok(mut m) = Machine::open(&id) else { return };
        let last = folder(&m).join("last");
        // (the recording, the follower, its length last seen, seconds it has not grown; the layer under way is written
        // once it has stood IDLE_S: the end of a print, or a pause)
        const IDLE_S: u32 = 3;
        let mut f: Option<(PathBuf, Follower, u64, u32)> = None;
        let mut auto = Auto::default();
        let mut tick: u64 = 0;
        loop {
            std::thread::sleep(Duration::from_secs(1));
            tick += 1;
            // (the setting, as the window or `scribbler set` changed it; the printer, every 3 s while it is on)
            if tick.is_multiple_of(2) {
                if let Ok(fresh) = Machine::open(&id) {
                    m = fresh;
                }
            }
            if auto.recording.is_some() || (switched_on(&m) && tick.is_multiple_of(3)) {
                auto.step(&m, tick.is_multiple_of(3), &mut |l| eprintln!("{l}"));
            }
            let Some(raw) = std::fs::read_to_string(&last).ok().map(|s| PathBuf::from(s.trim())) else { continue };
            let Ok(len) = std::fs::metadata(&raw).map(|md| md.len()) else { continue };
            if f.as_ref().is_none_or(|(p, ..)| *p != raw) {
                f = Some((raw.clone(), Follower::new(&raw), 0, 0));
            }
            let (_, fol, seen, still) = f.as_mut().unwrap();
            if len != *seen {
                *seen = len;
                *still = 0;
                let _ = fol.step(false);
            } else {
                *still += 1;
                if *still == IDLE_S {
                    let _ = fol.step(true);
                }
            }
        }
    });
}

/// The "plastic" setting (the Tweaks tab's Simulated plastic): on, every print is recorded by itself.
pub fn switched_on(m: &Machine) -> bool {
    crate::tweaks::check_setting("plastic", &m.meta["settings"]["plastic"]).is_ok_and(|v| v == "on")
}

/// How many recordings are kept (the "plastic_keep" setting; 0: all).
pub fn keep(m: &Machine) -> usize {
    m.meta["settings"]["plastic_keep"].as_u64().map(|n| n as usize).unwrap_or(KEEP_DEFAULT)
}

pub const KEEP_DEFAULT: usize = 5;
pub const KEEP_MAX: u64 = 1000;

/// The recordings in the printer's folder (plastic-SECONDS.raw), oldest first.
fn recordings(m: &Machine) -> Vec<PathBuf> {
    recordings_in(&folder(m))
}

fn recordings_in(dir: &Path) -> Vec<PathBuf> {
    let mut all: Vec<(u64, PathBuf)> = std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|e| {
            let name = e.file_name().to_string_lossy().to_string();
            let secs = name.strip_prefix("plastic-")?.strip_suffix(".raw")?.parse::<u64>().ok()?;
            Some((secs, e.path()))
        })
        .collect();
    all.sort();
    all.into_iter().map(|(_, p)| p).collect()
}

/// Deletes the oldest recordings (and their models) beyond the `keep` newest (0: none deleted), never the one
/// recording now. -> the names deleted.
pub fn prune(m: &Machine, keep: usize, now: Option<&Path>) -> Vec<String> {
    prune_in(&folder(m), keep, now)
}

fn prune_in(dir: &Path, keep: usize, now: Option<&Path>) -> Vec<String> {
    if keep == 0 {
        return Vec::new();
    }
    let all = recordings_in(dir);
    let mut gone = Vec::new();
    for p in all.iter().take(all.len().saturating_sub(keep)) {
        if Some(p.as_path()) == now {
            continue;
        }
        if std::fs::remove_file(p).is_ok() {
            let _ = std::fs::remove_file(bin_path(p));
            gone.push(p.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default());
        }
    }
    gone
}

/// Starts a recording in the printer's folder and makes room: `start`, then `prune` to the setting. -> the file,
/// the names deleted.
pub fn start_kept(m: &Machine) -> Result<(PathBuf, Vec<String>)> {
    let p = start(m, None)?;
    let gone = prune(m, keep(m), Some(&p));
    Ok((p, gone))
}

/// "deleted the 2 oldest (keeping 5): plastic-1.raw, plastic-2.raw" - or nothing.
fn said_gone(gone: &[String], keep: usize) -> String {
    match gone.len() {
        0 => String::new(),
        1 => format!("; deleted the oldest recording (keeping {keep}): {}", gone[0]),
        n => format!("; deleted the {n} oldest recordings (keeping {keep}): {}", gone.join(", ")),
    }
}

/// The automatic recording: while the setting is on, a print (printing or paused, as Klipper's print_stats says)
/// is recorded; recording stops when it ends, or when the setting goes off. One the user started by hand is
/// left alone.
#[derive(Default)]
struct Auto {
    /// the recording this started, while it runs
    recording: Option<PathBuf>,
    /// the print's file, for the log
    file: String,
}

impl Auto {
    fn step(&mut self, m: &Machine, look: bool, say: &mut dyn FnMut(&str)) {
        let on = switched_on(m) && m.running();
        if self.recording.is_some() && !on {
            self.end(m, "simulated plastic switched off", say);
            return;
        }
        if !look {
            return;
        }
        let seen = crate::tools::look(m);
        let Some(state) = seen.print.as_deref() else { return }; // (no answer: nothing changes)
        let printing = matches!(state, "printing" | "paused");
        match (&self.recording, printing) {
            (None, true) if on => {
                // (one already under way, started by hand: not ours)
                if status(m).is_ok_and(|s| s["recording"] == true) {
                    return;
                }
                match start_kept(m) {
                    Ok((p, gone)) => {
                        say(&format!(
                            "simulated plastic: recording the print{} into {}{}",
                            if seen.file.is_empty() { String::new() } else { format!(" ({})", seen.file) },
                            p.display(),
                            said_gone(&gone, keep(m))
                        ));
                        self.recording = Some(p);
                        self.file = seen.file.clone();
                    }
                    Err(e) => say(&format!("simulated plastic: could not start recording the print: {e:#}")),
                }
            }
            (Some(_), false) => self.end(m, &format!("the print ended ({state})"), say),
            _ => {}
        }
    }

    fn end(&mut self, m: &Machine, why: &str, say: &mut dyn FnMut(&str)) {
        let Some(p) = self.recording.take() else { return };
        let _ = stop(m);
        let mb = std::fs::metadata(&p).map(|md| md.len() as f64 / 1e6).unwrap_or(0.0);
        say(&format!("simulated plastic: {why}; recording stopped: {} ({mb:.1} MB)", p.display()));
    }
}

/// A reader of plastic.bin as it grows (the window's).
pub struct Reader {
    path: PathBuf,
    offset: u64,
    pub header: Vec<u8>,
    pub verts: Vec<Vertex>,
}

impl Reader {
    pub fn new(path: &Path) -> Reader {
        Reader { path: path.to_path_buf(), offset: 0, header: Vec::new(), verts: Vec::new() }
    }

    /// The vertices added since; -> how many.
    pub fn poll(&mut self) -> Result<usize> {
        let mut f = std::fs::File::open(&self.path)?;
        let len = f.metadata()?.len();
        if len < self.offset {
            *self = Reader::new(&self.path);
        }
        if self.offset == 0 {
            if len < BIN_HEADER_LEN as u64 {
                return Ok(0);
            }
            let mut h = vec![0u8; BIN_HEADER_LEN];
            f.read_exact(&mut h)?;
            if &h[..8] != BIN_MAGIC {
                bail!("{}: not a plastic model", self.path.display());
            }
            self.header = h;
            self.offset = BIN_HEADER_LEN as u64;
        }
        let whole = (len - self.offset) / VERTEX_LEN as u64 * VERTEX_LEN as u64;
        f.seek(SeekFrom::Start(self.offset))?;
        let mut buf = vec![0u8; whole as usize];
        f.read_exact(&mut buf)?;
        self.offset += whole;
        let before = self.verts.len();
        self.verts.extend(buf.chunks_exact(VERTEX_LEN).map(Vertex::parse));
        Ok(self.verts.len() - before)
    }
}

// ---- the printer's recorder

fn folder(m: &Machine) -> PathBuf {
    m.dir.join("plastic")
}

/// The chip's emulator that steps X, with what its "plastic" says.
fn recorder(m: &Machine) -> Result<(String, crate::qmp::Endpoint, Value)> {
    if !m.running() {
        bail!("the printer is not running");
    }
    let eps = m.endpoints();
    for name in m.chip_names() {
        let Some(e) = eps.find(&format!("{name}-qmp")) else { continue };
        let state = ask(&e, "qom-get", json!({"path": "/machine", "property": "plastic"}))
            .ok()
            .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
            .unwrap_or(Value::Null);
        if state["steps_x"] == true {
            return Ok((name, e, state));
        }
    }
    bail!("no chip's emulator of this printer records the plastic (an emulator from before it, or none steps X): install a newer scribbler and start the printer again")
}

/// Starts recording into `file` (default: the printer's folder, plastic/plastic-SECONDS.raw). -> the file.
pub fn start(m: &Machine, file: Option<&Path>) -> Result<PathBuf> {
    let (name, e, _) = recorder(m)?;
    let path = match file {
        Some(f) => std::path::absolute(f)?,
        None => {
            let secs = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
            folder(m).join(format!("plastic-{secs}.raw"))
        }
    };
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir).with_context(|| format!("{}", dir.display()))?;
    }
    let text = path.to_str().ok_or_else(|| anyhow!("{}: not a path the emulator can take", path.display()))?;
    ask(&e, "qom-set", json!({"path": "/machine", "property": "plastic", "value": format!("start {text}")}))
        .with_context(|| format!("the {name} chip's emulator"))?;
    std::fs::create_dir_all(folder(m))?;
    std::fs::write(folder(m).join("last"), text)?;
    Ok(path)
}

/// Stops it. -> the file it wrote, if it recorded.
pub fn stop(m: &Machine) -> Result<Option<PathBuf>> {
    let (name, e, s) = recorder(m)?;
    if s["recording"] != true {
        return Ok(None);
    }
    ask(&e, "qom-set", json!({"path": "/machine", "property": "plastic", "value": "stop"}))
        .with_context(|| format!("the {name} chip's emulator"))?;
    Ok(s["path"].as_str().map(PathBuf::from))
}

/// Whether it records, where, how much; what it costs the emulator.
pub fn status(m: &Machine) -> Result<Value> {
    let (name, _, s) = recorder(m)?;
    let mut out = json!({"recording": s["recording"], "chip": name, "last": last(m), "e_history_entries": s["e_history_entries"],
                         "every_print": switched_on(m), "keep": keep(m)});
    if s["recording"] == true {
        let (cost, real) = (s["cost_ns"].as_f64().unwrap_or(0.0), s["real_ns"].as_f64().unwrap_or(0.0));
        out["path"] = s["path"].clone();
        out["rows"] = s["rows"].clone();
        out["e_history"] = s["e_history"].clone();
        out["e_steps_per_mm"] = s["e_spm"].clone();
        // the emulator's own time making the records, against the host's time since it began: share of one core
        out["cost_pct_of_a_core"] = json!(if real > 0.0 { (cost / real * 1e4).round() / 100.0 } else { 0.0 });
        out["cost_us_per_tick"] = json!(cost / 1e3 / s["ticks"].as_f64().unwrap_or(1.0).max(1.0));
    }
    Ok(out)
}

/// The file the last `start` wrote into.
pub fn last(m: &Machine) -> Option<PathBuf> {
    std::fs::read_to_string(folder(m).join("last")).ok().map(|s| PathBuf::from(s.trim()))
}

// ---- exports

/// Which vertices and how (export).
#[derive(Clone, Copy, Debug)]
pub struct Shape {
    /// the detail tier: 0 the commanded path, 1 and 2 the true path on outer walls
    pub tier: u8,
    /// the deviation drawn this many times (1: as it is)
    pub exaggerate: f64,
    /// only the outer walls
    pub outer_only: bool,
    /// layers (counted from 1), inclusive
    pub layers: (usize, usize),
    /// the colour scale's end, um (0: the deviation's own 99th percentile)
    pub scale_um: f64,
}

impl Default for Shape {
    fn default() -> Shape {
        Shape { tier: 2, exaggerate: 1.0, outer_only: false, layers: (1, usize::MAX), scale_um: 0.0 }
    }
}

/// A triangle mesh with a deviation per vertex.
#[derive(Debug, Default)]
pub struct Mesh {
    pub pos: Vec<[f32; 3]>,
    pub dev_um: Vec<f32>,
    pub tris: Vec<[u32; 3]>,
}

const RING: usize = 8;

/// The beads as tubes: a stadium (w wide, h high) at each vertex of each strand's polyline.
pub fn mesh(layers: &[Layer], shape: &Shape) -> Mesh {
    let mut m = Mesh::default();
    // the stadium's 8 points, (across, up) in units of (w/2, h/2), from the right lower side round
    let prof: Vec<(f64, f64)> = (0..RING)
        .map(|k| {
            let a = (k as f64 + 0.5) * std::f64::consts::TAU / RING as f64;
            (a.cos(), a.sin())
        })
        .collect();
    for (li, l) in layers.iter().enumerate() {
        if li + 1 < shape.layers.0 || li + 1 > shape.layers.1 {
            continue;
        }
        let mut strand: Vec<&Vertex> = Vec::new();
        let flush = |strand: &mut Vec<&Vertex>, m: &mut Mesh| {
            if strand.len() >= 2 && (!shape.outer_only || strand.iter().any(|v| v.flags & V_OUTER != 0)) {
                tube(m, strand, shape, &prof);
            }
            strand.clear();
        };
        for v in &l.verts {
            if v.flags & V_START != 0 {
                flush(&mut strand, &mut m);
            }
            if v.level <= shape.tier {
                strand.push(v);
            }
        }
        flush(&mut strand, &mut m);
    }
    m
}

fn tube(m: &mut Mesh, s: &[&Vertex], shape: &Shape, prof: &[(f64, f64)]) {
    let n = s.len();
    let pts: Vec<[f64; 2]> =
        s.iter().map(|v| if shape.tier == 0 { [v.x as f64, v.y as f64] } else { v.true_xy(shape.exaggerate) }).collect();
    let base = m.pos.len() as u32;
    for i in 0..n {
        // the joint's direction: the mean of the segments' on either side; mitred
        let seg = |a: usize, b: usize| {
            let (dx, dy) = (pts[b][0] - pts[a][0], pts[b][1] - pts[a][1]);
            let l = dx.hypot(dy);
            if l > 1e-9 {
                [dx / l, dy / l]
            } else {
                [0.0, 0.0]
            }
        };
        let tin = if i > 0 { seg(i - 1, i) } else { seg(0, 1) };
        let tout = if i + 1 < n { seg(i, i + 1) } else { tin };
        let (mut tx, mut ty) = (tin[0] + tout[0], tin[1] + tout[1]);
        let tl = tx.hypot(ty);
        if tl < 1e-9 {
            tx = tout[0];
            ty = tout[1];
        } else {
            tx /= tl;
            ty /= tl;
        }
        let mitre = (1.0 / (tx * tout[0] + ty * tout[1]).abs().max(0.5)).min(2.0);
        let (nx, ny) = (-ty, tx);
        let v = s[i];
        let (hw, hh) = (v.w as f64 / 2.0 * mitre, v.h as f64 / 2.0);
        let zc = v.z as f64 - hh;
        let dev = if v.flags & V_OUTER != 0 && shape.tier > 0 { v.outward_um() } else { 0.0 };
        for &(a, b) in prof {
            m.pos.push([(pts[i][0] + nx * a * hw) as f32, (pts[i][1] + ny * a * hw) as f32, (zc + b * hh) as f32]);
            m.dev_um.push(dev);
        }
    }
    let r = RING as u32;
    for i in 0..n as u32 - 1 {
        for k in 0..r {
            let (a, b) = (base + i * r + k, base + i * r + (k + 1) % r);
            let (c, d) = (a + r, b + r);
            m.tris.push([a, b, d]);
            m.tris.push([a, d, c]);
        }
    }
    // the ends
    let last = base + (n as u32 - 1) * r;
    for k in 1..r - 1 {
        m.tris.push([base, base + k + 1, base + k]);
        m.tris.push([last, last + k, last + k + 1]);
    }
}

/// A diverging colour for a deviation (blue inward, white none, red outward), `scale` um at the ends.
pub fn colour(dev: f32, scale: f32) -> [u8; 3] {
    let f = (dev / scale.max(1e-6)).clamp(-1.0, 1.0);
    let (lo, mid, hi) = ([59.0, 76.0, 192.0], [242.0, 242.0, 242.0], [180.0, 4.0, 38.0]);
    let (a, b, t) = if f < 0.0 { (mid, lo, -f) } else { (mid, hi, f) };
    [0, 1, 2].map(|i| (a[i] + (b[i] - a[i]) * t).round() as u8)
}

fn scale_of(mesh: &Mesh, shape: &Shape) -> f32 {
    if shape.scale_um > 0.0 {
        return shape.scale_um as f32;
    }
    let mut d: Vec<f32> = mesh.dev_um.iter().map(|v| v.abs()).filter(|v| *v > 0.0).collect();
    if d.is_empty() {
        return 1.0;
    }
    d.sort_by(f32::total_cmp);
    d[(d.len() * 99 / 100).min(d.len() - 1)].max(0.1)
}

pub const NOTE: &str = "scribbler simulated plastic: the head's true path from the emulator's resonance model, \
as accurate as the printer's resonance profile (default profiles are guesses); deviation_um is the outward deviation \
from the stepped path on outer walls, 0 elsewhere";

pub fn write_ply(path: &Path, mesh: &Mesh, shape: &Shape) -> Result<f32> {
    let scale = scale_of(mesh, shape);
    let mut f = BufWriter::new(std::fs::File::create(path).with_context(|| format!("{}", path.display()))?);
    write!(
        f,
        "ply\nformat binary_little_endian 1.0\ncomment {NOTE}\ncomment exaggerated {}x, tier {}, colour scale +-{scale:.2} um\n\
element vertex {}\nproperty float x\nproperty float y\nproperty float z\nproperty float deviation_um\n\
property uchar red\nproperty uchar green\nproperty uchar blue\nelement face {}\nproperty list uchar int vertex_indices\nend_header\n",
        shape.exaggerate,
        shape.tier,
        mesh.pos.len(),
        mesh.tris.len()
    )?;
    for (p, d) in mesh.pos.iter().zip(&mesh.dev_um) {
        for v in p {
            f.write_all(&v.to_le_bytes())?;
        }
        f.write_all(&d.to_le_bytes())?;
        f.write_all(&colour(*d, scale))?;
    }
    for t in &mesh.tris {
        f.write_all(&[3])?;
        for i in t {
            f.write_all(&(*i as i32).to_le_bytes())?;
        }
    }
    f.flush()?;
    Ok(scale)
}

pub fn write_stl(path: &Path, mesh: &Mesh) -> Result<()> {
    let mut f = BufWriter::new(std::fs::File::create(path).with_context(|| format!("{}", path.display()))?);
    let mut head = [b' '; 80];
    let text = b"scribbler simulated plastic (true path; see the PLY or 3MF for the deviation)";
    head[..text.len()].copy_from_slice(text);
    f.write_all(&head)?;
    f.write_all(&(mesh.tris.len() as u32).to_le_bytes())?;
    for t in &mesh.tris {
        let [a, b, c] = t.map(|i| mesh.pos[i as usize]);
        let (u, v) = ([b[0] - a[0], b[1] - a[1], b[2] - a[2]], [c[0] - a[0], c[1] - a[1], c[2] - a[2]]);
        let mut n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
        let l = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
        if l > 0.0 {
            n = n.map(|x| x / l);
        }
        for p in [n, a, b, c] {
            for x in p {
                f.write_all(&x.to_le_bytes())?;
            }
        }
        f.write_all(&[0, 0])?;
    }
    f.flush()?;
    Ok(())
}

/// 3MF with the Materials extension: a colour group of 65 steps of the scale, each vertex's colour by its step.
pub fn write_3mf(path: &Path, mesh: &Mesh, shape: &Shape) -> Result<f32> {
    let scale = scale_of(mesh, shape);
    const STEPS: i32 = 32;
    let step = |d: f32| ((d / scale).clamp(-1.0, 1.0) * STEPS as f32).round() as i32 + STEPS;
    let mut model = String::with_capacity(mesh.pos.len() * 60 + mesh.tris.len() * 80);
    model.push_str(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<model unit=\"millimeter\" xml:lang=\"en-US\" \
xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" \
xmlns:m=\"http://schemas.microsoft.com/3dmanufacturing/material/2015/02\">\n",
    );
    model.push_str(&format!("<metadata name=\"Title\">scribbler simulated plastic</metadata>\n<metadata name=\"Description\">{NOTE}; colour scale +-{scale:.2} um</metadata>\n<resources>\n<m:colorgroup id=\"1\">\n"));
    for k in -STEPS..=STEPS {
        let [r, g, b] = colour(k as f32 / STEPS as f32 * scale, scale);
        model.push_str(&format!("<m:color color=\"#{r:02X}{g:02X}{b:02X}\"/>\n"));
    }
    model.push_str("</m:colorgroup>\n<object id=\"2\" type=\"model\" pid=\"1\" pindex=\"32\">\n<mesh>\n<vertices>\n");
    for p in &mesh.pos {
        model.push_str(&format!("<vertex x=\"{:.4}\" y=\"{:.4}\" z=\"{:.4}\"/>\n", p[0], p[1], p[2]));
    }
    model.push_str("</vertices>\n<triangles>\n");
    for t in &mesh.tris {
        let [a, b, c] = t.map(|i| step(mesh.dev_um[i as usize]));
        model
            .push_str(&format!("<triangle v1=\"{}\" v2=\"{}\" v3=\"{}\" pid=\"1\" p1=\"{a}\" p2=\"{b}\" p3=\"{c}\"/>\n", t[0], t[1], t[2]));
    }
    model.push_str("</triangles>\n</mesh>\n</object>\n</resources>\n<build>\n<item objectid=\"2\"/>\n</build>\n</model>\n");
    let f = std::fs::File::create(path).with_context(|| format!("{}", path.display()))?;
    let mut z = zip::ZipWriter::new(f);
    let opt = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
    z.start_file("[Content_Types].xml", opt)?;
    z.write_all(
        b"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n\
<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n\
<Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>\n</Types>\n",
    )?;
    z.start_file("_rels/.rels", opt)?;
    z.write_all(
        b"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n\
<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n</Relationships>\n",
    )?;
    z.start_file("3D/3dmodel.model", opt)?;
    z.write_all(model.as_bytes())?;
    z.finish()?;
    Ok(scale)
}

// ---- the ringing on the walls (the validation; the unrolled wall)

/// A stretch of outer wall at a steady direction after a corner: what rings on it.
#[derive(Clone, Debug, Default)]
pub struct Ring {
    pub layer: usize,
    pub z: f32,
    /// the wall runs along X (0: it rings in Y) or Y (1)
    pub along: usize,
    pub speed_mm_s: f64,
    pub hz: f64,
    pub peak_um: f64,
    pub wavelength_mm: f64,
    /// the e-fold time of the ringing's peaks, ms (None: too few)
    pub decay_ms: Option<f64>,
}

/// The e-fold time of a ringing signal sampled each millisecond, ms: a straight line through the logarithms of its
/// peaks (each half wave's largest, above a tenth of the largest), about the value it settles to.
pub fn decay_ms(sig: &[f64]) -> Option<f64> {
    // (about the value it settles to: the mean of its last third)
    let tail = &sig[sig.len() * 2 / 3..];
    let base = tail.iter().sum::<f64>() / tail.len().max(1) as f64;
    let x: Vec<f64> = sig.iter().map(|v| v - base).collect();
    let top = x.iter().fold(0.0f64, |m, v| m.max(v.abs()));
    let mut peaks: Vec<(f64, f64)> = Vec::new();
    let mut i = 0;
    while i < x.len() {
        let j = (i..x.len()).find(|&k| (x[k] > 0.0) != (x[i] > 0.0)).unwrap_or(x.len());
        let (k, a) = (i..j).map(|k| (k, x[k].abs())).fold((i, 0.0), |b, c| if c.1 > b.1 { c } else { b });
        if a > top / 10.0 {
            peaks.push((k as f64, a.ln()));
        }
        i = j;
    }
    // (from the largest on: before it the ringing is still being driven)
    let first = peaks.iter().enumerate().max_by(|a, b| a.1 .1.total_cmp(&b.1 .1)).map(|p| p.0)?;
    let p = &peaks[first..];
    if p.len() < 3 {
        return None;
    }
    let (mx, my) = (p.iter().map(|q| q.0).sum::<f64>() / p.len() as f64, p.iter().map(|q| q.1).sum::<f64>() / p.len() as f64);
    let (num, den) = p.iter().fold((0.0, 0.0), |(a, b), q| (a + (q.0 - mx) * (q.1 - my), b + (q.0 - mx).powi(2)));
    let k = num / den;
    (k < 0.0).then(|| -1.0 / k)
}

/// The dominant frequency of a signal sampled each millisecond (a DFT scan, 10-150 Hz, its mean and slope taken out).
pub fn dominant_hz(sig: &[f64]) -> Option<f64> {
    let n = sig.len();
    if n < 20 {
        return None;
    }
    let (mt, ms) = ((n - 1) as f64 / 2.0, sig.iter().sum::<f64>() / n as f64);
    let (mut sxy, mut sxx) = (0.0, 0.0);
    for (i, v) in sig.iter().enumerate() {
        sxy += (i as f64 - mt) * (v - ms);
        sxx += (i as f64 - mt).powi(2);
    }
    let slope = if sxx > 0.0 { sxy / sxx } else { 0.0 };
    let x: Vec<f64> = sig.iter().enumerate().map(|(i, v)| v - ms - slope * (i as f64 - mt)).collect();
    let power = |f: f64| {
        let w = std::f64::consts::TAU * f / 1000.0;
        let (mut c, mut s) = (0.0, 0.0);
        for (i, v) in x.iter().enumerate() {
            c += v * (w * i as f64).cos();
            s += v * (w * i as f64).sin();
        }
        c * c + s * s
    };
    let mut best = (0.0, 0.0);
    let mut f = 10.0;
    while f <= 150.0 {
        let p = power(f);
        if p > best.1 {
            best = (f, p);
        }
        f += 0.25;
    }
    if best.1 <= 1e-12 {
        return None; // (nothing rings)
    }
    // (a parabola through the peak and its neighbours)
    let (f0, p0) = best;
    let (pm, pp) = (power(f0 - 0.25), power(f0 + 0.25));
    let den = pm - 2.0 * p0 + pp;
    Some(if den.abs() > 0.0 { f0 + 0.125 * (pm - pp) / den } else { f0 })
}

/// The ringing after each corner of the outer walls (from the stream: each millisecond's deviation).
pub fn ringing(h: &Header, recs: &[Rec], layers: &[Layer]) -> Vec<Ring> {
    // the outer walls' times, layer by layer: between two consecutive vertices of a strand that are both on one
    let mut outer: Vec<(u32, u32, usize, f32)> = Vec::new(); // (from ms, to ms, layer, z)
    for (li, l) in layers.iter().enumerate() {
        for w in l.verts.windows(2) {
            let ok = |v: &Vertex| v.flags & V_OUTER != 0 && v.flags & V_BOTH == 0;
            if w[1].flags & V_START == 0 && ok(&w[0]) && ok(&w[1]) {
                outer.push((w[0].ms, w[1].ms, li, l.z));
            }
        }
    }
    outer.sort_by_key(|o| o.0);
    let is_outer = |ms: u32| -> Option<(usize, f32)> {
        let i = outer.partition_point(|o| o.0 <= ms);
        i.checked_sub(1).and_then(|k| outer.get(k)).filter(|o| ms <= o.1).map(|o| (o.2, o.3))
    };
    let _ = h;
    let mut out = Vec::new();
    let mut i = 1;
    while i < recs.len() {
        // a stretch along one axis: the other axis' stepped place still, this one moving steadily
        let along = |a: &Rec, b: &Rec| -> Option<usize> {
            let (dx, dy) = ((b.u[0] - a.u[0]).abs(), (b.u[1] - a.u[1]).abs());
            // (a CoreXY's stepped Y jitters by half a microstep while X moves: its two motors' steps)
            if dx > 0.02 && dy < 0.15 * dx {
                Some(0)
            } else if dy > 0.02 && dx < 0.15 * dy {
                Some(1)
            } else {
                None
            }
        };
        let Some(ax) = along(&recs[i - 1], &recs[i]) else {
            i += 1;
            continue;
        };
        let start = i;
        while i < recs.len() && recs[i].ms == recs[i - 1].ms + 1 && along(&recs[i - 1], &recs[i]) == Some(ax) {
            i += 1;
        }
        let run = &recs[start..i];
        if run.len() < 40 {
            continue;
        }
        let Some((layer, z)) = is_outer(run[run.len() / 2].ms) else { continue };
        let other = 1 - ax;
        // the first 150 ms after the corner: the free ringing
        let take = run.len().min(150);
        let sig: Vec<f64> = run[..take].iter().map(|r| r.d[other] as f64 * 1000.0).collect();
        let Some(hz) = dominant_hz(&sig) else { continue };
        let speed = ((run[take - 1].u[ax] - run[0].u[ax]) as f64).abs() / ((take - 1) as f64 / 1000.0);
        let peak = sig.iter().fold(0.0f64, |m, v| m.max(v.abs()));
        if peak < 0.1 {
            continue; // (under 0.1 um: nothing to measure)
        }
        let decay = decay_ms(&sig);
        out.push(Ring { layer: layer + 1, z, along: ax, speed_mm_s: speed, hz, peak_um: peak, wavelength_mm: speed / hz, decay_ms: decay });
    }
    out
}

fn median(mut v: Vec<f64>) -> f64 {
    if v.is_empty() {
        return f64::NAN;
    }
    v.sort_by(f64::total_cmp);
    v[v.len() / 2]
}

/// The ringing per band of layers (inclusive ranges, from 1) and wall direction, against the profile's frequencies.
pub fn ringing_summary(h: &Header, rings: &[Ring], bands_of: &[(usize, usize)]) -> Value {
    let expect = [h.main_mode(1), h.main_mode(0)]; // a wall along X rings in Y
    let mut bands = Vec::new();
    for &(lo, hi) in bands_of {
        let mut b = json!({"layers": format!("{lo}-{hi}")});
        for (ax, name) in [(0usize, "walls_along_x"), (1, "walls_along_y")] {
            let rs: Vec<&Ring> = rings.iter().filter(|r| r.along == ax && r.layer >= lo && r.layer <= hi).collect();
            if rs.is_empty() {
                continue;
            }
            b[name] = json!({
                "corners": rs.len(),
                "hz": (median(rs.iter().map(|r| r.hz).collect()) * 100.0).round() / 100.0,
                "peak_um": (median(rs.iter().map(|r| r.peak_um).collect()) * 10.0).round() / 10.0,
                "speed_mm_s": median(rs.iter().map(|r| r.speed_mm_s).collect()).round(),
                "wavelength_mm": (median(rs.iter().map(|r| r.wavelength_mm).collect()) * 1000.0).round() / 1000.0,
                "decay_ms": (median(rs.iter().filter_map(|r| r.decay_ms).collect()) * 10.0).round() / 10.0,
            });
        }
        bands.push(b);
    }
    let all = |ax: usize| {
        let rs: Vec<f64> = rings.iter().filter(|r| r.along == ax).map(|r| r.hz).collect();
        let m = median(rs.clone());
        let d = median(rings.iter().filter(|r| r.along == ax).filter_map(|r| r.decay_ms).collect());
        let e = expect[ax];
        // (a mode's e-fold time: 1 / (damping * 2 pi f))
        let tau = e.map(|e| 1000.0 / (e.damping as f64 * std::f64::consts::TAU * e.hz as f64));
        json!({"corners": rs.len(), "hz": (m * 100.0).round() / 100.0,
               "profile_hz": e.map(|e| e.hz), "off_pct": e.map(|e| ((m / e.hz as f64 - 1.0) * 1e4).round() / 100.0 + 0.0),
               "decay_ms": (d * 10.0).round() / 10.0, "profile_decay_ms": tau.map(|t| (t * 10.0).round() / 10.0)})
    };
    json!({"walls_along_x": all(0), "walls_along_y": all(1), "bands": bands})
}

/// One layer of the unrolled outer wall: its top and height, the loop's length round, mm, and its points.
#[derive(Clone, Debug)]
pub struct WallRow {
    pub z: f32,
    pub h: f32,
    pub round: f64,
    pub pts: Vec<WallPoint>,
}

/// A point of the outer wall: its place round the loop from the layer's lower left, mm; its outward deviation, um;
/// when the head was there, ms; and whether it is joined to the point before (else a jump: a seam, another strand).
#[derive(Clone, Copy, Debug)]
pub struct WallPoint {
    pub pos: f64,
    pub dev_um: f32,
    pub ms: u32,
    pub joined: bool,
}

/// The outer wall, layer by layer, unrolled (the picture's and the window's).
pub fn wall_rows(layers: &[Layer]) -> Vec<WallRow> {
    let mut rows: Vec<WallRow> = Vec::new();
    for l in layers {
        // the outside's vertices in time order (all tiers): outer walls that face away from the layer's middle (not a
        // hollow's inside, nor a hole's far side), and the corners between them (outer on both sides)
        let (mut lo, mut hi) = ([f64::MAX; 2], [f64::MIN; 2]);
        for v in l.verts.iter().filter(|v| v.flags & V_OUTER != 0) {
            lo = [lo[0].min(v.x as f64), lo[1].min(v.y as f64)];
            hi = [hi[0].max(v.x as f64), hi[1].max(v.y as f64)];
        }
        let mid = [(lo[0] + hi[0]) / 2.0, (lo[1] + hi[1]) / 2.0];
        let away = |v: &Vertex| {
            let [nx, ny] = v.normal();
            let s = if v.flags & V_OUT_RIGHT != 0 { -1.0 } else { 1.0 };
            s * (nx * (v.x as f64 - mid[0]) + ny * (v.y as f64 - mid[1])) > 0.0
        };
        let mut vs: Vec<(usize, &Vertex)> = Vec::new();
        let starts: Vec<usize> = (0..l.verts.len()).filter(|&i| i == 0 || l.verts[i].flags & V_START != 0).collect();
        for (k, &i0) in starts.iter().enumerate() {
            let strand = &l.verts[i0..starts.get(k + 1).copied().unwrap_or(l.verts.len())];
            // (a strand is the outside if most of its one-sided outer points face away; or, all of them two-sided, a
            // single wall)
            let one: Vec<bool> = strand.iter().filter(|v| v.flags & V_OUTER != 0 && v.flags & V_BOTH == 0).map(away).collect();
            let yes = one.iter().filter(|a| **a).count();
            if (one.is_empty() && strand.iter().all(|v| v.flags & V_BOTH != 0)) || yes * 2 > one.len() {
                vs.extend(
                    strand
                        .iter()
                        .enumerate()
                        .filter(|(_, v)| v.flags & V_OUTER != 0 && (v.flags & V_BOTH != 0 || away(v)))
                        .map(|(j, v)| (i0 + j, v)),
                );
            }
        }
        if vs.len() < 2 {
            rows.push(WallRow { z: l.z, h: l.h, round: 0.0, pts: Vec::new() });
            continue;
        }
        // each point's arc length in time order: along the strand from the one before, through any corner between;
        // from another strand it jumps (no length, nothing drawn between)
        let mut arc = Vec::with_capacity(vs.len());
        let mut s = 0.0;
        for j in 0..vs.len() {
            let ia = vs[j].0;
            let along = j > 0 && {
                let ib = vs[j - 1].0;
                l.verts[ib + 1..=ia].iter().all(|v| v.flags & V_START == 0)
            };
            if along {
                let seg = &l.verts[vs[j - 1].0..=ia];
                s += seg.windows(2).map(|w| (w[1].x as f64 - w[0].x as f64).hypot(w[1].y as f64 - w[0].y as f64)).sum::<f64>();
            }
            arc.push((s, along));
        }
        // then measured round the loop from the point nearest the layer's lower left: every layer from the same place
        let (x0, y0) = vs.iter().fold((f64::MAX, f64::MAX), |(a, b), (_, v)| (a.min(v.x as f64), b.min(v.y as f64)));
        let k0 = (0..vs.len())
            .min_by(|&a, &b| {
                let d = |v: &Vertex| (v.x as f64 - x0).hypot(v.y as f64 - y0);
                d(vs[a].1).total_cmp(&d(vs[b].1))
            })
            .unwrap_or(0);
        let round = s.max(1e-9);
        let pts = vs
            .iter()
            .zip(&arc)
            .map(|((_, v), &(a, along))| WallPoint {
                pos: (a - arc[k0].0).rem_euclid(round),
                dev_um: v.outward_um(),
                ms: v.ms,
                joined: along,
            })
            .collect();
        rows.push(WallRow { z: l.z, h: l.h, round, pts });
    }
    rows
}

/// The layers of a model's vertices (as plastic.bin has them, the window's Reader: a layer at each V_LAYER).
pub fn layers_of(verts: &[Vertex]) -> Vec<Layer> {
    let mut out: Vec<Layer> = Vec::new();
    for v in verts {
        if v.flags & V_LAYER != 0 || out.is_empty() {
            out.push(Layer { z: v.z, h: v.h, verts: Vec::new() });
        }
        out.last_mut().unwrap().verts.push(*v);
    }
    out
}

/// The unrolled wall for the window: {"layers": [{"z", "h", "round", "pts": [[pos mm, outward um, ms, joined 0|1], ...]}],
/// "scale_um" (the 99th percentile), "deviation" (outer walls' RMS and peak)}.
pub fn wall_json(layers: &[Layer]) -> Value {
    let rows = wall_rows(layers);
    let mut d: Vec<f32> = rows.iter().flat_map(|r| &r.pts).map(|p| p.dev_um.abs()).filter(|v| *v > 0.0).collect();
    d.sort_by(f32::total_cmp);
    let scale = d.get(d.len() * 99 / 100).copied().unwrap_or(1.0).max(0.1);
    let r3 = |x: f64| (x * 1000.0).round() / 1000.0;
    json!({
        "layers": rows.iter().map(|r| json!({"z": r3(r.z as f64), "h": r3(r.h as f64), "round": r3(r.round),
            "pts": r.pts.iter().map(|p| json!([r3(p.pos), (p.dev_um * 10.0).round() / 10.0, p.ms, p.joined as u8])).collect::<Vec<_>>()})).collect::<Vec<_>>(),
        "scale_um": scale,
        "deviation": stats(layers),
    })
}

/// The unrolled outer wall: a picture, across the arc length round each layer's outer loop, up the layers;
/// coloured by the outward deviation (`scale` um at the ends; 0: the 99th percentile). -> (width, height, rgb, scale).
pub fn unrolled(layers: &[Layer], px_mm: f64, scale_um: f64) -> (usize, usize, Vec<u8>, f32) {
    // (each layer: its height in pixels, the loop's length, mm, and its points: place, deviation, joined)
    type Row = (usize, f64, Vec<(f64, f32, bool)>);
    let rows: Vec<Row> = wall_rows(layers)
        .into_iter()
        .map(|r| (((r.h as f64) * px_mm).round().max(1.0) as usize, r.round, r.pts.iter().map(|p| (p.pos, p.dev_um, p.joined)).collect()))
        .collect();
    let width = rows.iter().map(|r| (r.1 * px_mm).ceil() as usize + 1).max().unwrap_or(1).min(20000);
    let height = rows.iter().map(|r| r.0).sum::<usize>().clamp(1, 20000);
    let scale = if scale_um > 0.0 {
        scale_um as f32
    } else {
        let mut d: Vec<f32> = rows.iter().flat_map(|r| &r.2).map(|p| p.1.abs()).filter(|v| *v > 0.0).collect();
        d.sort_by(f32::total_cmp);
        d.get(d.len() * 99 / 100).copied().unwrap_or(1.0).max(0.1)
    };
    let mut rgb = vec![40u8; width * height * 3];
    let mut top = height; // (the first layer at the bottom)
    for (rh, round, row) in &rows {
        let y1 = top;
        top = top.saturating_sub(*rh);
        let loop_px = ((round * px_mm).round() as usize).max(1);
        for w in row.windows(2) {
            let (a, b) = (w[0], w[1]);
            if !b.2 {
                continue; // (a jump)
            }
            // (round past the start: on from the picture's left)
            let bx = if b.0 < a.0 { b.0 + round } else { b.0 };
            let (xa, xb) = ((a.0 * px_mm) as usize, (bx * px_mm) as usize);
            for x in xa..=xb {
                let f = if xb > xa { (x - xa) as f32 / (xb - xa) as f32 } else { 0.0 };
                let c = colour(a.1 + (b.1 - a.1) * f, scale);
                let x = (x % loop_px).min(width - 1);
                for y in top..y1 {
                    rgb[(y * width + x) * 3..(y * width + x) * 3 + 3].copy_from_slice(&c);
                }
            }
        }
    }
    (width, height, rgb, scale)
}

/// An RGB picture as PNG (no filter; zlib by flate2).
pub fn write_png(path: &Path, w: usize, h: usize, rgb: &[u8]) -> Result<()> {
    fn crc32(data: &[u8]) -> u32 {
        let mut c = 0xffff_ffffu32;
        for &b in data {
            c ^= b as u32;
            for _ in 0..8 {
                c = if c & 1 != 0 { 0xedb8_8320 ^ (c >> 1) } else { c >> 1 };
            }
        }
        !c
    }
    fn chunk(out: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]) {
        out.extend((data.len() as u32).to_be_bytes());
        let mut c = kind.to_vec();
        c.extend_from_slice(data);
        out.extend(&c);
        out.extend(crc32(&c).to_be_bytes());
    }
    let mut raw = Vec::with_capacity((w * 3 + 1) * h);
    for y in 0..h {
        raw.push(0);
        raw.extend_from_slice(&rgb[y * w * 3..(y + 1) * w * 3]);
    }
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    z.write_all(&raw)?;
    let idat = z.finish()?;
    let mut out = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut ihdr = Vec::new();
    ihdr.extend((w as u32).to_be_bytes());
    ihdr.extend((h as u32).to_be_bytes());
    ihdr.extend([8, 2, 0, 0, 0]);
    chunk(&mut out, b"IHDR", &ihdr);
    chunk(&mut out, b"IDAT", &idat);
    chunk(&mut out, b"IEND", &[]);
    std::fs::write(path, out).with_context(|| format!("{}", path.display()))
}

// ---- the command line

/// The recording a command is about: --raw FILE, else the printer's last.
fn raw_of(m: Option<&Machine>, args: &[String]) -> Result<PathBuf> {
    if let Some(i) = args.iter().position(|a| a == "--raw") {
        return args.get(i + 1).map(PathBuf::from).ok_or_else(|| anyhow!("--raw FILE"));
    }
    m.and_then(last).ok_or_else(|| anyhow!("nothing recorded yet: plastic ID start"))
}

fn opt<'a>(args: &'a [String], name: &str) -> Option<&'a str> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).map(String::as_str)
}

fn stats(layers: &[Layer]) -> Value {
    let dev: Vec<f64> = layers.iter().flat_map(|l| &l.verts).filter(|v| v.flags & V_OUTER != 0).map(|v| v.outward_um() as f64).collect();
    let rms = (dev.iter().map(|d| d * d).sum::<f64>() / dev.len().max(1) as f64).sqrt() + 0.0; // (an empty sum is -0)
    let peak = dev.iter().fold(0.0f64, |m, d| m.max(d.abs()));
    json!({"outer_vertices": dev.len(), "outward_rms_um": (rms * 100.0).round() / 100.0, "outward_peak_um": (peak * 100.0).round() / 100.0})
}

pub fn cli(m: Option<&Machine>, args: &[String]) -> Result<Value> {
    let need = || m.ok_or_else(|| anyhow!("which printer?"));
    match args.first().map(String::as_str) {
        Some("start") => match args.get(1) {
            Some(f) => Ok(json!({"recording": true, "path": start(need()?, Some(Path::new(f)))?})),
            None => {
                let m = need()?;
                let (p, gone) = start_kept(m)?;
                Ok(json!({"recording": true, "path": p, "deleted": gone, "keep": keep(m)}))
            }
        },
        Some("keep") => {
            let m = need()?;
            if let Some(n) = args.get(1) {
                let mut mm = Machine::open(&m.id)?;
                mm.set_settings(&json!({"plastic_keep": n}))?;
                let gone = prune(&mm, keep(&mm), status(&mm).ok().and_then(|s| s["path"].as_str().map(PathBuf::from)).as_deref());
                return Ok(json!({"keep": keep(&mm), "deleted": gone}));
            }
            Ok(json!({"keep": keep(m), "recordings": recordings(m).len()}))
        }
        Some("stop") => {
            let Some(p) = stop(need()?)? else { bail!("it was not recording") };
            Ok(json!({"stopped": true, "path": p}))
        }
        Some("status") | None => status(need()?),
        Some("export") => {
            let out =
                args.get(1).filter(|a| !a.starts_with("--")).map(PathBuf::from).ok_or_else(|| anyhow!("export FILE.ply|.stl|.3mf"))?;
            let raw = raw_of(m, args)?;
            let (h, layers, counts) = model(&raw)?;
            if layers.is_empty() {
                bail!("{}: nothing printed in this recording yet ({} records)", raw.display(), counts.records);
            }
            let mut shape = Shape::default();
            if let Some(t) = opt(args, "--tier") {
                shape.tier = t.parse::<u8>().ok().filter(|t| *t <= 2).ok_or_else(|| anyhow!("--tier 0, 1 or 2"))?;
            }
            if let Some(x) = opt(args, "--exaggerate") {
                shape.exaggerate =
                    x.parse::<f64>().ok().filter(|x| *x >= 1.0 && *x <= 1000.0).ok_or_else(|| anyhow!("--exaggerate N (1-1000)"))?;
            }
            if let Some(s) = opt(args, "--scale") {
                shape.scale_um = s.parse::<f64>().ok().filter(|x| *x > 0.0).ok_or_else(|| anyhow!("--scale UM"))?;
            }
            if let Some(l) = opt(args, "--layers") {
                let (a, b) = l.split_once('-').unwrap_or((l, l));
                shape.layers = (a.parse().unwrap_or(1), if b.is_empty() { usize::MAX } else { b.parse().unwrap_or(usize::MAX) });
            }
            shape.outer_only = args.iter().any(|a| a == "--outer");
            let mesh = mesh(&layers, &shape);
            let ext = out.extension().and_then(|e| e.to_str()).unwrap_or("").to_ascii_lowercase();
            let scale = match ext.as_str() {
                "ply" => Some(write_ply(&out, &mesh, &shape)?),
                "stl" => {
                    write_stl(&out, &mesh)?;
                    None
                }
                "3mf" => Some(write_3mf(&out, &mesh, &shape)?),
                _ => bail!("export: a .ply, .stl or .3mf file, not {}", out.display()),
            };
            // (plastic.bin too, when nothing else writes it)
            let bin = bin_path(&raw);
            if !bin.exists() {
                let mut f = BufWriter::new(std::fs::File::create(&bin)?);
                f.write_all(&bin_header(&h))?;
                for l in &layers {
                    for v in &l.verts {
                        f.write_all(&v.bytes())?;
                    }
                }
            }
            Ok(json!({
                "path": out, "from": raw, "layers": layers.len(), "vertices": mesh.pos.len(), "triangles": mesh.tris.len(),
                "tier": shape.tier, "exaggerate": shape.exaggerate, "colour_scale_um": scale,
                "records": counts.records, "e_from_history_pct": (counts.e_hist as f64 / counts.records.max(1) as f64 * 1e4).round() / 100.0,
                "e_late": counts.e_late, "e_from_count": counts.e_count, "deviation": stats(&layers),
                "note": "simulated: as accurate as the printer's resonance profile",
            }))
        }
        Some("ringing") => {
            let raw = raw_of(m, args)?;
            let (h, recs) = read_raw(&raw)?;
            let (_, layers, _) = model(&raw)?;
            let rings = ringing(&h, &recs, &layers);
            let bands: Vec<(usize, usize)> = match opt(args, "--bands") {
                Some(list) => list
                    .split(',')
                    .map(|r| {
                        let (a, b) = r.split_once('-').unwrap_or((r, r));
                        Ok((a.trim().parse()?, b.trim().parse()?))
                    })
                    .collect::<Result<_, std::num::ParseIntError>>()
                    .map_err(|_| anyhow!("--bands A-B,C-D,... (layers, from 1)"))?,
                None => {
                    let band = opt(args, "--band").and_then(|b| b.parse().ok()).unwrap_or(10usize).max(1);
                    (0..layers.len().div_ceil(band)).map(|k| (k * band + 1, (k + 1) * band)).collect()
                }
            };
            let mut s = ringing_summary(&h, &rings, &bands);
            s["from"] = json!(raw);
            s["deviation"] = stats(&layers);
            Ok(s)
        }
        Some("wall") => {
            let out = args.get(1).filter(|a| !a.starts_with("--")).map(PathBuf::from).ok_or_else(|| anyhow!("wall FILE.png"))?;
            let raw = raw_of(m, args)?;
            let (_, layers, _) = model(&raw)?;
            let px = opt(args, "--px-per-mm").and_then(|p| p.parse().ok()).unwrap_or(10.0f64).clamp(1.0, 100.0);
            let scale = opt(args, "--scale").and_then(|s| s.parse().ok()).unwrap_or(0.0);
            let (w, hgt, rgb, scale) = unrolled(&layers, px, scale);
            write_png(&out, w, hgt, &rgb)?;
            Ok(json!({"path": out, "width": w, "height": hgt, "px_per_mm": px, "colour_scale_um": scale, "layers": layers.len()}))
        }
        Some(other) => {
            bail!(
                "plastic ID start [FILE] | stop | status | keep [N] | export FILE.ply|.stl|.3mf | ringing | wall FILE.png: not \"{other}\""
            )
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn header() -> Header {
        Header {
            version: 1,
            corexy: true,
            e_spm: 100.0,
            t0: 0,
            modes: [vec![Mode { hz: 52.0, damping: 0.07, drive: [1.0, 0.0] }], vec![Mode { hz: 43.0, damping: 0.07, drive: [0.0, 1.0] }]],
        }
    }

    /// A square loop (side `a` around `c`) at height z, 100 mm/s, laying 0.033 mm of filament a mm, with a deviation from `dev`.
    fn square(recs: &mut Vec<Rec>, c: f32, a: f32, z: f32, dev: &dyn Fn(u32, usize, f32) -> [f32; 2]) {
        let mut ms = recs.last().map(|r| r.ms + 1).unwrap_or(0);
        let mut e = recs.last().map(|r| r.e).unwrap_or(0) as f64;
        let corners = [(c - a, c - a), (c + a, c - a), (c + a, c + a), (c - a, c + a), (c - a, c - a)];
        recs.push(Rec { ms, u: [corners[0].0, corners[0].1, z], e: e as i32, ..Default::default() });
        for side in 0..4 {
            let (p, q) = (corners[side], corners[side + 1]);
            let n = (2.0 * a / 0.1).round() as u32;
            for k in 1..=n {
                ms += 1;
                e += 0.1 * 0.033 * 100.0;
                let f = k as f32 / n as f32;
                recs.push(Rec {
                    ms,
                    u: [p.0 + (q.0 - p.0) * f, p.1 + (q.1 - p.1) * f, z],
                    d: dev(k, side, f),
                    e: e as i32,
                    flags: PL_E_HIST | PL_XY_HIST,
                    ..Default::default()
                });
            }
        }
        // a travel, standing
        for _ in 0..5 {
            ms += 1;
            let l = *recs.last().unwrap();
            recs.push(Rec { ms, ..l });
        }
    }

    fn tower(layers: usize, dev: &dyn Fn(u32, usize, f32) -> [f32; 2]) -> Vec<Rec> {
        let mut recs = Vec::new();
        for l in 0..layers {
            let z = 0.2 * (l + 1) as f32;
            square(&mut recs, 50.0, 10.0, z, dev);
            square(&mut recs, 50.0, 9.55, z, &|_, _, _| [0.0, 0.0]);
        }
        recs
    }

    fn build(recs: &[Rec]) -> (Vec<Layer>, Counts) {
        let mut b = Builder::new(&header());
        let mut layers = Vec::new();
        for r in recs {
            layers.extend(b.feed(r));
        }
        layers.extend(b.finish());
        (layers, b.counts)
    }

    #[test]
    fn records_and_headers_go_through_bytes_unchanged() {
        let h = header();
        let h2 = Header::parse(&h.bytes()).unwrap();
        assert_eq!(h2.modes, h.modes);
        assert_eq!(h2.e_spm, 100.0);
        let r = Rec { ms: 7, u: [1.5, 2.5, 0.2], d: [0.001, -0.002], e: -5, hotend: 220.5, fan: 3, flags: 5 };
        assert_eq!(Rec::parse(&r.bytes()), r);
        let v = Vertex { ms: 9, x: 1.0, y: 2.0, z: 0.4, en_um: 12.3, et_um: -4.5, nang: 1.25, w: 0.45, h: 0.2, level: 2, flags: V_OUTER };
        let v2 = Vertex::parse(&v.bytes());
        assert!((v2.en_um - 12.3).abs() < 0.06 && (v2.nang - 1.25).abs() < 1e-4 && v2.flags == V_OUTER && v2.level == 2);
    }

    #[test]
    fn layers_widths_and_outer_walls_of_a_two_wall_tower() {
        let (layers, counts) = build(&tower(3, &|_, _, _| [0.0, 0.0]));
        assert_eq!(layers.len(), 3);
        assert_eq!(counts.strands, 6);
        assert!((layers[1].h - 0.2).abs() < 1e-4, "{}", layers[1].h);
        for l in &layers {
            // the outer loop's vertices outer, outward to the right (it goes round anticlockwise: the outside is right)
            let out_loop = |v: &&Vertex| (v.x - 50.0).abs() > 9.8 || (v.y - 50.0).abs() > 9.8;
            assert!(l.verts.iter().all(|v| v.flags & V_OUTER != 0), "{:?}", l.verts);
            assert!(l.verts.iter().filter(out_loop).all(|v| v.flags & (V_OUT_RIGHT | V_BOTH) != 0));
            // the inner loop's: the hollow inside is open too (a two-wall tower has no infill) - outward to the left
            assert!(l.verts.iter().filter(|v| !out_loop(v)).all(|v| v.flags & V_OUT_RIGHT == 0));
            // width from the filament: 0.033 mm a mm * 2.405 / 0.2
            let w = l.verts[0].w as f64;
            assert!((w - 0.033 * FILAMENT_AREA / 0.2).abs() < 0.02, "{w}");
        }
    }

    #[test]
    fn a_strand_without_ringing_stays_its_corners() {
        let (layers, counts) = build(&tower(1, &|_, _, _| [0.0, 0.0]));
        // each loop: its 4 corners and its end (the start is the end): 5 vertices, all tier 0
        assert_eq!(counts.verts, [10, 0, 0], "{:?}", layers[0].verts);
        assert_eq!(layers[0].verts.len(), 10);
    }

    #[test]
    fn ringing_gets_detail_and_is_measured_at_its_frequency() {
        // after each corner a 43 Hz ring of 30 um across the wall, decaying with damping 0.07
        let ring = |k: u32, side: usize, _f: f32| {
            let t = k as f64 / 1000.0;
            let w = std::f64::consts::TAU * 43.0;
            let a = (0.03 * (-0.07 * w * t).exp() * (w * t).sin()) as f32;
            // sides 0 and 2 run along X: they ring in Y
            if side.is_multiple_of(2) {
                [0.0, a]
            } else {
                [a, 0.0]
            }
        };
        let recs = tower(4, &ring);
        let (layers, counts) = build(&recs);
        assert!(counts.verts[1] > 50 && counts.verts[2] > 50, "{:?}", counts.verts);
        let rings = ringing(&header(), &recs, &layers);
        assert!(rings.len() >= 8, "{}", rings.len());
        for r in &rings {
            assert!((r.hz - 43.0).abs() < 0.5, "{r:?}");
            assert!((r.peak_um - 26.0).abs() < 5.0, "{r:?}");
            assert!((r.wavelength_mm - 100.0 / 43.0).abs() < 0.05, "{r:?}");
        }
        let s = ringing_summary(&header(), &rings, &[(1, 2), (3, 4)]);
        assert_eq!(s["walls_along_x"]["profile_hz"], json!(43.0));
        // e-fold 1 / (0.07 * 2 pi 43) = 52.9 ms
        let d = s["walls_along_x"]["decay_ms"].as_f64().unwrap();
        assert!((d - 52.9).abs() < 3.0, "{s}");
    }

    #[test]
    fn exaggeration_moves_only_across_the_path() {
        let v = Vertex { x: 10.0, y: 5.0, en_um: 20.0, et_um: 0.0, nang: std::f32::consts::FRAC_PI_2, ..Default::default() };
        let p1 = v.true_xy(1.0);
        let p10 = v.true_xy(10.0);
        assert!((p1[0] - 10.0).abs() < 1e-6 && (p1[1] - 5.02).abs() < 1e-6, "{p1:?}");
        assert!((p10[0] - 10.0).abs() < 1e-6 && (p10[1] - 5.2).abs() < 1e-6, "{p10:?}");
    }

    #[test]
    fn exports_are_whole_and_readable() {
        let recs = tower(2, &|k, _, _| [0.0, 0.01 * ((k as f32) * 0.3).sin()]);
        let (layers, _) = build(&recs);
        let m = mesh(&layers, &Shape::default());
        assert!(!m.tris.is_empty());
        assert!(m.tris.iter().all(|t| t.iter().all(|&i| (i as usize) < m.pos.len())));
        let dir = std::env::temp_dir().join(format!("scribbler-plastic-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let ply = dir.join("t.ply");
        write_ply(&ply, &m, &Shape::default()).unwrap();
        let b = std::fs::read(&ply).unwrap();
        let end = b.windows(11).position(|w| w == b"end_header\n").unwrap() + 11;
        assert_eq!(b.len() - end, m.pos.len() * 19 + m.tris.len() * 13);
        let stl = dir.join("t.stl");
        write_stl(&stl, &m).unwrap();
        assert_eq!(std::fs::metadata(&stl).unwrap().len() as usize, 84 + 50 * m.tris.len());
        let tmf = dir.join("t.3mf");
        write_3mf(&tmf, &m, &Shape::default()).unwrap();
        let mut z = zip::ZipArchive::new(std::fs::File::open(&tmf).unwrap()).unwrap();
        let mut model = String::new();
        z.by_name("3D/3dmodel.model").unwrap().read_to_string(&mut model).unwrap();
        assert_eq!(model.matches("<triangle ").count(), m.tris.len());
        let (w, h, rgb, _) = unrolled(&layers, 10.0, 0.0);
        write_png(&dir.join("w.png"), w, h, &rgb).unwrap();
        // (a layer as tall as it is: 0.2 mm at 10 px a mm; as wide as the outside's whole loop)
        assert_eq!(h, layers.iter().map(|l| (l.h as f64 * 10.0).round() as usize).sum::<usize>());
        let (lo, hi) = layers[1].verts.iter().fold((f32::MAX, f32::MIN), |(a, b), v| (a.min(v.x), b.max(v.x)));
        assert!((w as f32 - 4.0 * (hi - lo) * 10.0).abs() < 4.0 * 10.0, "{w} for a side of {}", hi - lo);
        assert_eq!(rgb.len(), w * h * 3);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_oldest_recordings_go_and_the_one_recording_stays() {
        let dir = std::env::temp_dir().join(format!("scribbler-plastic-keep-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        for s in [100, 20, 300, 4000, 50] {
            std::fs::write(dir.join(format!("plastic-{s}.raw")), b"r").unwrap();
            std::fs::write(dir.join(format!("plastic-{s}.bin")), b"b").unwrap();
        }
        std::fs::write(dir.join("other.raw"), b"x").unwrap();
        // (by the seconds in the name, not as text: 20 and 50 are the oldest)
        let names = |v: Vec<PathBuf>| v.iter().map(|p| p.file_name().unwrap().to_string_lossy().to_string()).collect::<Vec<_>>();
        assert_eq!(
            names(recordings_in(&dir)),
            ["plastic-20.raw", "plastic-50.raw", "plastic-100.raw", "plastic-300.raw", "plastic-4000.raw"]
        );
        assert!(prune_in(&dir, 0, None).is_empty(), "0 keeps all");
        let gone = prune_in(&dir, 3, Some(&dir.join("plastic-20.raw")));
        assert_eq!(gone, ["plastic-50.raw"], "the one recording now is never deleted");
        assert!(!dir.join("plastic-50.bin").exists() && dir.join("plastic-20.bin").exists() && dir.join("other.raw").exists());
        assert_eq!(said_gone(&gone, 3), "; deleted the oldest recording (keeping 3): plastic-50.raw");
        assert_eq!(prune_in(&dir, 1, None).len(), 3);
        assert_eq!(names(recordings_in(&dir)), ["plastic-4000.raw"]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_window_reads_the_wall_from_the_model_s_vertices() {
        let (layers, _) = build(&tower(3, &|k, _, _| [0.0, 0.01 * ((k as f32) * 0.3).sin()]));
        let flat: Vec<Vertex> = layers.iter().flat_map(|l| l.verts.clone()).collect();
        let again = layers_of(&flat);
        assert_eq!(again.len(), layers.len());
        assert!(again.iter().zip(&layers).all(|(a, b)| a.verts == b.verts && a.z == b.z));
        let w = wall_json(&again);
        let rows = w["layers"].as_array().unwrap();
        assert_eq!(rows.len(), 3);
        // (the outside loop of a 20 mm square: 80 mm round, each point joined but at the start)
        let round = rows[1]["round"].as_f64().unwrap();
        assert!((round - 80.0).abs() < 2.0, "{round}");
        assert!(rows[1]["pts"].as_array().unwrap().iter().all(|p| p[0].as_f64().unwrap() < round + 1e-6));
        assert!(w["scale_um"].as_f64().unwrap() > 1.0 && w["deviation"]["outer_vertices"].as_u64().unwrap() > 0);
    }

    #[test]
    fn the_follower_writes_what_the_whole_model_does() {
        let recs = tower(3, &|k, _, _| [0.0, 0.005 * ((k as f32) * 0.2).sin()]);
        let dir = std::env::temp_dir().join(format!("scribbler-plastic-follow-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let raw = dir.join("p.raw");
        let mut bytes = header().bytes();
        let half = recs.len() / 2;
        bytes.extend(recs[..half].iter().flat_map(Rec::bytes));
        bytes.extend(&recs[half].bytes()[..10]); // (a record half written)
        std::fs::write(&raw, &bytes).unwrap();
        let mut f = Follower::new(&raw);
        f.step(false).unwrap();
        let mut bytes = header().bytes();
        bytes.extend(recs.iter().flat_map(Rec::bytes));
        std::fs::write(&raw, &bytes).unwrap();
        f.step(true).unwrap();
        let mut r = Reader::new(&bin_path(&raw));
        r.poll().unwrap();
        let (_, layers, _) = model(&raw).unwrap();
        let whole: Vec<Vertex> = layers.iter().flat_map(|l| l.verts.iter().map(|v| Vertex::parse(&v.bytes()))).collect();
        assert_eq!(r.verts, whole);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn dominant_frequency_of_a_decaying_ring() {
        let sig: Vec<f64> =
            (0..150).map(|i| (-(i as f64) / 44.0).exp() * (std::f64::consts::TAU * 52.0 * i as f64 / 1000.0).sin()).collect();
        let f = dominant_hz(&sig).unwrap();
        assert!((f - 52.0).abs() < 0.5, "{f}");
    }
}
