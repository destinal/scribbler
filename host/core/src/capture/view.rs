//! A capture for the window's timeline (gui/capture.h through the FFI): its tracks loaded once, and
//! a window of them for a time range at the resolution the view can show.
//!
//! Tracks: per chip its line's bytes each way and the Klipper messages in them (from messages.txt,
//! which the export writes), then its pins (edges), the drivers' datagrams and converter readings
//! (values), and the marks.

use super::events::Ev;
use super::export::{self, Capture};
use anyhow::Result;
use serde_json::{json, Value};
use std::collections::BTreeMap;
use std::path::Path;

/// One track: its changes (time ns since the start, value).
pub struct Track {
    pub chip: String,
    pub name: String,
    /// "wire" (0, 1, 2 = not driven), "bytes" (a byte each), "value" (a number)
    pub kind: &'static str,
    pub how: &'static str,
    pub group: String,
    pub changes: Vec<(i64, f64)>,
}

/// A decoded message: time (its block's last byte), chip, from the chip, text.
pub struct Message {
    pub t: i64,
    pub chip: String,
    pub from_chip: bool,
    pub text: String,
}

pub struct Loaded {
    pub tracks: Vec<Track>,
    pub messages: Vec<Message>,
    pub marks: Vec<(i64, String)>,
    pub t_end: i64,
}

#[derive(PartialEq, Eq, PartialOrd, Ord, Clone, Copy)]
enum Key {
    Line(bool),
    Pin(u32),
    Tmc(u32),
    Adc(u32),
}

/// Reads a capture's events and messages (messages.txt is written first where it is not there yet).
pub fn load(dir: &Path) -> Result<Loaded> {
    let mut cap = Capture::open(dir)?;
    if !dir.join("messages.txt").is_file() {
        export::messages(&mut cap, (0, i64::MAX))?;
    }
    let mut by: BTreeMap<(usize, Key), Vec<(i64, f64)>> = BTreeMap::new();
    let mut marks = Vec::new();
    let mut t_end = 0;
    for (t, i, ev) in cap.events()? {
        t_end = t_end.max(t);
        match ev {
            Ev::Out { pin, level } | Ev::In { pin, level } | Ev::Start { pin, level } => {
                by.entry((i, Key::Pin(pin))).or_default().push((t, f64::from(level)))
            }
            Ev::Line { from_chip, bytes } => {
                let v = by.entry((i, Key::Line(from_chip))).or_default();
                v.extend(bytes.iter().map(|&b| (t, f64::from(b))));
            }
            Ev::Tmc { driver, bytes, .. } if bytes.len() >= 7 => {
                let reg = bytes[2] & 0x7f;
                let val = u32::from_be_bytes([bytes[3], bytes[4], bytes[5], bytes[6]]);
                by.entry((i, Key::Tmc(driver))).or_default().push((t, f64::from(reg) * 4294967296.0 + f64::from(val)));
            }
            Ev::Tmc { .. } => {}
            Ev::Adc { channel, value } => by.entry((i, Key::Adc(channel))).or_default().push((t, value as f64)),
            Ev::Mark(text) => marks.push((t, text)),
        }
    }
    let names: BTreeMap<(String, u64), (String, String)> = cap.info["signals"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|s| {
            let names: Vec<&str> = s["names"].as_array()?.iter().filter_map(Value::as_str).collect();
            let label =
                if names.is_empty() { s["pin"].as_str()?.to_string() } else { format!("{} ({})", names.join(" / "), s["pin"].as_str()?) };
            Some(((s["chip"].as_str()?.to_string(), s["number"].as_u64()?), (label, s["group"].as_str().unwrap_or("other").to_string())))
        })
        .collect();
    let mut tracks = Vec::new();
    for ((i, key), changes) in by {
        let c = &cap.chips[i];
        let (name, kind, how, group) = match key {
            Key::Line(from) => {
                (if from { "line from the chip" } else { "line to the chip" }.to_string(), "bytes", "byte", "line".to_string())
            }
            Key::Pin(n) => {
                let (label, group) =
                    names.get(&(c.name.clone(), u64::from(n))).cloned().unwrap_or_else(|| (export::pin_name(&c.family, n), "other".into()));
                (label, "wire", "edge", group)
            }
            Key::Tmc(d) => (format!("driver {d}: register, value"), "value", "transaction", "drivers".to_string()),
            Key::Adc(ch) => (format!("ADC input {ch}"), "value", "value", "adc".to_string()),
        };
        tracks.push(Track { chip: c.name.clone(), name, kind, how, group, changes });
    }
    let mut messages = Vec::new();
    for l in std::fs::read_to_string(dir.join("messages.txt")).unwrap_or_default().lines() {
        if l.starts_with('#') {
            continue;
        }
        let mut f = l.split_whitespace();
        let (Some(t), Some(chip), Some(arrow)) = (f.next(), f.next(), f.next()) else { continue };
        let Ok(t) = t.parse::<f64>() else { continue };
        if arrow != "->" && arrow != "<-" {
            continue;
        }
        let rest: Vec<&str> = f.skip_while(|w| w.starts_with("seq=")).collect();
        messages.push(Message { t: (t * 1e9).round() as i64, chip: chip.to_string(), from_chip: arrow == "<-", text: rest.join(" ") });
    }
    Ok(Loaded { tracks, messages, marks, t_end })
}

/// What lies between `from` and `to` (ns) for a view `buckets` wide: per track its points, and where
/// it changes more often than a bucket can show, the busy stretches; the messages there (at most `max_msgs`).
pub fn window(l: &Loaded, from: i64, to: i64, buckets: u32, max_msgs: usize) -> Value {
    let span = (to - from).max(1);
    let buckets = i64::from(buckets.max(1));
    let tracks: Vec<Value> = l
        .tracks
        .iter()
        .map(|tr| {
            let start = tr.changes.partition_point(|c| c.0 < from);
            let before = start.checked_sub(1).map(|k| tr.changes[k].1);
            let mut points: Vec<Value> = Vec::new();
            let mut busy: Vec<Value> = Vec::new();
            let mut k = start;
            while k < tr.changes.len() && tr.changes[k].0 <= to {
                let b = (tr.changes[k].0 - from) * buckets / span;
                let mut e = k;
                while e + 1 < tr.changes.len() && tr.changes[e + 1].0 <= to && (tr.changes[e + 1].0 - from) * buckets / span == b {
                    e += 1;
                }
                if e - k >= 2 || (tr.kind == "bytes" && e > k) {
                    busy.push(json!([tr.changes[k].0, tr.changes[e].0, e - k + 1]));
                    points.push(json!([tr.changes[e].0, tr.changes[e].1]));
                } else {
                    for c in &tr.changes[k..=e] {
                        points.push(json!([c.0, c.1]));
                    }
                }
                k = e + 1;
            }
            json!({"chip": tr.chip, "name": tr.name, "kind": tr.kind, "how": tr.how, "group": tr.group,
                   "before": before, "points": points, "busy": busy, "total": tr.changes.len()})
        })
        .collect();
    let a = l.messages.partition_point(|m| m.t < from);
    let msgs: Vec<Value> = l.messages[a..]
        .iter()
        .take_while(|m| m.t <= to)
        .take(max_msgs)
        .map(|m| json!([m.t, m.chip, if m.from_chip { "<-" } else { "->" }, m.text]))
        .collect();
    let n_msgs = l.messages[a..].iter().take_while(|m| m.t <= to).count();
    let marks: Vec<Value> = l.marks.iter().filter(|m| m.0 >= from && m.0 <= to).map(|m| json!([m.0, m.1])).collect();
    json!({"from": from, "to": to, "t_end": l.t_end, "tracks": tracks, "messages": msgs, "messages_in_range": n_msgs, "marks": marks})
}
