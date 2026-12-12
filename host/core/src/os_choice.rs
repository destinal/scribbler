//! The operating system a new printer is created with: a choice, the system the printer ships with by default.
//!
//! For a model the choices are its maker's versions found on this computer (or the one `create` downloads), the
//! systems of its other firmware lines and variants (models.json "line_of", "variant_of": each is created as that
//! model), and systems of others (os_choice.json "others": the U1's Extended Firmware; crearmbian, listed before it
//! has an image). The default is exactly what `create` takes without a choice (`firmware::for_model`, `ocfs`).
//! Firmware files are looked for in the firmware folders (`paths::firmware_dirs`) and two folder levels below them.

use anyhow::{anyhow, bail, Result};
use regex::Regex;
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

fn conf() -> Value {
    serde_json::from_str(include_str!("os_choice.json")).expect("os_choice.json")
}

/// A file in a firmware folder: its path below the folder ("survey/dl-1/x.img") and its size.
#[derive(Clone, Debug)]
pub struct Found {
    pub path: PathBuf,
    pub rel: String,
    pub size: u64,
}

/// Every file in the firmware folders, down to two folder levels below each, in the order `firmware::find` looks
/// (folder by folder; shallower first; by name).
pub fn scan() -> Vec<Found> {
    let mut out = Vec::new();
    for d in crate::paths::firmware_dirs() {
        let mut level = vec![(d.clone(), String::new())];
        for _ in 0..3 {
            let mut next = Vec::new();
            for (dir, rel) in level {
                let mut entries: Vec<_> = std::fs::read_dir(&dir).into_iter().flatten().flatten().collect();
                entries.sort_by_key(|e| e.file_name());
                for e in entries {
                    let name = e.file_name().to_string_lossy().to_string();
                    if name.starts_with('.') {
                        continue;
                    }
                    let r = if rel.is_empty() { name.clone() } else { format!("{rel}/{name}") };
                    // (folders only as themselves, not through links: no loops)
                    if e.file_type().is_ok_and(|t| t.is_dir()) {
                        next.push((e.path(), r));
                    } else if let Ok(md) = std::fs::metadata(e.path()) {
                        if md.is_file() {
                            out.push(Found { path: e.path(), rel: r, size: md.len() });
                        }
                    }
                }
            }
            level = next;
        }
    }
    out
}

/// A pattern of models.json's "files": a file name ("*_ota_img_*.img"), or with folders ("hi/X_*.img"), which then
/// are the end of the file's path. Wildcards in each part.
fn matches(pattern: &str, rel: &str) -> bool {
    let p: Vec<&str> = pattern.split('/').collect();
    let r: Vec<&str> = rel.split('/').collect();
    r.len() >= p.len() && p.iter().rev().zip(r.iter().rev()).all(|(p, r)| crate::cfg::wildcard(p, r))
}

/// The version a file's name gives: `pattern`'s first group, else the last run of numbers with dots that follows
/// a "V", "_", "-" or the start ("..._ota_img_V1.3.3.46.img", "CR4CU220812S11_1.3.3.5.ingenic", "...-trixie-3.0.2.img").
pub fn version_in(name: &str, pattern: Option<&str>) -> Option<String> {
    if let Some(p) = pattern {
        return Regex::new(p).ok()?.captures(name).and_then(|c| c.get(1)).map(|m| m.as_str().to_string());
    }
    static R: std::sync::OnceLock<Regex> = std::sync::OnceLock::new();
    let r = R.get_or_init(|| Regex::new(r"(?:^|[Vv_-])(\d+(?:\.\d+)+)").unwrap());
    r.captures_iter(name).last().map(|c| c[1].to_string())
}

/// Versions in order: by their numbers ("1.3.3.46" before "1.3.5.22", after "1.3.3.5").
pub fn version_key(v: &str) -> Vec<u64> {
    v.split(|c: char| !c.is_ascii_digit()).filter(|s| !s.is_empty()).map(|s| s.parse().unwrap_or(u64::MAX)).collect()
}

fn strings(v: &Value) -> Vec<String> {
    crate::firmware::strings(v)
}

/// The system a model's own firmware is shown as: (key, name).
fn system_of(model: &Value, c: &Value) -> (String, String) {
    let own = &c["models"][model["id"].as_str().unwrap_or("")];
    let by_maker = &c["makers"][model["maker"].as_str().unwrap_or("")];
    let key = own["key"].as_str().or(by_maker["key"].as_str()).unwrap_or("stock");
    let maker = model["maker"].as_str().unwrap_or("The maker's");
    let name = own["name"].as_str().or(by_maker["name"].as_str()).map(str::to_string).unwrap_or_else(|| format!("{maker} firmware"));
    (key.to_string(), name)
}

/// The models whose systems are offered for `model`: the printer's first line (or the model a variant is of), then
/// its other lines and variants, in models.json's order.
fn group(model_id: &str, all: &[Value]) -> Vec<Value> {
    let Some(m) = all.iter().find(|m| m["id"] == model_id) else { return Vec::new() };
    let base = m["line_of"].as_str().or(m["variant_of"].as_str()).unwrap_or(model_id);
    let mut out: Vec<Value> = all.iter().filter(|o| o["id"] == base).cloned().collect();
    out.extend(all.iter().filter(|o| o["id"] != base && (o["line_of"] == base || o["variant_of"] == base)).cloned());
    out
}

/// The file `create` takes for a model when nothing is chosen, if one is on this computer.
fn default_file(model: &Value) -> Option<PathBuf> {
    if crate::ocfs::is_variant(model) {
        return crate::ocfs::find_package(model);
    }
    crate::firmware::find(&strings(&model["firmware"]["files"]))
}

fn entry(key: &str, system: &str, version: Option<&str>, kind: &str, model: &Value) -> Value {
    let id = match version {
        Some(v) => format!("{key}-{v}"),
        None => key.to_string(),
    };
    let name = match version {
        Some(v) => format!("{system} {v}"),
        None => system.to_string(),
    };
    json!({"id": id, "key": key, "name": name, "system": system, "version": version, "kind": kind,
           "model": model["id"], "file": null, "default": false, "tested": null})
}

/// Whether a version is the one the model was tested with; null where that is not known (no version, or the model
/// records none).
fn was_tested(version: Option<&str>, tested: Option<&str>) -> Value {
    match (version, tested) {
        (Some(v), Some(t)) => json!(v == t),
        _ => Value::Null,
    }
}

/// The choices for one model of the group: its own firmware's versions.
fn own_entries(member: &Value, c: &Value, found: &[Found], claimed: &[PathBuf], default: Option<&Path>) -> Vec<Value> {
    let id = member["id"].as_str().unwrap_or("");
    let fw = &member["firmware"];
    let (key, system) = system_of(member, c);
    let extra = &c["models"][id];
    let pattern = extra["version"].as_str();
    let from = extra["from"].as_str().map(version_key);
    let tested = member["tested_version"].as_str();
    let mut patterns = strings(&fw["files"]);
    patterns.extend(strings(&extra["files"]));
    // the pinned download: its version, also for a copy of it under another name (the same size)
    let fetch_file = fw["fetch"]["file"].as_str();
    let fetch_version = fetch_file.and_then(|f| version_in(f, pattern));
    let mut out: Vec<Value> = Vec::new();
    let mut seen: Vec<String> = Vec::new();
    // (an OCFS package that keeps the boot area is not one to make a printer from)
    let ocfs = crate::ocfs::is_variant(member);
    let mut files: Vec<&Found> = found
        .iter()
        .filter(|f| !claimed.contains(&f.path) && patterns.iter().any(|p| matches(p, &f.rel)))
        .filter(|f| !(ocfs && crate::ocfs::keeps_boot_area(&f.path)))
        .collect();
    // (the default file first, so that of copies of one version it is the one listed)
    files.sort_by_key(|f| default != Some(f.path.as_path()));
    for f in files {
        let name = f.rel.rsplit('/').next().unwrap_or(&f.rel);
        let version =
            version_in(name, pattern).or_else(|| (fw["fetch"]["size"].as_u64() == Some(f.size)).then(|| fetch_version.clone()).flatten());
        if let (Some(v), Some(from)) = (&version, &from) {
            if version_key(v) < *from {
                continue;
            }
        }
        let dedup = version.clone().unwrap_or_else(|| name.to_string());
        if seen.contains(&dedup) {
            continue;
        }
        seen.push(dedup);
        let mut e = entry(&key, &system, version.as_deref(), "stock", member);
        if version.is_none() {
            // (a file whose name gives no version: its name stands for it)
            e["id"] = json!(format!("{key}-{}", crate::machine::slug(name.rsplit_once('.').map_or(name, |(s, _)| s))));
            e["name"] = json!(format!("{system} ({name})"));
        }
        e["file"] = json!(f.path);
        e["where"] = json!("here");
        e["tested"] = was_tested(version.as_deref(), tested);
        e["default"] = json!(default == Some(f.path.as_path()));
        out.push(e);
    }
    // what `create` downloads when the file is not here: the version it pins, or the newest the maker lists
    // (an OCFS package named before its release is published has no SHA-256: never downloaded)
    let fetchable = (fw["fetch"].is_string() || fw["fetch"].is_object()) && (!ocfs || crate::ocfs::published(member));
    let pinned_here = fetch_version.as_ref().is_some_and(|v| seen.contains(v));
    if fetchable && !pinned_here && (fetch_version.is_some() || out.is_empty()) {
        let mut e = entry(&key, &system, fetch_version.as_deref(), "stock", member);
        if fetch_version.is_none() {
            e["name"] = json!(format!("{system}, the newest {} lists", member["maker"].as_str().unwrap_or("the maker")));
            e["id"] = json!(format!("{key}-newest"));
        }
        e["where"] = json!("download");
        e["tested"] = was_tested(fetch_version.as_deref(), tested);
        e["default"] = json!(default.is_none());
        out.push(e);
    }
    if out.is_empty() {
        let mut e = entry(&key, &system, None, "stock", member);
        if member["source_needed"].is_array() || (fw["files"].as_array().is_some_and(|a| a.is_empty()) && !fetchable) {
            // (the Creator 5: from its owner's eMMC, never downloaded)
            e["where"] = json!("yours");
        } else {
            e["where"] = json!("missing");
            e["note"] = fw["where"].clone();
        }
        e["default"] = json!(true);
        out.push(e);
    }
    // newest first
    out.sort_by(|a, b| {
        let k = |e: &Value| e["version"].as_str().map(version_key);
        k(b).cmp(&k(a))
    });
    out
}

/// The choices for a model, from the files at hand (`scan`). Each: id (what `create`'s os= takes), name, system,
/// version, kind (stock, community, planned), model (the model the printer is created as), file, where (here,
/// download, missing, yours, later), default, tested, note.
pub fn choices_in(model_id: &str, all: &[Value], found: &[Found], default_of: &dyn Fn(&Value) -> Option<PathBuf>) -> Vec<Value> {
    let c = conf();
    let members = group(model_id, all);
    let Some(base) = members.first().cloned() else { return Vec::new() };
    // others' systems first: their files are not the maker's (the U1's Extended Firmware is named like Snapmaker's)
    let mut others: Vec<Value> = Vec::new();
    let mut claimed: Vec<PathBuf> = Vec::new();
    for o in c["others"].as_array().into_iter().flatten() {
        let for_it = strings(&o["models"]).iter().any(|m| members.iter().any(|g| g["id"] == m.as_str()))
            || strings(&o["makers"]).iter().any(|m| base["maker"] == m.as_str());
        if !for_it {
            continue;
        }
        let (key, system, kind) =
            (o["key"].as_str().unwrap_or(""), o["name"].as_str().unwrap_or(""), o["kind"].as_str().unwrap_or("community"));
        let patterns = strings(&o["files"]);
        let mut seen: Vec<String> = Vec::new();
        let mut mine: Vec<Value> = Vec::new();
        for f in found.iter().filter(|f| patterns.iter().any(|p| matches(p, &f.rel))) {
            claimed.push(f.path.clone());
            let name = f.rel.rsplit('/').next().unwrap_or(&f.rel);
            let version = version_in(name, o["version"].as_str()).unwrap_or_else(|| name.to_string());
            if seen.contains(&version) {
                continue;
            }
            seen.push(version.clone());
            let mut e = entry(key, system, Some(&version), kind, &base);
            e["file"] = json!(f.path);
            e["where"] = json!("here");
            e["note"] = o["about"].clone();
            mine.push(e);
        }
        if mine.is_empty() {
            let mut e = entry(key, system, None, kind, &base);
            e["where"] = json!(if kind == "planned" { "later" } else { "missing" });
            e["note"] = o["about"].clone();
            mine.push(e);
        }
        mine.sort_by(|a, b| version_key(b["version"].as_str().unwrap_or("")).cmp(&version_key(a["version"].as_str().unwrap_or(""))));
        others.extend(mine);
    }
    let mut out = Vec::new();
    for member in &members {
        let default = default_of(member);
        let mut own = own_entries(member, &c, found, &claimed, default.as_deref());
        if member["id"] != model_id {
            // (another line's or variant's own default is not this model's)
            for e in &mut own {
                e["default"] = json!(false);
            }
        }
        out.extend(own);
    }
    out.extend(others);
    out
}

/// The choices for a model, from the files on this computer.
pub fn choices(model_id: &str) -> Result<Vec<Value>> {
    let all = crate::machine::models().as_array().cloned().unwrap_or_default();
    if !all.iter().any(|m| m["id"] == model_id) {
        bail!("unknown model \"{model_id}\" (see `scribbler models --all`)");
    }
    Ok(choices_found(model_id, &all, &scan()))
}

/// The same from files scanned once for several models (`models_listed`: the New printer dialog's menu).
pub fn choices_found(model_id: &str, all: &[Value], found: &[Found]) -> Vec<Value> {
    choices_in(model_id, all, found, &default_file)
}

/// What os=ID chose: an entry of `choices` by its id, by its version alone when only one has it, or by its system's
/// key (that system's default, else its newest here).
pub fn find<'a>(list: &'a [Value], wanted: &str) -> Result<&'a Value> {
    if let Some(e) = list.iter().find(|e| e["id"] == wanted) {
        return Ok(e);
    }
    let by_version: Vec<&Value> = list.iter().filter(|e| e["version"] == wanted).collect();
    if let [e] = by_version[..] {
        return Ok(e);
    }
    let by_key: Vec<&Value> = list.iter().filter(|e| e["key"] == wanted).collect();
    if let Some(e) = by_key.iter().find(|e| e["default"] == true).or(by_key.iter().find(|e| e["where"] == "here")).or(by_key.first()) {
        return Ok(e);
    }
    let ids: Vec<&str> = list.iter().filter_map(|e| e["id"].as_str()).collect();
    if by_version.len() > 1 {
        bail!("os={wanted}: more than one system has that version; say which: {}", ids.join(", "));
    }
    bail!("os={wanted}: not a choice for this printer; the choices: {}", ids.join(", "))
}

/// What create makes the printer with, for os=ID: the model to create (another firmware line's or variant's, when
/// the system is theirs), the file (None: what `create` would take or download for that model), the choice itself.
pub struct Picked {
    pub model: String,
    pub file: Option<PathBuf>,
    pub choice: Value,
}

pub fn pick(model_id: &str, wanted: &str) -> Result<Picked> {
    let list = choices(model_id)?;
    let e = find(&list, wanted)?;
    let name = e["name"].as_str().unwrap_or(wanted);
    match e["where"].as_str() {
        Some("later") => bail!("{name} isn't available yet: {}", e["note"].as_str().unwrap_or("there is no image for this printer")),
        Some("missing") => {
            bail!("{name} is not on this computer. {}", e["note"].as_str().unwrap_or("Put its file in the firmware folder."))
        }
        _ => {}
    }
    Ok(Picked {
        model: e["model"].as_str().ok_or_else(|| anyhow!("{name}: no model"))?.to_string(),
        file: e["file"].as_str().map(PathBuf::from),
        choice: e.clone(),
    })
}

/// The choices as lines for a person: the default marked "*".
pub fn describe(model_name: &str, list: &[Value], model_id: &str) -> Vec<String> {
    let mut out = vec![format!("Operating systems for the {model_name} (* the default):")];
    let w = list.iter().filter_map(|e| e["id"].as_str()).map(str::len).max().unwrap_or(0).max(10);
    let n = list.iter().filter_map(|e| e["name"].as_str()).map(str::len).max().unwrap_or(0).max(10);
    for e in list {
        let mut how = match e["where"].as_str() {
            Some("here") => "on this computer".to_string(),
            Some("download") => "downloaded when you create the printer".to_string(),
            Some("yours") => "from your printer's storage (give it to create)".to_string(),
            Some("later") => "not available yet".to_string(),
            _ => "not on this computer".to_string(),
        };
        if let Some(t) = e["tested"].as_bool() {
            how += if t { ", tested" } else { ", untested" };
        }
        if e["model"] != model_id && e["where"] != "later" {
            how += &format!(" (created as {})", e["model"].as_str().unwrap_or(""));
        }
        out.push(format!(
            "{} {:<w$}  {:<n$}  {how}",
            if e["default"] == true { "*" } else { " " },
            e["id"].as_str().unwrap_or(""),
            e["name"].as_str().unwrap_or("")
        ));
        if e["where"] != "here" && e["where"] != "download" {
            if let Some(note) = e["note"].as_str() {
                out.push(format!("  {:<w$}  {note}", ""));
            }
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn f(rel: &str, size: u64) -> Found {
        Found { path: PathBuf::from("/fw").join(rel), rel: rel.to_string(), size }
    }

    fn all() -> Vec<Value> {
        crate::machine::models().as_array().cloned().unwrap()
    }

    /// The file `firmware::find` would take, from these files alone: the first pattern's last match at the top or
    /// in the pattern's own folder.
    fn first_found(found: &[Found]) -> impl Fn(&Value) -> Option<PathBuf> + '_ {
        move |m: &Value| {
            for p in strings(&m["firmware"]["files"]) {
                if let Some(f) = found.iter().rfind(|f| f.rel.matches('/').count() == p.matches('/').count() && matches(&p, &f.rel)) {
                    return Some(f.path.clone());
                }
            }
            None
        }
    }

    #[test]
    fn versions_from_names() {
        assert_eq!(version_in("CR4CU220812S11_1.3.3.5.ingenic", None).as_deref(), Some("1.3.3.5"));
        assert_eq!(version_in("98ee_CR4CU220812S11_ota_img_V1.3.5.22.img", None).as_deref(), Some("1.3.5.22"));
        assert_eq!(version_in("Ender-3_V3_KE_1.1.0.12.ingenic", None).as_deref(), Some("1.1.0.12"));
        assert_eq!(version_in("CR4NU200360C20_ota_img_V1.1.0.57.img_GJ", None).as_deref(), Some("1.1.0.57"));
        assert_eq!(version_in("CR0CN200400C10_R_202609171927_ota_img_V1.1.7.1.img", None).as_deref(), Some("1.1.7.1"));
        assert_eq!(version_in("2026-11-28-MainsailOS-raspberry_pi-arm64-trixie-3.0.2.img", None).as_deref(), Some("3.0.2"));
        assert_eq!(version_in("CR4CU220812S12_ota_X2000E_V1.1.0.27.20251225.img", None).as_deref(), Some("1.1.0.27.20251225"));
        assert_eq!(version_in("CB1_Debian11_Klipper_kernel5.16_20240319.img", None), None);
        assert_eq!(version_in("CB1_Debian11_Klipper_kernel5.16_20240319.img", Some(r"_(\d{8})\.img$")).as_deref(), Some("20240319"));
        assert_eq!(version_in("F021.img", None), None);
        assert!(version_key("1.3.3.46") < version_key("1.3.5.22"));
        assert!(version_key("1.3.3.5") < version_key("1.3.3.46"));
        assert!(matches("hi/X_*.img", "hi/X_1.img") && matches("X_*.img", "a/b/X_1.img") && !matches("hi/X_*.img", "X_1.img"));
    }

    #[test]
    fn a_k1c_offers_its_versions_and_its_other_line() {
        let found = vec![
            f("CR4CU220812S11_1.3.3.5.ingenic", 1),
            f("CR4CU220812S11_ota_img_V1.3.3.46.img", 2),
            f("98eeaa1e_CR4CU220812S11_ota_img_V1.3.5.22.img", 3),
            // the K2 SE's update has the K1 family's board name: not the K1's
            f("CR4CU220812S11_ota_img_V2.3.6.77.img", 4),
            f("survey/K1_Max_CFS-C.img", 161629288),
            f("survey/dl-20251225/CR4CU220812S12_ota_X2000E_V1.1.0.27.20251225.img", 5),
        ];
        let all = all();
        let list = choices_in("k1c", &all, &found, &first_found(&found));
        let ids: Vec<&str> = list.iter().filter_map(|e| e["id"].as_str()).collect();
        assert_eq!(
            ids,
            [
                "creality-1.3.5.22",
                "creality-1.3.3.46",
                "creality-1.3.3.5",
                "cfsc-1.1.0.27.20260703",
                "cfsc-1.1.0.27.20251225",
                "crearmbian"
            ]
        );
        // the default: what create takes today, Creality's factory package 1.3.3.5, the version it was tested with
        let d: Vec<&Value> = list.iter().filter(|e| e["default"] == true).collect();
        assert_eq!(d.len(), 1);
        assert_eq!(d[0]["id"], "creality-1.3.3.5");
        assert_eq!(d[0]["tested"], true);
        assert_eq!(d[0]["model"], "k1c");
        // a file named without its version, the pinned download's size: that version
        let cfsc = find(&list, "cfsc").unwrap();
        assert_eq!(cfsc["model"], "k1c-cfsc");
        assert_eq!(cfsc["version"], "1.1.0.27.20260703");
        assert_eq!(find(&list, "1.3.3.46").unwrap()["model"], "k1c");
        assert_eq!(find(&list, "crearmbian").unwrap()["where"], "later");
        assert!(find(&list, "2.3.6.77").is_err());
        // the CFS-C line asked for itself: its own default
        let list = choices_in("k1c-cfsc", &all, &found, &first_found(&found));
        assert_eq!(list.iter().find(|e| e["default"] == true).unwrap()["id"], "cfsc-1.1.0.27.20260703");
    }

    #[test]
    fn a_k1_se_only_from_its_first_version() {
        let found = vec![f("CR4CU220812S11_1.3.3.5.ingenic", 1), f("CR4CU220812S11_ota_img_V1.3.3.46.img", 2)];
        let list = choices_in("k1-se", &all(), &found, &first_found(&found));
        let ids: Vec<&str> = list.iter().filter_map(|e| e["id"].as_str()).collect();
        assert_eq!(ids, ["creality-1.3.3.46", "crearmbian"]);
        assert_eq!(list[0]["default"], true);
    }

    #[test]
    fn downloads_and_missing_files() {
        // nothing here: the K1C's pinned download is the default; the Hi's is the newest Creality lists
        let list = choices_in("k1c", &all(), &[], &|_| None);
        assert_eq!(list[0]["id"], "creality-1.3.3.5");
        assert_eq!(list[0]["where"], "download");
        assert_eq!(list[0]["default"], true);
        let list = choices_in("hi", &all(), &[], &|_| None);
        assert_eq!(list[0]["id"], "creality-newest");
        assert_eq!(list[0]["default"], true);
        // a Pi 3B: MainsailOS, which a person downloads
        let list = choices_in("generic-pi3b", &all(), &[], &|_| None);
        assert_eq!(list[0]["id"], "mainsailos");
        assert_eq!(list[0]["where"], "missing");
        assert!(list[0]["note"].as_str().unwrap().contains("MainsailOS"));
        assert!(list.iter().all(|e| e["key"] != "crearmbian"));
        let found = vec![f("rpi3/2026-11-28-MainsailOS-raspberry_pi-arm64-trixie-3.0.2.img", 1)];
        let list = choices_in("generic-pi3b", &all(), &found, &first_found(&found));
        assert_eq!(list[0]["id"], "mainsailos-3.0.2");
        assert_eq!(list[0]["default"], true);
    }

    #[test]
    fn the_u1s_extended_firmware_is_not_snapmakers() {
        let found = vec![
            f("snapmaker-u1/dl/U1_2.1.2.159_20261110113009_upgrade.bin", 1),
            f("snapmaker-u1/extended/U1_extended_2.0.0-paxx12-24_upgrade.bin", 2),
            f("u1-afc/U1_extended_develop_2.1.2_AFC_1.3.0.bin", 3),
        ];
        let list = choices_in("snapmaker-u1", &all(), &found, &first_found(&found));
        let ids: Vec<&str> = list.iter().filter_map(|e| e["id"].as_str()).collect();
        assert_eq!(ids, ["snapmaker-2.1.2.159", "extended-develop_2.1.2_AFC_1.3.0", "extended-2.0.0-paxx12-24"]);
        assert_eq!(list[0]["default"], true);
        assert_eq!(list[1]["kind"], "community");
    }

    #[test]
    fn a_creator_5_from_its_storage_or_opencreator() {
        // each model's own package; one that keeps the boot area is not offered; the published release (0.1.1) is
        // offered as a download besides the packages at hand
        let found = vec![
            f("OCFS-creator5-0.0.0-dev.ingenic", 1),
            f("OCFS-creator5-0.0.0-dev-keep-spl.ingenic", 2),
            f("OCFS-creator5pro-0.0.1-dev.ingenic", 3),
        ];
        let list = choices_in("flashforge-creator5", &all(), &found, &first_found(&found));
        let ids: Vec<&str> = list.iter().filter_map(|e| e["id"].as_str()).collect();
        assert_eq!(ids, ["flashforge", "ocfs-0.1.1", "ocfs-0.0.0-dev"]);
        assert_eq!(list[0]["where"], "yours");
        assert_eq!(list[0]["default"], true);
        assert_eq!(list[1]["model"], "flashforge-creator5-ocfs");
        assert_eq!(list[1]["where"], "download");
        assert_eq!(list[2]["where"], "here");
        let list = choices_in("flashforge-creator5-pro", &all(), &found, &first_found(&found));
        let ids: Vec<&str> = list.iter().filter_map(|e| e["id"].as_str()).collect();
        assert_eq!(ids, ["flashforge", "ocfs-0.1.1", "ocfs-0.0.1-dev"]);
        assert_eq!(list[1]["model"], "flashforge-creator5-pro-ocfs");
        // none at hand: the release, as a download
        let list = choices_in("flashforge-creator5-pro", &all(), &[], &first_found(&[]));
        assert_eq!(list[1]["where"], "download");
    }
}
