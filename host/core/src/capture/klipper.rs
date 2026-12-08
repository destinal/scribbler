//! Klipper's message blocks on a captured line, each with the time of its first and last byte, and
//! the dictionary a chip gave out in its answers to `identify` (zlib'd JSON, in pieces).

use crate::proto::{crc16, unhex, Dictionary};
use serde_json::Value;
use std::collections::BTreeMap;
use std::io::Read;

/// One block: the times of its first and last byte (ns), its sequence number, its messages' bytes
/// (empty: an acknowledgement or a NAK).
#[derive(Clone, Debug, PartialEq)]
pub struct Block {
    pub t0: i64,
    pub t1: i64,
    pub seq: u8,
    pub payload: Vec<u8>,
}

/// Blocks out of one direction's bytes as they come.
#[derive(Default)]
pub struct Blocks {
    buf: Vec<(u8, i64)>,
    /// Bytes are being skipped to the next sync byte (0x7e), as Klipper does after a bad block.
    need_sync: bool,
    /// The bytes skipped since the last good block: (the first one's time, how many).
    run: Option<(i64, u64)>,
    /// Bytes that were not part of a whole block with a good check sum (noise, a cut start, a resync).
    pub skipped: u64,
    /// ... each run of them: (its first byte's time, ns; how many).
    pub skipped_at: Vec<(i64, u64)>,
}

impl Blocks {
    fn skip(&mut self, t: i64, n: u64) {
        self.run.get_or_insert((t, 0)).1 += n;
    }

    /// The run of skipped bytes ends (a good block, or the end of the capture).
    pub fn end(&mut self) {
        if let Some(r) = self.run.take() {
            self.skipped += r.1;
            self.skipped_at.push(r);
        }
    }

    /// The bytes `bytes` that came at `t`: the blocks they complete.
    pub fn push(&mut self, t: i64, bytes: &[u8]) -> Vec<Block> {
        self.buf.extend(bytes.iter().map(|&b| (b, t)));
        let mut out = Vec::new();
        let mut at = 0;
        while at < self.buf.len() {
            if self.need_sync {
                let (b, bt) = self.buf[at];
                self.skip(bt, 1);
                at += 1;
                self.need_sync = b != 0x7e;
                continue;
            }
            let n = self.buf[at].0 as usize;
            if !(5..=64).contains(&n) {
                self.need_sync = true;
                continue;
            }
            if self.buf.len() - at < n {
                break;
            }
            let blk: Vec<u8> = self.buf[at..at + n].iter().map(|x| x.0).collect();
            let ok =
                blk[n - 1] == 0x7e && blk[1] & 0xf0 == 0x10 && crc16(&blk[..n - 3]) == (u16::from(blk[n - 3]) << 8 | u16::from(blk[n - 2]));
            if !ok {
                self.need_sync = true;
                continue;
            }
            self.end();
            out.push(Block { t0: self.buf[at].1, t1: self.buf[at + n - 1].1, seq: blk[1] & 0x0f, payload: blk[2..n - 3].to_vec() });
            at += n;
        }
        self.buf.drain(..at);
        out
    }
}

/// The dictionary as a chip gives it out: identify_response offset=N data=... pieces, the last one empty.
#[derive(Default)]
pub struct Identify {
    parts: BTreeMap<u64, Vec<u8>>,
    pub ended: bool,
}

impl Identify {
    /// A block's payload from the chip: its identify_response pieces are kept.
    pub fn take(&mut self, payload: &[u8]) {
        thread_local! {
            static BARE: Dictionary = Dictionary::new(&Value::Null);
        }
        let msgs = BARE.with(|d| d.decode(payload));
        for m in msgs {
            let Some(rest) = m.strip_prefix("identify_response ") else { continue };
            let mut offset = None;
            let mut data = None;
            for f in rest.split_whitespace() {
                if let Some(v) = f.strip_prefix("offset=") {
                    offset = v.parse::<u64>().ok();
                } else if let Some(v) = f.strip_prefix("data=") {
                    data = unhex(v);
                }
            }
            if let (Some(o), Some(d)) = (offset, data) {
                if d.is_empty() {
                    self.ended = true;
                } else {
                    self.parts.insert(o, d);
                }
            }
        }
    }

    /// The dictionary, when the pieces from 0 on are whole and inflate to Klipper's JSON.
    pub fn dictionary(&self) -> Option<Value> {
        let mut all = Vec::new();
        for (&o, d) in &self.parts {
            if o as usize != all.len() {
                if (o as usize) < all.len() {
                    continue; // asked again: the same bytes
                }
                return None;
            }
            all.extend_from_slice(d);
        }
        let mut out = Vec::new();
        flate2::read::ZlibDecoder::new(&all[..]).read_to_end(&mut out).ok()?;
        let v: Value = serde_json::from_slice(&out).ok()?;
        v.get("commands").is_some().then_some(v)
    }
}

/// A field of a decoded message's text ("config_stepper oid=3 ... step_pulse_ticks=16"): its number.
pub fn field(msg: &str, name: &str) -> Option<i64> {
    msg.split_whitespace().find_map(|f| f.strip_prefix(name)?.strip_prefix('=')?.parse().ok())
}

/// A block as it goes on the wire (for tests): length, sequence, payload, check sum, sync.
pub fn frame(seq: u8, payload: &[u8]) -> Vec<u8> {
    let mut b = vec![(payload.len() + 5) as u8, 0x10 | (seq & 0x0f)];
    b.extend_from_slice(payload);
    let c = crc16(&b);
    b.extend_from_slice(&[(c >> 8) as u8, c as u8, 0x7e]);
    b
}

/// Klipper's variable-length integer (for tests and fixtures).
pub fn vlq(v: i64) -> Vec<u8> {
    let mut out = Vec::new();
    let v32 = v as i32;
    if !(-(1 << 26)..(3 << 26)).contains(&v32) {
        out.push(((v32 >> 28) & 0x7f) as u8 | 0x80);
    }
    if !(-(1 << 19)..(3 << 19)).contains(&v32) {
        out.push(((v32 >> 21) & 0x7f) as u8 | 0x80);
    }
    if !(-(1 << 12)..(3 << 12)).contains(&v32) {
        out.push(((v32 >> 14) & 0x7f) as u8 | 0x80);
    }
    if !(-(1 << 5)..(3 << 5)).contains(&v32) {
        out.push(((v32 >> 7) & 0x7f) as u8 | 0x80);
    }
    out.push((v32 & 0x7f) as u8);
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn blocks_come_whole_with_their_times_and_noise_is_skipped() {
        let mut b = Blocks::default();
        let one = frame(1, &[5, 1, 2]);
        let two = frame(2, &[]);
        let mut got = b.push(100, &[0x02, 0x7e]); // the end of a block the capture began within
        got.extend(b.push(200, &one[..3]));
        got.extend(b.push(300, &one[3..]));
        got.extend(b.push(400, &two));
        assert_eq!(got.len(), 2);
        assert_eq!(got[0], Block { t0: 200, t1: 300, seq: 1, payload: vec![5, 1, 2] });
        assert_eq!(got[1].payload, Vec::<u8>::new());
        assert_eq!(b.skipped, 2);
        // a bad check sum: the block is skipped, the next one found
        let mut bad = frame(3, &[7]);
        bad[3] ^= 1;
        let mut got = b.push(500, &bad);
        got.extend(b.push(600, &frame(4, &[8])));
        assert_eq!(got.len(), 1);
        assert_eq!(got[0].seq, 4);
        assert_eq!(b.skipped, 2 + 6);
        assert_eq!(b.skipped_at, vec![(100, 2), (500, 6)]);
    }

    #[test]
    fn the_dictionary_is_learnt_from_identify() {
        let dict = br#"{"commands": {"get_clock": 5}, "responses": {"clock clock=%u": 6}, "config": {"CLOCK_FREQ": 72000000}}"#;
        let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
        z.write_all(dict).unwrap();
        let zd = z.finish().unwrap();
        let mut id = Identify::default();
        let mut off = 0;
        for piece in zd.chunks(40).chain(std::iter::once(&[][..])) {
            let mut p = vec![0];
            p.extend(vlq(off as i64));
            p.push(piece.len() as u8);
            p.extend_from_slice(piece);
            id.take(&p);
            off += piece.len();
        }
        assert!(id.ended);
        let d = id.dictionary().expect("a dictionary");
        assert_eq!(d["commands"]["get_clock"], 5);
        assert_eq!(field("config_stepper oid=3 step_pulse_ticks=16", "step_pulse_ticks"), Some(16));
    }
}
