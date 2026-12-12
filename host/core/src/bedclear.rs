//! "Clear the bed": the printed part taken off the bed, for the whole printer - every window, a
//! window opened later, and the virtual webcam's pictures (webcam.rs, gui/camera.h) - not only the
//! window whose button was pressed. `scribbler clear-bed ID`, the window's "Clear the bed".
//!
//! Two marks, each read by whatever draws the bed:
//! - the run directory's `bed-cleared`: "STAMP OFFSET" - motion.log's length when the bed was
//!   cleared (STAMP: when, ms since 1970, so that each clear is told from the one before). A picture
//!   of the record (motion::Model) forgets the plastic laid before OFFSET; what is laid after it (the
//!   next print) shows. A start keeps motion.log from OFFSET on, and this mark goes (motion::kept).
//! - the printer folder's `plastic-cleared`: the simulated plastic's recording (plastic.rs `last`)
//!   that was on the bed; that recording is not drawn (gui/plastic.h) until another one starts.
//!   Kept across starts: the part stays off the bed.

use crate::machine::Machine;
use anyhow::{Context, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

/// In the run directory, beside motion.log.
pub const MARK: &str = "bed-cleared";
/// In the printer folder.
const PLASTIC_MARK: &str = "plastic-cleared";

/// Takes the printed part off the bed: from motion.log's end as it is now, and the simulated
/// plastic's last recording.
pub fn clear(m: &Machine) -> Result<Value> {
    let run = m.run_dir();
    std::fs::create_dir_all(&run).with_context(|| format!("cannot make {}", run.display()))?;
    let offset = std::fs::metadata(run.join("motion.log")).map(|f| f.len()).unwrap_or(0);
    let stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0);
    // (a stamp the same as the mark's before: one more, so that a reader still sees a new clear)
    let stamp = match motion_mark(&run) {
        Some((s, _)) if s >= stamp => s + 1,
        _ => stamp,
    };
    write(&run.join(MARK), &format!("{stamp} {offset}\n"))?;
    let recording = crate::plastic::last(m);
    match &recording {
        Some(r) => write(&m.dir.join(PLASTIC_MARK), &format!("{}\n", r.display()))?,
        None => {
            let _ = std::fs::remove_file(m.dir.join(PLASTIC_MARK));
        }
    }
    Ok(json!({"motion_offset": offset, "stamp": stamp, "recording": recording}))
}

/// Written whole (a reader never sees half of it): a file beside it, then renamed over it.
fn write(path: &Path, text: &str) -> Result<()> {
    let tmp = path.with_extension("new");
    std::fs::write(&tmp, text).with_context(|| format!("cannot write {}", tmp.display()))?;
    std::fs::rename(&tmp, path).with_context(|| format!("cannot write {}", path.display()))
}

/// The run's mark (`MARK` in `run`): its stamp and motion.log's length at the clear.
pub fn motion_mark(run: &Path) -> Option<(u64, u64)> {
    parse(&std::fs::read_to_string(run.join(MARK)).ok()?)
}

fn parse(text: &str) -> Option<(u64, u64)> {
    let mut w = text.split_whitespace().map(str::parse::<u64>);
    match (w.next(), w.next()) {
        (Some(Ok(stamp)), Some(Ok(offset))) => Some((stamp, offset)),
        _ => None,
    }
}

/// The simulated plastic's recording that was taken off the bed, if any.
pub fn plastic_cleared(m: &Machine) -> Option<PathBuf> {
    std::fs::read_to_string(m.dir.join(PLASTIC_MARK)).ok().map(|s| PathBuf::from(s.trim())).filter(|p| !p.as_os_str().is_empty())
}

/// For the CLI: what was done, in words.
pub fn cli(m: &Machine) -> Result<String> {
    clear(m)?;
    Ok(format!("{}: the bed is clear - its windows and webcams show it empty; the next print shows on it", m.id))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn marks_read_back() {
        assert_eq!(parse("1765300000000 4096\n"), Some((1765300000000, 4096)));
        assert_eq!(parse("12"), None);
        assert_eq!(parse(""), None);
        assert_eq!(parse("x 12"), None);
    }
}
