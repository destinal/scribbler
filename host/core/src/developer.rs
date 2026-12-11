//! Developer access to a new printer: our adb service and a root shell on a spare serial port
//! (`machine::create_with`'s "adb" and "shell"), for someone who downloaded a package and
//! builds nothing. The adb daemon is nocry-adbd (the nocry project's, MIT), a program for the
//! printer's processor: the packages carry one for each (`tools/nocry-adbd-<arch>` beside the
//! programs, built by the release workflow from a pinned commit of nocry), a build from source
//! has them in `<work>/tools` (tools/hi/build-adbd.sh). `adb=on` takes the one for the model;
//! `adb=FILE` is one's own build.

use crate::board::Board;
use crate::paths;
use anyhow::{anyhow, bail, Result};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

/// The processors a daemon is shipped for: (the board's "arch", the file's name, whose printers).
pub const ARCHS: [(&str, &str, &str); 3] = [
    ("arm", "nocry-adbd-arm", "Allwinner T113: Hi, Ender-3 V4, K2, K3, SPARKX"),
    ("mips", "nocry-adbd-mipsel", "Ingenic X2000E: Ender-3 V3 KE, CR-10 SE, K1 family"),
    ("aarch64", "nocry-adbd-aarch64", "64-bit ARM: Sovol SV08, Snapmaker U1, QIDI Plus 4"),
];

/// What says where the shipped daemons come from (the nocry commit, the compiler, the licence): beside them.
pub const ABOUT_FILE: &str = "nocry-adbd.txt";

/// The names a daemon for `arch` is looked for under (the MIPS one is little-endian; an older
/// work folder calls it nocry-adbd-mips).
fn names(arch: &str) -> Vec<String> {
    match arch {
        "mips" => vec!["nocry-adbd-mipsel".into(), "nocry-adbd-mips".into()],
        a => vec![format!("nocry-adbd-{a}")],
    }
}

/// Where the daemons are looked for, in this order: beside this program (a package: tools/,
/// in a macOS bundle Resources/tools), then the work folder's tools/ (a build from source).
pub fn places() -> Vec<PathBuf> {
    let mut p = Vec::new();
    if let Some(d) = std::env::current_exe().ok().as_deref().and_then(Path::parent) {
        p.push(d.join("tools"));
        p.push(d.join("../Resources/tools"));
    }
    p.push(paths::work().join("tools"));
    p
}

fn among(places: &[PathBuf], arch: &str) -> Option<PathBuf> {
    places.iter().flat_map(|d| names(arch).into_iter().map(move |n| d.join(n))).find(|f| f.is_file())
}

/// The daemon for `arch` that `adb=on` puts on a printer: $SCRIBBLER_ADBD (a file, whatever
/// it is called), else the first of `places` that has one.
pub fn daemon(arch: &str) -> Option<PathBuf> {
    match std::env::var_os("SCRIBBLER_ADBD") {
        Some(e) if !e.is_empty() => Some(PathBuf::from(e)),
        _ => among(&places(), arch),
    }
}

fn arch_of(board: &Board) -> &str {
    board.adb_arch().unwrap_or("arm")
}

fn missing(arch: &str) -> anyhow::Error {
    anyhow!(
        "no adb daemon for this printer's processor was found: looked for {} in {}. The release packages have it in their tools folder; \
             from source it is built with zig by tools/hi/build-adbd.sh{} OUT (from the nocry repository's tools/adbd) - put it there, \
             or name the file: adb=FILE, or $SCRIBBLER_ADBD",
        names(arch)[0],
        places().iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", "),
        match arch {
            "mips" => " --mips",
            "aarch64" => " --aarch64",
            _ => "",
        }
    )
}

/// The daemon for a new printer of `model`: `given`, else as `daemon`.
pub fn find_adbd(model: &Value, given: Option<&Path>) -> Result<PathBuf> {
    if let Some(g) = given {
        return Ok(g.to_path_buf());
    }
    let arch = Board::of_model(model).map(|b| arch_of(&b).to_string()).unwrap_or_else(|| "arm".into());
    daemon(&arch).ok_or_else(|| missing(&arch))
}

/// `create`'s "adb": nothing (absent, empty, off), "on" (the daemon that comes with this
/// program, for the model's processor) or a file of one's own.
pub fn adb_option(v: &Value, model: &Value, board: &Board) -> Result<Option<PathBuf>> {
    let on = matches!(v, Value::Bool(true)) || matches!(v.as_str(), Some("on" | "true" | "yes" | "1")) || v.as_i64() == Some(1);
    if on {
        if !board.has_adb() {
            bail!("the {} has no such development services", model["name"].as_str().unwrap_or("model"));
        }
        return find_adbd(model, None).map(Some);
    }
    Ok(v.as_str().filter(|a| !a.is_empty() && !matches!(*a, "off" | "false" | "no" | "0")).map(PathBuf::from))
}

/// adb for a new printer whose making was given no "adb" at all: on by default - the daemon that
/// comes with this program, wherever the model can have it (`access`). None, with a line saying
/// so, where it cannot: no daemon available for its processor, or a copy of an existing image of a
/// model whose services go into a new image only. (adb=off: nothing of ours on the printer's disk.)
pub fn adb_default(model: &Value, copy: bool, say: &dyn Fn(&str)) -> Option<PathBuf> {
    let board = Board::of_model(model).filter(|b| b.has_adb() && model["state"] != "not yet" && model["pad"].is_string())?;
    if copy && !copies(&board) {
        say("adb: not put on this printer (its services go into a new image only, not into a copy of an existing one)");
        return None;
    }
    match daemon(arch_of(&board)) {
        Some(d) => {
            say("adb: on, as every new printer has it unless made with adb=off - nocry-adbd is put on the printer's disk; it can only be chosen now");
            Some(d)
        }
        None => {
            say(&format!("adb: not put on this printer: no adb daemon for its processor ({}) was found (scribbler where --tools); adb=off does the same without this message", names(arch_of(&board))[0]));
            None
        }
    }
}

/// What the window's "Developer access" choice is for a model (`machine::models_listed`'s
/// "developer"): "adb", "shell" - what it would switch on (create's adb=on, shell=on); "can";
/// "why" it cannot; "copy" - also into a copy of an existing image; "note" - what it changes
/// about this printer besides.
pub fn access(model: &Value) -> Value {
    let name = model["name"].as_str().unwrap_or("model");
    let no = |why: String| json!({"can": false, "adb": false, "shell": false, "copy": false, "why": why, "note": ""});
    let Some(board) = Board::of_model(model).filter(|_| model["state"] != "not yet" && model["pad"].is_string()) else {
        return no(String::new());
    };
    if !board.has_adb() && board.shell().is_none() {
        return no(format!("The {name}'s board has no development services here."));
    }
    let arch = arch_of(&board);
    let adb = board.has_adb() && daemon(arch).is_some();
    let shell = board.shell().is_some();
    let mut notes: Vec<String> = Vec::new();
    if board.has_adb() && !adb {
        if !shell {
            return no(format!(
                "No adb daemon for this printer's processor ({}) was found in {}.",
                names(arch)[0],
                places().iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", ")
            ));
        }
        notes.push(format!("The root shell only: no adb daemon ({}) was found.", names(arch)[0]));
    }
    if adb {
        if board.image_kind() == crate::snapmaker::KIND {
            notes.push(
                "Turns on Snapmaker's debug mode: an IP address and a status line on the screen, and changes to the system persist.".into(),
            );
        } else if board.adb_on_network() && board.adb_uart().is_some() && model["network"] == "wifi" {
            notes.push("adb comes over the serial line at once, and over the network once Wi-Fi is joined.".into());
        } else if board.adb().is_none() {
            notes.push("adb comes over a serial line.".into());
        }
    }
    if adb && board.image_kind() == crate::flashforge::KIND {
        notes.push("adb goes onto the copy of the printer's eMMC made here (usershare: the daemon and its start script in /usr/prog/scribbler), over its USB network; \
                    the dumps or image it is made from are not changed. One line that starts it is added as the second line of the printer's early hook, /usr/prog/module/driver.sh \
                    (\"[ -x /usr/prog/scribbler/adb.sh ] && /usr/prog/scribbler/adb.sh start\"), and put back before a start where OpenCreator's installer or an update rewrote that file.".into());
    }
    json!({"can": true, "adb": adb, "shell": shell, "copy": copies(&board), "why": "", "note": notes.join(" ")})
}

/// Whether the board's services can also go onto a copy of an existing image (not only into a
/// new one): a property of the board, whether or not a daemon is at hand.
fn copies(board: &Board) -> bool {
    board.nand() || [crate::sovol::KIND, crate::extlinux::KIND, crate::flashforge::KIND].contains(&board.image_kind())
}

/// `scribbler where --tools`: the daemons `adb=on` would use, and where they come from.
pub fn report() -> Vec<String> {
    let mut l = vec!["adb daemons (nocry-adbd; what `create ... adb=on` puts on a new printer):".to_string()];
    let mut about: Option<PathBuf> = None;
    for (arch, _, whose) in ARCHS {
        match daemon(arch) {
            Some(f) => {
                about = about.or_else(|| f.parent().map(|d| d.join(ABOUT_FILE)).filter(|a| a.is_file()));
                l.push(format!("  {arch:<8} {}   ({whose})", f.display()));
            }
            None => l.push(format!("  {arch:<8} not found   ({whose})")),
        }
    }
    l.push(format!(
        "  looked in: {}{}",
        places().iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", "),
        if std::env::var_os("SCRIBBLER_ADBD").is_some_and(|e| !e.is_empty()) { " - but $SCRIBBLER_ADBD names one for all" } else { "" }
    ));
    if let Some(text) = about.and_then(|a| std::fs::read_to_string(a).ok()) {
        l.extend(text.lines().filter(|t| !t.trim().is_empty()).take(8).map(|t| format!("  {t}")));
    }
    l
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_daemon_for_each_processor() {
        let dir = std::env::temp_dir().join(format!("scribbler-developer-test-{}", std::process::id()));
        let (a, b) = (dir.join("package"), dir.join("work"));
        std::fs::create_dir_all(&a).unwrap();
        std::fs::create_dir_all(&b).unwrap();
        let places = [a.clone(), b.clone()];
        assert_eq!(among(&places, "arm"), None);
        // an older work folder's name for the MIPS one; the package's comes first
        std::fs::write(b.join("nocry-adbd-mips"), b"x").unwrap();
        assert_eq!(among(&places, "mips"), Some(b.join("nocry-adbd-mips")));
        std::fs::write(b.join("nocry-adbd-mipsel"), b"x").unwrap();
        assert_eq!(among(&places, "mips"), Some(b.join("nocry-adbd-mipsel")));
        std::fs::write(a.join("nocry-adbd-mipsel"), b"x").unwrap();
        assert_eq!(among(&places, "mips"), Some(a.join("nocry-adbd-mipsel")));
        std::fs::write(b.join("nocry-adbd-aarch64"), b"x").unwrap();
        assert_eq!(among(&places, "aarch64"), Some(b.join("nocry-adbd-aarch64")));
        assert_eq!(among(&places, "arm"), None);
        // (no .exe on Windows: these are the printers' programs)
        assert!(ARCHS.iter().all(|(arch, file, _)| names(arch)[0] == *file));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn adb_is_on_for_a_new_printer_unless_said_off() {
        let all = crate::machine::models();
        let of = |id: &str| all.as_array().unwrap().iter().find(|m| m["id"] == id).cloned().unwrap();
        let said = std::cell::RefCell::new(Vec::<String>::new());
        let say = |s: &str| said.borrow_mut().push(s.to_string());
        for id in ["k1c", "hi", "k3", "sovol-sv08", "snapmaker-u1", "flashforge-creator5", "ender3-v3-ke", "qidi-plus4"] {
            let (m, board) = (of(id), Board::of_model(&of(id)).unwrap());
            // "off" is said: no daemon, and the default is not asked (machine::create_with asks it only for no "adb" at all)
            assert_eq!(adb_option(&json!("off"), &m, &board).unwrap(), None, "{id}");
            assert!(!json!("off").is_null());
            // nothing said: the shipped daemon where one exists for the processor, else a line that says why not
            said.borrow_mut().clear();
            let got = adb_default(&m, false, &say);
            assert_eq!(got, daemon(arch_of(&board)), "{id}");
            assert_eq!(said.borrow().len(), 1, "{id}");
            assert!(
                said.borrow()[0].contains(if got.is_some() { "can only be chosen now" } else { "not put on this printer" }),
                "{id}: {:?}",
                said.borrow()
            );
        }
        // a copy of an existing image of a model whose services go into a new image only: none, and said
        said.borrow_mut().clear();
        assert_eq!(adb_default(&of("k1c"), true, &say), None);
        assert!(said.borrow()[0].contains("new image only"));
        // ... but onto a copy of a whole disk image, as onto the model's own (the SV08, the Plus 4: a unit on its system)
        for id in ["sovol-sv08", "qidi-plus4"] {
            said.borrow_mut().clear();
            assert_eq!(adb_default(&of(id), true, &say), daemon("aarch64"), "{id}");
            assert!(!said.borrow()[0].contains("new image only"), "{id}");
        }
        // a model that cannot be made: none, nothing said
        said.borrow_mut().clear();
        assert_eq!(adb_default(&of("ender3-v3-mega"), false, &say), None);
        assert!(said.borrow().is_empty());
        // shown as a change to the printer's disk while on, with the files named
        let t = crate::tweaks::by_id("adb").unwrap();
        assert!(
            t["layer"] == "disk"
                && t["label"].as_str().unwrap().contains("the printer's disk")
                && t["description"].as_str().unwrap().contains("/usr/bin/nocry-adbd")
        );
        assert_eq!(crate::tweaks::active(&json!({"adb": true}))[0]["id"], "adb");
        assert!(crate::tweaks::active(&json!({"network": "wifi"})).as_array().unwrap().is_empty());
    }

    #[test]
    fn what_a_model_can_have() {
        let all = crate::machine::models();
        let of = |id: &str| all.as_array().unwrap().iter().find(|m| m["id"] == id).cloned().unwrap();
        // every board with an "adb" says the processor its daemon is for, one that is shipped
        for m in all.as_array().unwrap() {
            if let Some(b) = Board::of_model(m).filter(|b| b.has_adb()) {
                assert!(ARCHS.iter().any(|(a, _, _)| Some(*a) == b.adb_arch()), "{}", m["id"]);
            }
        }
        // a model that cannot be made has no such choice, and no reason of its own
        let none = access(&of("ender3-v3-mega"));
        assert!(none["can"] == false && none["why"] == "");
        // `adb=off` and none are no daemon; a file is that file; "on" on a board without adb is refused before any search
        let k1c = of("k1c");
        let board = Board::of_model(&k1c).unwrap();
        assert_eq!(adb_option(&Value::Null, &k1c, &board).unwrap(), None);
        assert_eq!(adb_option(&json!("off"), &k1c, &board).unwrap(), None);
        assert_eq!(adb_option(&json!("/x/my-adbd"), &k1c, &board).unwrap(), Some(PathBuf::from("/x/my-adbd")));
        assert!(missing("mips").to_string().contains("build-adbd.sh --mips OUT"));
    }
}
