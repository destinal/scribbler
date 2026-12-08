//! Faults on a printer's parts, for the window (scribbler_core::faults): the parts and kinds, set, clear, the run's
//! faults and log, fault plans.

use super::{guarded, text};
use scribbler_core::faults;
use scribbler_core::machine::Machine;
use serde_json::{json, Value};
use std::ffi::c_char;

/// {"op": "list"} -> {"parts": [...], "groups"} |
/// {"op": "set", "words", "at", "for", "seed", "snapshot" (damaged data: a snapshot first; true unless false)} -> the fault's record |
/// {"op": "clear", "which": "all" | N | PART} -> {"cleared": [...]} |
/// {"op": "status"} -> {"on", "armed", "waiting", "ended", "log"} |
/// {"op": "plans"} -> {"plans": [paths]} | {"op": "plan_read", "path"} -> {"steps"} |
/// {"op": "plan_save", "name", "steps"} -> {"path"} | {"op": "plan_run", "path" | "steps"} -> {"set": [...]} |
/// {"op": "cli", "words", "at", "for"} -> {"line"}: the same fault as a command line.
///
/// # Safety
///
/// Each string argument is NULL or a NUL-terminated string that stays valid while the call runs.
#[no_mangle]
pub unsafe extern "C" fn nvm_fault_json(id: *const c_char, op: *const c_char) -> *mut c_char {
    let (id, op) = (text(id), text(op));
    guarded(move || {
        let op: Value = serde_json::from_str(&op)?;
        let m = Machine::open(&id)?;
        let s = |k: &str| op[k].as_str().unwrap_or("").to_string();
        match op["op"].as_str().unwrap_or("status") {
            "list" => Ok(faults::list(&m)),
            "set" => faults::set_with(
                &m,
                &s("words"),
                &s("at"),
                &s("for"),
                op["seed"].as_u64().map(|x| x as u32),
                "window",
                &faults::Options { snapshot: op["snapshot"] != false },
            ),
            "clear" => {
                let which = op["which"].as_str().map(str::to_string).unwrap_or_else(|| op["which"].to_string());
                faults::clear(&m, if which == "null" { "all" } else { &which }, "window")
            }
            "status" => Ok(faults::status(&m)),
            "plans" => Ok(json!({"plans": faults::plans(&m).iter().map(|p| p.display().to_string()).collect::<Vec<_>>()})),
            "plan_read" => Ok(json!({"steps": faults::plan_read(std::path::Path::new(&s("path")))?})),
            "plan_save" => {
                let name: String = s("name").chars().map(|c| if c.is_ascii_alphanumeric() || "-_".contains(c) { c } else { '_' }).collect();
                if name.is_empty() {
                    anyhow::bail!("a plan needs a name");
                }
                let steps = op["steps"].as_array().cloned().unwrap_or_default();
                faults::plan_check(&faults::parts_of(&m), &steps)?;
                let dir = m.dir.join(faults::PLANS);
                std::fs::create_dir_all(&dir)?;
                let path = dir.join(format!("{name}.json"));
                std::fs::write(&path, serde_json::to_vec_pretty(&Value::Array(steps))?)?;
                Ok(json!({"path": path.display().to_string()}))
            }
            "plan_run" => {
                let steps = match op["steps"].as_array() {
                    Some(a) => a.clone(),
                    None => faults::plan_read(std::path::Path::new(&s("path")))?,
                };
                Ok(json!({"set": faults::plan_run(&m, &steps, "plan")?}))
            }
            "cli" => {
                let mut line = format!("scribbler fault {} set {}", m.id, s("words"));
                if !s("at").is_empty() && s("at") != "now" {
                    line += &format!(" --at {}", s("at"));
                }
                if !s("for").is_empty() {
                    line += &format!(" --for {}", s("for"));
                }
                if op["snapshot"] == false {
                    line += " --no-snapshot";
                }
                Ok(json!({"line": line}))
            }
            o => anyhow::bail!("no such fault operation \"{o}\""),
        }
    })
}
