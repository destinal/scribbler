//! A printer's configuration as it is now - read only (nothing in this program writes a printer's printer.cfg):
//! through adb while the printer runs, out of its storage while it is off (`current`), for the config check
//! (`netlist::lint`); a unified diff of two texts (`unified`); and the folders in which earlier versions of this
//! program, which did write there, kept the files as they were (`backups`).

use crate::adbfiles;
use crate::machine::Machine;
use anyhow::{bail, Context, Result};
use indexmap::IndexMap;
use serde_json::{json, Value};

/// How the configuration can be reached now.
#[derive(Debug, Clone, PartialEq)]
pub enum Via {
    /// the printer is on: through our adb, in this folder of the printer
    Adb(String),
    /// the printer is off: its storage
    Offline,
    /// neither: why
    No(String),
}

impl Via {
    pub fn name(&self) -> &'static str {
        match self {
            Via::Adb(_) => "adb",
            Via::Offline => "offline",
            Via::No(_) => "none",
        }
    }
}

pub fn via(m: &Machine) -> Via {
    if m.running() {
        let Some(dir) = adbfiles::places(m).into_iter().find(|(what, _)| what == "Klipper configuration").map(|(_, p)| p) else {
            return Via::No("the printer is on, and where its Klipper configuration lives on this board is unknown".into());
        };
        if m.meta["settings"]["adb"] != true && m.meta["settings"]["adb"].as_str().is_none_or(|s| s.is_empty()) {
            return Via::No("the printer is on and was made without adb, so its configuration cannot be read while it runs".into());
        }
        return Via::Adb(dir);
    }
    Via::Offline
}

/// The configuration's files (printer.cfg and the .cfg files beside it), as the printer has them now.
pub fn read(m: &Machine, via: &Via) -> Result<IndexMap<String, String>> {
    match via {
        Via::Adb(dir) => {
            let c = crate::adb::Connection::to(m).context("the printer's adb")?;
            let listing = adbfiles::list(&c, dir)?;
            let mut s = adbfiles::Sync::open(&c)?;
            let mut out = IndexMap::new();
            let mut names: Vec<String> = listing
                .entries
                .iter()
                .filter(|e| e.is_file() || e.is_link())
                .map(|e| e.name.clone())
                .filter(|n| n.ends_with(".cfg") && !n.strip_prefix("printer-").is_some_and(|r| r.starts_with(|c: char| c.is_ascii_digit())))
                .collect();
            names.sort_by_key(|n| n != "printer.cfg");
            for n in names {
                let mut buf = Vec::new();
                if s.recv(&adbfiles::join(dir, &n), &mut buf, &mut |_| true).is_ok() {
                    out.insert(n, String::from_utf8_lossy(&buf).to_string());
                } else {
                    s = adbfiles::Sync::open(&c)?;
                }
            }
            s.quit();
            if !out.contains_key("printer.cfg") {
                bail!("{dir}/printer.cfg is not on the printer");
            }
            Ok(out)
        }
        Via::Offline => {
            let (files, own) = m.read_config();
            if !own && m.config_last_seen().contains_key("printer.cfg") {
                // (it has run: a start read its configuration - the Creator 5 keeps it where this program does not read while it is off)
                bail!("this printer's configuration is not in the folder this program reads out of its storage while it is off; it can be read while the printer runs");
            }
            if !own {
                bail!("this printer has not been started yet, so it has no configuration of its own: start it once (until Klipper is ready), switch it off, and try again");
            }
            Ok(files)
        }
        Via::No(why) => bail!("{why}"),
    }
}

/// The printer's configuration as it is now, read only, and where it was read: through adb
/// while it runs, out of its storage while it is off; where neither can be done, as the last
/// start read it (or, for a printer never started, the firmware's).
pub fn current(m: &Machine) -> Result<(IndexMap<String, String>, String)> {
    let via = via(m);
    match read(m, &via) {
        Ok(f) => Ok((
            f,
            match via {
                Via::Adb(_) => "read from the running printer, through adb".to_string(),
                _ => "read from the printer's storage (it is off)".to_string(),
            },
        )),
        Err(e) => {
            let seen = m.config_last_seen();
            if seen.contains_key("printer.cfg") {
                return Ok((seen, format!("as the printer's last start read it (it cannot be read now: {e:#})")));
            }
            let (firmware, _) = m.read_config();
            if firmware.contains_key("printer.cfg") && !m.running() {
                return Ok((firmware, "the firmware's own configuration (this printer has not been started yet)".to_string()));
            }
            Err(e)
        }
    }
}

/// A text's lines, each with whether a line end follows it (all but, perhaps, the last).
fn lines_of(text: &str) -> Vec<(&str, bool)> {
    let mut out: Vec<(&str, bool)> = text.split('\n').map(|l| (l, true)).collect();
    match out.pop() {
        Some((last, _)) if !last.is_empty() => out.push((last, false)),
        _ => {}
    }
    out
}

/// The steps from one text to another: (' ' kept | '-' lost | '+' gained, the line, whether a
/// line end follows it). A longest common subsequence: configuration files are a few hundred
/// to a few thousand lines.
fn steps<'a>(before: &'a str, after: &'a str) -> Vec<(char, &'a str, bool)> {
    let (a, b) = (lines_of(before), lines_of(after));
    // (the common head and tail first: the table is of the middle only)
    let head = a.iter().zip(b.iter()).take_while(|(x, y)| x == y).count();
    let tail = a[head..].iter().rev().zip(b[head..].iter().rev()).take_while(|(x, y)| x == y).count();
    let (am, bm) = (&a[head..a.len() - tail], &b[head..b.len() - tail]);
    let (n, m) = (am.len(), bm.len());
    let mut l = vec![vec![0u32; m + 1]; n + 1];
    for i in (0..n).rev() {
        for j in (0..m).rev() {
            l[i][j] = if am[i] == bm[j] { l[i + 1][j + 1] + 1 } else { l[i + 1][j].max(l[i][j + 1]) };
        }
    }
    let mut out: Vec<(char, &str, bool)> = a[..head].iter().map(|(t, e)| (' ', *t, *e)).collect();
    let (mut i, mut j) = (0, 0);
    while i < n || j < m {
        if i < n && j < m && am[i] == bm[j] {
            out.push((' ', am[i].0, am[i].1));
            i += 1;
            j += 1;
        } else if i < n && (j == m || l[i + 1][j] >= l[i][j + 1]) {
            out.push(('-', am[i].0, am[i].1));
            i += 1;
        } else {
            out.push(('+', bm[j].0, bm[j].1));
            j += 1;
        }
    }
    out.extend(a[a.len() - tail..].iter().map(|(t, e)| (' ', *t, *e)));
    out
}

/// A unified diff of one file (three lines of context), as `patch -p1` and `git apply` read it.
pub fn unified(name: &str, before: &str, after: &str) -> String {
    const CONTEXT: usize = 3;
    let st = steps(before, after);
    let changed: Vec<usize> = st.iter().enumerate().filter(|(_, s)| s.0 != ' ').map(|(i, _)| i).collect();
    if changed.is_empty() {
        return String::new();
    }
    let mut out = format!("--- a/{name}\n+++ b/{name}\n");
    // line numbers (from 1) in the old and the new file of each step
    let mut at = Vec::with_capacity(st.len());
    let (mut o, mut n) = (1usize, 1usize);
    for s in &st {
        at.push((o, n));
        if s.0 != '+' {
            o += 1;
        }
        if s.0 != '-' {
            n += 1;
        }
    }
    let mut k = 0;
    while k < changed.len() {
        let first = changed[k].saturating_sub(CONTEXT);
        let mut last = changed[k];
        while k + 1 < changed.len() && changed[k + 1] <= last + 2 * CONTEXT + 1 {
            k += 1;
            last = changed[k];
        }
        k += 1;
        let end = (last + CONTEXT).min(st.len() - 1);
        let hunk = &st[first..=end];
        let olds = hunk.iter().filter(|s| s.0 != '+').count();
        let news = hunk.iter().filter(|s| s.0 != '-').count();
        let (o, n) = at[first];
        // (a side of no lines is named by the line before it)
        out.push_str(&format!("@@ -{},{olds} +{},{news} @@\n", if olds == 0 { o - 1 } else { o }, if news == 0 { n - 1 } else { n }));
        for (kind, text, ends) in hunk {
            out.push(*kind);
            out.push_str(text);
            out.push('\n');
            if !ends {
                out.push_str("\\ No newline at end of file\n");
            }
        }
    }
    out
}

/// The folder, in a printer's own folder on this computer, where earlier versions of this
/// program kept the configuration files as they were before each time they wrote printer.cfg
/// (each a folder named by its time). Only listed now: `backups`.
pub const BACKUPS: &str = "hw-backups";

/// The folders on this computer where earlier versions of this program kept a printer's
/// configuration files as they were before writing them, newest first: (stamp, files, what
/// was changed then, the folder). The original bytes are there for the user to put back by hand.
pub fn backups(m: &Machine) -> Vec<Value> {
    let mut out: Vec<Value> = std::fs::read_dir(m.dir.join(BACKUPS)).into_iter().flatten().flatten().filter(|e| e.path().is_dir()).map(|e| {
        let about = std::fs::read_to_string(e.path().join("about.json")).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()).unwrap_or(Value::Null);
        json!({"backup": e.file_name().to_string_lossy(), "files": about["files"], "changes": about["changes"], "via": about["via"], "folder": e.path().display().to_string()})
    }).collect();
    out.sort_by(|a, b| b["backup"].as_str().cmp(&a["backup"].as_str()));
    out
}
