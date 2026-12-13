//! A golden printer being made, as others see it: the recipe's steps as JSON events (`golden make
//! --progress json`, the wizard's step 4), each step's time from the recipe's last good run, and a
//! state file per job that the launcher lists under "Being made" - also a launcher started after
//! the job (the job is a process of its own; it holds a lock on its file while it runs).

use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::sync::Arc;

/// Where recipe events go (`recipe::Options::progress`).
pub type Progress = Arc<dyn Fn(&Value) + Send + Sync>;

/// "[ 0:23:14] ..." -> 1394 s and the rest of the line.
fn stamped(line: &str) -> Option<(f64, &str)> {
    let rest = line.strip_prefix('[')?;
    let (t, rest) = rest.split_once("] ")?;
    let mut parts = t.trim().split(':').map(|p| p.parse::<u64>().ok());
    let (h, m, s) = (parts.next()??, parts.next()??, parts.next()??);
    Some(((h * 3600 + m * 60 + s) as f64, rest))
}

/// Each step's time and the whole time of a run's log, if the run was done: (per step, total).
/// Steps are the log's "i/n label" lines; a step's time is to the next step's line.
pub fn times_of_log(text: &str, recipe: &str) -> Option<(Vec<Option<f64>>, f64)> {
    let done = format!("recipe {recipe} done in ");
    let mut starts: Vec<(usize, f64)> = Vec::new();
    let mut n = 0usize;
    let mut total = None;
    for l in text.lines() {
        let Some((t, rest)) = stamped(l) else { continue };
        if rest.starts_with(&done) {
            total = Some(t);
            continue;
        }
        let Some((num, _)) = rest.split_once(' ') else { continue };
        if let Some((i, of)) = num.split_once('/') {
            if let (Ok(i), Ok(of)) = (i.parse::<usize>(), of.parse::<usize>()) {
                if i >= 1 && i <= of {
                    n = of;
                    starts.push((i, t));
                }
            }
        }
    }
    let total = total?;
    let mut per = vec![None; n];
    for (k, (i, t)) in starts.iter().enumerate() {
        let next = starts.get(k + 1).map(|x| x.1).unwrap_or(total);
        per[i - 1] = Some((next - t).max(0.0));
    }
    Some((per, total))
}

/// The newest log of a good run of the recipe in `dir` (its file names begin with the date, so the
/// newest sorts last): each step's time and the whole.
pub fn expected_in(dir: &Path, recipe: &str) -> Option<(Vec<Option<f64>>, f64)> {
    let mut logs: Vec<PathBuf> = std::fs::read_dir(dir)
        .ok()?
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.file_name().and_then(|f| f.to_str()).is_some_and(|f| f.ends_with(".log") && f.contains(&format!("-{recipe}-"))))
        .collect();
    logs.sort();
    logs.iter().rev().find_map(|p| times_of_log(&std::fs::read_to_string(p).ok()?, recipe))
}

/// The same in `<work>/recipe-logs/`.
pub fn expected(recipe: &str) -> Option<(Vec<Option<f64>>, f64)> {
    expected_in(&crate::recipe::logs_dir(), recipe)
}

/// The folder of the jobs' state files.
pub fn jobs_dir() -> PathBuf {
    crate::recipe::logs_dir().join("making")
}

/// One job's state: its file, kept up to date, and the lock that says it runs.
pub struct Job {
    file: PathBuf,
    state: Value,
    lock: Option<std::fs::File>,
}

impl Job {
    /// A job begins: the golden printer `snapshot` by `recipe` for `model`.
    pub fn begin(snapshot: &str, recipe: &str, model: &str, expected_s: Option<f64>) -> Job {
        let dir = jobs_dir();
        let _ = std::fs::create_dir_all(&dir);
        let lock = std::fs::File::create(dir.join(format!("{snapshot}.lock"))).ok().filter(|f| f.try_lock().is_ok());
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0);
        let mut j = Job {
            file: dir.join(format!("{snapshot}.json")),
            state: json!({"snapshot": snapshot, "recipe": recipe, "model": model, "began": now, "expected_s": expected_s,
                          "state": "making", "step": 0, "of": 0, "label": "", "pid": std::process::id()}),
            lock,
        };
        j.save();
        j
    }

    fn save(&mut self) {
        let _ = std::fs::write(&self.file, serde_json::to_string_pretty(&self.state).unwrap_or_default());
    }

    /// A recipe event (`Run`'s): the step it is at.
    pub fn event(&mut self, e: &Value) {
        if e["kind"] == "step" {
            for k in ["step", "of", "label"] {
                self.state[k] = e[k].clone();
            }
        } else if e["kind"] == "recipe" && e["log"].is_string() {
            self.state["log"] = e["log"].clone();
        }
        self.save();
    }

    /// The job ended: done (its file goes) or failed (kept, with why, until the next job of that name).
    pub fn end(&mut self, error: Option<String>) {
        match error {
            None => {
                let _ = std::fs::remove_file(&self.file);
            }
            Some(e) => {
                self.state["state"] = json!("failed");
                self.state["error"] = json!(e);
                self.save();
            }
        }
        drop(self.lock.take());
        let _ = std::fs::remove_file(self.file.with_extension("lock"));
    }
}

/// The jobs there are: each one's state, "state" "making" only while its process holds its lock
/// ("gone": it ended without a word - killed, or the computer went off).
pub fn jobs() -> Vec<Value> {
    let mut out = Vec::new();
    for e in std::fs::read_dir(jobs_dir()).into_iter().flatten().flatten() {
        let p = e.path();
        if p.extension().is_none_or(|x| x != "json") {
            continue;
        }
        let Some(mut v) = std::fs::read(&p).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok()) else { continue };
        if v["state"] == "making" {
            let held = std::fs::File::open(p.with_extension("lock"))
                .map(|f| matches!(f.try_lock_shared(), Err(std::fs::TryLockError::WouldBlock)))
                .unwrap_or(false);
            if !held {
                v["state"] = json!("gone");
            }
        }
        out.push(v);
    }
    out
}

/// Forgets a job that ended (its state file), as the window's "Dismiss" does.
pub fn forget(snapshot: &str) {
    if crate::snapshot::valid_name(snapshot) {
        let _ = std::fs::remove_file(jobs_dir().join(format!("{snapshot}.json")));
    }
}

/// How long each shipped recipe took, as the README gives it (minutes), for a recipe never run here.
const README_MINUTES: &[(&str, f64)] = &[
    ("ke-stock", 12.0),
    ("cr10se-stock", 35.0),
    ("e5max-stock", 30.0),
    ("k1c-stock", 23.0),
    ("k1max-cfsc-stock", 30.0),
    ("hi-cfs-stock", 45.0),
    ("k2-stock", 40.0),
    ("k3-stock", 120.0),
    ("sparkx-stock", 42.0),
    ("sv08-stock", 4.0),
    ("u1-stock", 90.0),
    ("creator5-ocfs", 75.0),
    ("creator5-pro-ocfs", 75.0),
    ("e3v3se-simpleaf", 39.0),
    ("e5max-simpleaf", 12.0),
    ("k1-simpleaf", 12.0),
    ("k1c-simpleaf-cfs-afc", 4.0),
    ("u1-extended", 3.0),
    ("u1-afc", 6.0),
    ("u1-afc-cfs", 3.0),
    ("pi02w-dietpi", 90.0),
];

/// A recipe's time: its last good run here, else the README's. (seconds, "measured" | "readme")
pub fn recipe_time(recipe: &str) -> Option<(f64, &'static str)> {
    expected(recipe)
        .map(|e| (e.1, "measured"))
        .or_else(|| README_MINUTES.iter().find(|(r, _)| *r == recipe).map(|(_, m)| (m * 60.0, "readme")))
}

/// The recipe that makes a model's golden printer from a new printer (its first-start pages and
/// self-check), if there is one.
pub fn base_recipe(model: &str) -> Option<crate::recipe::Recipe> {
    crate::recipe::all().into_iter().find(|r| r.v["from"]["new"].is_object() && r.models().iter().any(|m| m == model))
}

/// What a recipe is, for the wizard: {"id", "title", "snapshot", "made", "time_s", "time_from",
/// "speedups": [{"id", "label", "line", "warning"}]}.
pub fn recipe_offer(r: &crate::recipe::Recipe, model: &str) -> Value {
    let snap = r.snapshot_name(model);
    let time = recipe_time(&r.id);
    let speedups: Vec<Value> = r.v["speedups"]
        .as_object()
        .into_iter()
        .flatten()
        .map(|(k, v)| {
            let t = crate::tweaks::by_id(k);
            json!({"id": k, "value": v, "label": t.map(|t| t["label"].clone()), "line": t.map(|t| t["line"].clone()),
                   "warning": t.map(|t| t["warning"].clone())})
        })
        .collect();
    json!({"id": r.id, "title": r.title(), "snapshot": snap, "made": crate::snapshot::Snapshot::open(&snap).is_ok(),
           "time_s": time.map(|t| t.0), "time_from": time.map(|t| t.1), "speedups": speedups})
}

/// Each model that can be made, with its recipe (or none) and the recipes that start from that
/// recipe's golden printer (offered at the end: SimpleAF on a K1C): {"models": [{"id", "name",
/// "maker", "state", "board", "needs", "can_fetch", "firmware_at_hand", "where", "recipe",
/// "follow_ons"}]}.
pub fn offers() -> Value {
    let all = crate::recipe::all();
    let mut out = Vec::new();
    for m in crate::machine::models_listed().as_array().into_iter().flatten() {
        if m["can_make"] != true && !crate::ocfs::is_variant(m) {
            continue;
        }
        let id = m["id"].as_str().unwrap_or("");
        let base = all.iter().find(|r| r.v["from"]["new"].is_object() && r.models().iter().any(|x| x == id));
        let follow: Vec<Value> = base
            .map(|b| {
                all.iter()
                    .filter(|r| r.v["from"]["recipe"] == b.id.as_str() && r.models().iter().any(|x| x == id))
                    .map(|r| recipe_offer(r, id))
                    .collect()
            })
            .unwrap_or_default();
        out.push(json!({"id": id, "name": m["name"], "maker": m["maker"], "state": m["state"], "line": m["line"],
                        "board": m["board"], "needs": m["needs"], "can_fetch": m["can_fetch"], "firmware_at_hand": m["firmware_at_hand"],
                        "where": m["firmware"]["where"], "source_needed": m["source_needed"], "about": m["about"],
                        "serial_screen": m["serial_screen"],
                        "recipe": base.map(|r| recipe_offer(r, id)), "follow_ons": follow}));
    }
    json!({ "models": out })
}

#[cfg(test)]
mod tests {
    use super::*;

    const LOG: &str = "[ 0:00:00] recipe k1c-stock (K1C) on x; its log: y
[ 0:00:00] 1/4 start
[ 0:00:52]       ok (52s)
[ 0:00:52] 2/4 Language: English
[ 0:00:56] 3/4 note: skipped (not asked for)
[ 0:00:56] 3/4 wait for Klipper
    | something said
[ 0:01:37] 4/4 stop
[ 0:02:00] recipe k1c-stock done in 2m 00s
";

    #[test]
    fn step_times_from_a_log() {
        let (per, total) = times_of_log(LOG, "k1c-stock").unwrap();
        assert_eq!(total, 120.0);
        assert_eq!(per, vec![Some(52.0), Some(4.0), Some(41.0), Some(23.0)]);
        // a run that did not end well tells nothing
        assert!(times_of_log(&LOG.replace("done in", "FAILED"), "k1c-stock").is_none());
        assert!(times_of_log(LOG, "ke-stock").is_none());
    }

    #[test]
    fn the_newest_good_log() {
        let d = std::env::temp_dir().join(format!("scribbler-making-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        std::fs::write(d.join("2026-12-01-10-00-00-k1c-stock-a.log"), LOG).unwrap();
        std::fs::write(d.join("2026-12-02-10-00-00-k1c-stock-b.log"), LOG.replace("[ 0:02:00] recipe", "[ 0:03:00] recipe")).unwrap();
        std::fs::write(d.join("2026-12-03-10-00-00-k1c-stock-c.log"), "[ 0:00:00] 1/4 start\n[ 0:00:10] FAILED: x\n").unwrap();
        assert_eq!(expected_in(&d, "k1c-stock").unwrap().1, 180.0);
        assert!(expected_in(&d, "u1-stock").is_none());
        let _ = std::fs::remove_dir_all(&d);
    }
}
