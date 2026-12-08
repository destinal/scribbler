//! The chips' event files (`events/<chip>.evt`, written by qemu/hw/arm/scribbler_capture.c.inc):
//! reading them, putting each in time order, and merging them into one stream by time.
//!
//! A file is chunks: "SCK1", the chunk's length (u32 LE), the shared time of its first event
//! (i64 LE, ns), then records: the time since the record before (zigzag varint, ns; the first
//! record of a chunk since the chunk's time), a tag byte, then by tag:
//! - 1 OUT, 2 IN: pin (varint: port * 16 + number), level (byte: 0, 1, 2 = not driven)
//! - 3 LINE: direction (byte: 0 to the chip, 1 from it), count (varint), the bytes
//! - 4 TMC: driver (varint), direction (byte: 0 the chip's datagram, 1 the answer), count (varint), the bytes
//! - 5 ADC: channel (varint), value (varint)
//! - 6 MARK: count (varint), the text
//! - 7 START: pin (varint), level (byte) - each selected pin's level as the capture began
//!
//! A simulated chip's edges carry its engine's own time, which can be a little earlier than an
//! event recorded before them: `Ordered` puts a file's events in order within a window.

use anyhow::{Context, Result};
use std::cmp::{Ordering, Reverse};
use std::collections::BinaryHeap;
use std::io::{BufReader, Read, Write};
use std::path::Path;

pub const TAG_OUT: u8 = 1;
pub const TAG_IN: u8 = 2;
pub const TAG_LINE: u8 = 3;
pub const TAG_TMC: u8 = 4;
pub const TAG_ADC: u8 = 5;
pub const TAG_MARK: u8 = 6;
pub const TAG_START: u8 = 7;

/// How far out of order a chip's own events can be (a simulated chip's engine is woken every 50 us
/// at most, each step at its own clock): ample.
pub const REORDER_NS: i64 = 5_000_000;

/// One recorded event.
#[derive(Clone, Debug, PartialEq)]
pub enum Ev {
    /// The chip drove a pin (level 2: let go).
    Out { pin: u32, level: u8 },
    /// The printer drove one of the chip's pins (level 2: let go).
    In { pin: u32, level: u8 },
    /// A selected pin's level as the capture began.
    Start { pin: u32, level: u8 },
    /// Bytes on Klipper's line.
    Line { from_chip: bool, bytes: Vec<u8> },
    /// A stepper driver's datagram (answer: the driver's reply).
    Tmc { driver: u32, answer: bool, bytes: Vec<u8> },
    /// A converter reading, as the firmware took it.
    Adc { channel: u32, value: u64 },
    /// A mark the host put in.
    Mark(String),
}

fn varint(d: &[u8], at: &mut usize) -> Option<u64> {
    let mut v = 0u64;
    for shift in (0..64).step_by(7) {
        let b = *d.get(*at)?;
        *at += 1;
        v |= u64::from(b & 0x7f) << shift;
        if b & 0x80 == 0 {
            return Some(v);
        }
    }
    None
}

fn blob(d: &[u8], at: &mut usize) -> Option<Vec<u8>> {
    let n = varint(d, at)? as usize;
    let b = d.get(*at..*at + n)?.to_vec();
    *at += n;
    Some(b)
}

/// One record at `at` of a chunk: (time since the one before, the event).
fn record(d: &[u8], at: &mut usize) -> Option<(i64, Ev)> {
    let z = varint(d, at)?;
    let dt = (z >> 1) as i64 ^ -((z & 1) as i64);
    let tag = *d.get(*at)?;
    *at += 1;
    let ev = match tag {
        TAG_OUT | TAG_IN | TAG_START => {
            let pin = varint(d, at)? as u32;
            let level = *d.get(*at)?;
            *at += 1;
            match tag {
                TAG_OUT => Ev::Out { pin, level },
                TAG_IN => Ev::In { pin, level },
                _ => Ev::Start { pin, level },
            }
        }
        TAG_LINE => {
            let dir = *d.get(*at)?;
            *at += 1;
            Ev::Line { from_chip: dir != 0, bytes: blob(d, at)? }
        }
        TAG_TMC => {
            let driver = varint(d, at)? as u32;
            let dir = *d.get(*at)?;
            *at += 1;
            Ev::Tmc { driver, answer: dir != 0, bytes: blob(d, at)? }
        }
        TAG_ADC => Ev::Adc { channel: varint(d, at)? as u32, value: varint(d, at)? },
        TAG_MARK => Ev::Mark(String::from_utf8_lossy(&blob(d, at)?).into_owned()),
        _ => return None,
    };
    Some((dt, ev))
}

/// A chip's event file, record by record in the file's order: (shared time, ns; the event).
pub struct EvFile {
    r: BufReader<std::fs::File>,
    chunk: Vec<u8>,
    at: usize,
    t: i64,
    /// The file ended inside a chunk or a record (a capture cut short): what was whole is read.
    pub torn: bool,
}

impl EvFile {
    pub fn open(path: &Path) -> Result<EvFile> {
        let f = std::fs::File::open(path).with_context(|| format!("{}", path.display()))?;
        Ok(EvFile { r: BufReader::with_capacity(1 << 20, f), chunk: Vec::new(), at: 0, t: 0, torn: false })
    }

    fn next_chunk(&mut self) -> Option<()> {
        let mut head = [0u8; 16];
        match self.r.read_exact(&mut head) {
            Ok(()) => {}
            Err(_) => return None,
        }
        if &head[..4] != b"SCK1" {
            self.torn = true;
            return None;
        }
        let len = u32::from_le_bytes(head[4..8].try_into().ok()?) as usize;
        self.t = i64::from_le_bytes(head[8..16].try_into().ok()?);
        self.chunk.resize(len, 0);
        if self.r.read_exact(&mut self.chunk).is_err() {
            self.torn = true;
            return None;
        }
        self.at = 0;
        Some(())
    }
}

impl Iterator for EvFile {
    type Item = (i64, Ev);

    fn next(&mut self) -> Option<(i64, Ev)> {
        while self.at >= self.chunk.len() {
            self.next_chunk()?;
        }
        match record(&self.chunk, &mut self.at) {
            Some((dt, ev)) => {
                self.t += dt;
                Some((self.t, ev))
            }
            None => {
                self.torn = true;
                self.at = self.chunk.len();
                self.next()
            }
        }
    }
}

/// An item ordered by (time, sequence) only.
pub struct Timed<T> {
    pub t: i64,
    pub seq: u64,
    pub v: T,
}

impl<T> PartialEq for Timed<T> {
    fn eq(&self, o: &Self) -> bool {
        (self.t, self.seq) == (o.t, o.seq)
    }
}
impl<T> Eq for Timed<T> {}
impl<T> PartialOrd for Timed<T> {
    fn partial_cmp(&self, o: &Self) -> Option<Ordering> {
        Some(self.cmp(o))
    }
}
impl<T> Ord for Timed<T> {
    fn cmp(&self, o: &Self) -> Ordering {
        (self.t, self.seq).cmp(&(o.t, o.seq))
    }
}

/// A chip's events in time order: what came out of order by less than `REORDER_NS` is put right
/// (events at the same time keep the file's order).
pub struct Ordered<I: Iterator<Item = (i64, Ev)>> {
    inner: I,
    heap: BinaryHeap<Reverse<Timed<Ev>>>,
    seq: u64,
    newest: i64,
    done: bool,
}

impl<I: Iterator<Item = (i64, Ev)>> Ordered<I> {
    pub fn new(inner: I) -> Self {
        Ordered { inner, heap: BinaryHeap::new(), seq: 0, newest: i64::MIN, done: false }
    }
}

impl<I: Iterator<Item = (i64, Ev)>> Iterator for Ordered<I> {
    type Item = (i64, Ev);

    fn next(&mut self) -> Option<(i64, Ev)> {
        loop {
            if let Some(Reverse(top)) = self.heap.peek() {
                if self.done || top.t < self.newest.saturating_sub(REORDER_NS) {
                    let Reverse(top) = self.heap.pop()?;
                    return Some((top.t, top.v));
                }
            } else if self.done {
                return None;
            }
            match self.inner.next() {
                Some((t, v)) => {
                    self.newest = self.newest.max(t);
                    self.seq += 1;
                    self.heap.push(Reverse(Timed { t, seq: self.seq, v }));
                }
                None => self.done = true,
            }
        }
    }
}

/// Several chips' ordered streams as one, by time: (time, the stream's index, the event).
pub struct Merge<I: Iterator<Item = (i64, Ev)>> {
    streams: Vec<I>,
    heap: BinaryHeap<Reverse<Timed<(usize, Ev)>>>,
}

impl<I: Iterator<Item = (i64, Ev)>> Merge<I> {
    pub fn new(mut streams: Vec<I>) -> Self {
        let mut heap = BinaryHeap::new();
        for (i, s) in streams.iter_mut().enumerate() {
            if let Some((t, v)) = s.next() {
                heap.push(Reverse(Timed { t, seq: i as u64, v: (i, v) }));
            }
        }
        Merge { streams, heap }
    }
}

impl<I: Iterator<Item = (i64, Ev)>> Iterator for Merge<I> {
    type Item = (i64, usize, Ev);

    fn next(&mut self) -> Option<(i64, usize, Ev)> {
        let Reverse(top) = self.heap.pop()?;
        let (i, ev) = top.v;
        if let Some((t, v)) = self.streams[i].next() {
            self.heap.push(Reverse(Timed { t, seq: i as u64, v: (i, v) }));
        }
        Some((top.t, i, ev))
    }
}

// ---- writing: the emulator's format, for tests and fixtures ----

fn put_varint(out: &mut Vec<u8>, mut v: u64) {
    while v >= 0x80 {
        out.push((v & 0x7f) as u8 | 0x80);
        v >>= 7;
    }
    out.push(v as u8);
}

/// Events as the emulator writes them, in chunks of at most `per_chunk` records.
pub fn encode(events: &[(i64, Ev)], per_chunk: usize) -> Vec<u8> {
    let mut out = Vec::new();
    for part in events.chunks(per_chunk.max(1)) {
        let base = part[0].0;
        let mut d = Vec::new();
        let mut prev = base;
        for (t, ev) in part {
            let dt = t - prev;
            prev = *t;
            put_varint(&mut d, ((dt << 1) ^ (dt >> 63)) as u64);
            match ev {
                Ev::Out { pin, level } | Ev::In { pin, level } | Ev::Start { pin, level } => {
                    d.push(match ev {
                        Ev::Out { .. } => TAG_OUT,
                        Ev::In { .. } => TAG_IN,
                        _ => TAG_START,
                    });
                    put_varint(&mut d, u64::from(*pin));
                    d.push(*level);
                }
                Ev::Line { from_chip, bytes } => {
                    d.push(TAG_LINE);
                    d.push(u8::from(*from_chip));
                    put_varint(&mut d, bytes.len() as u64);
                    d.extend_from_slice(bytes);
                }
                Ev::Tmc { driver, answer, bytes } => {
                    d.push(TAG_TMC);
                    put_varint(&mut d, u64::from(*driver));
                    d.push(u8::from(*answer));
                    put_varint(&mut d, bytes.len() as u64);
                    d.extend_from_slice(bytes);
                }
                Ev::Adc { channel, value } => {
                    d.push(TAG_ADC);
                    put_varint(&mut d, u64::from(*channel));
                    put_varint(&mut d, *value);
                }
                Ev::Mark(text) => {
                    d.push(TAG_MARK);
                    put_varint(&mut d, text.len() as u64);
                    d.extend_from_slice(text.as_bytes());
                }
            }
        }
        out.extend_from_slice(b"SCK1");
        out.extend_from_slice(&(d.len() as u32).to_le_bytes());
        out.extend_from_slice(&base.to_le_bytes());
        out.extend_from_slice(&d);
    }
    out
}

/// Writes `events` as an event file.
pub fn write_file(path: &Path, events: &[(i64, Ev)]) -> Result<()> {
    let mut f = std::fs::File::create(path)?;
    f.write_all(&encode(events, 1000))?;
    Ok(())
}
