//! How the emulated accelerometers' carriage rings: the "resonance" profile of an accelerometer
//! in the description (printer.json), read by qemu/hw/arm/printer_boards.c (ResProfile,
//! desc_res_profile()).
//!
//! ```json
//! {"modes": [{"hz": 48, "damping": 0.07, "drive": [1, 0, 0], "sense": [1, 0, 0]},
//!            {"hz": 120, "damping": 0.04, "drive": [1, 0, 0], "sense": [0.5, 0.2, 0], "base": "head",
//!             "grid": {"x": [0, 220], "y": [0, 220], "hz": [[1, 0.95], [1.05, 1]]}}],
//!  "sources": ["what the figures come from"]}
//! ```
//!
//! Each mode is a mass on a spring: its frequency (Hz) and damping (ratio of critical), how the
//! printer's X, Y, Z drive it (`drive`) and how it shows on the sensor along the printer's X, Y, Z
//! (`sense`; the chip's own axes follow from its axes_map). `base` "steps" (the default): it hangs
//! on the belts and follows the stepped position - the sensor feels all of its acceleration, so
//! at low frequencies the head's own. "head": it rings on the head, driven by the acceleration
//! the "steps" modes give - nothing of it at low frequencies, so a coupling into another axis
//! rings without steady cross-talk. `grid`: multipliers of `hz`, `damping` and `gain` at points of
//! X (`x`) and Y (`y`), mm: rows by Y, columns by X (a plain list where the grid goes one way
//! only); bilinear between, held beyond. Without a profile the emulator has one "steps" mode
//! per axis the sensor rides on, at the description's "hz" or 52 Hz (X) and 43 Hz (Y), damping
//! 0.07 - the model as it was.
//!
//! Where a profile comes from, the first that has one: the printer's setting `resonance` (the
//! user's own, `scribbler set ID resonance=FILE`: opt-in, shown among the tweaks that are on),
//! the accelerometer part's `set.resonance` in the printer's hardware.json (format 3, from the
//! model's shipped machine config or the user's edit). A shipped model gets one only from
//! measurements of a real printer of that model, with them named in `sources` (a test holds
//! the shipped files to it).

use anyhow::{anyhow, bail, Result};
use serde_json::{json, Map, Value};

/// At most so many modes (printer_boards.c RES_MODES) and grid points each way (RES_GRID).
pub const MODES: usize = 8;
pub const GRID: usize = 8;
/// The damping the emulator takes at most (RES_DAMPING_MAX): a resonance, not a dead weight.
pub const DAMPING_MAX: f64 = 0.95;

fn num(v: &Value, what: &str) -> Result<f64> {
    v.as_f64().filter(|x| x.is_finite()).ok_or_else(|| anyhow!("{what}: a number, not {v}"))
}

fn vec3(v: &Value, what: &str) -> Result<Value> {
    let a = v.as_array().ok_or_else(|| anyhow!("{what}: [x, y, z] (or [x, y])"))?;
    if a.len() < 2 || a.len() > 3 {
        bail!("{what}: [x, y, z] (or [x, y]), not {} numbers", a.len());
    }
    let mut out = Vec::new();
    for (i, x) in a.iter().enumerate() {
        out.push(json!(num(x, &format!("{what}[{i}]"))?));
    }
    if out.len() == 2 {
        out.push(json!(0.0));
    }
    Ok(Value::Array(out))
}

fn axis(v: &Value, what: &str) -> Result<Vec<f64>> {
    let a = v.as_array().ok_or_else(|| anyhow!("{what}: a list of places, mm"))?;
    if a.is_empty() || a.len() > GRID {
        bail!("{what}: 1 to {GRID} places");
    }
    let p: Vec<f64> = a.iter().enumerate().map(|(i, x)| num(x, &format!("{what}[{i}]"))).collect::<Result<_>>()?;
    if p.windows(2).any(|w| w[1] <= w[0]) {
        bail!("{what}: the places must go up");
    }
    Ok(p)
}

/// A grid table: rows by Y, columns by X; a plain list where the grid goes one way only.
fn table(v: &Value, nx: usize, ny: usize, what: &str, positive: bool) -> Result<Value> {
    let check = |x: &Value, w: &str| -> Result<Value> {
        let n = num(x, w)?;
        if positive && n <= 0.0 {
            bail!("{w}: a multiplier above 0");
        }
        Ok(json!(n))
    };
    let a = v.as_array().ok_or_else(|| anyhow!("{what}: a table of multipliers"))?;
    if nx > 0 && ny > 0 {
        if a.len() != ny {
            bail!("{what}: {ny} rows (one for each place in y), not {}", a.len());
        }
        let rows = a
            .iter()
            .enumerate()
            .map(|(r, row)| {
                let row = row.as_array().ok_or_else(|| anyhow!("{what}[{r}]: a row of {nx} multipliers (one for each place in x)"))?;
                if row.len() != nx {
                    bail!("{what}[{r}]: {nx} multipliers (one for each place in x), not {}", row.len());
                }
                Ok(Value::Array(row.iter().enumerate().map(|(c, x)| check(x, &format!("{what}[{r}][{c}]"))).collect::<Result<_>>()?))
            })
            .collect::<Result<_>>()?;
        return Ok(Value::Array(rows));
    }
    let n = nx.max(ny);
    let flat = if a.len() == 1 && a[0].is_array() { a[0].as_array().unwrap() } else { a };
    if flat.len() != n {
        bail!("{what}: {n} multipliers, one for each place, not {}", flat.len());
    }
    Ok(Value::Array(flat.iter().enumerate().map(|(i, x)| check(x, &format!("{what}[{i}]"))).collect::<Result<_>>()?))
}

/// A profile checked, in the form the emulator reads (drive and sense of three, base and damping
/// always said); an error names what is wrong.
pub fn check_profile(v: &Value) -> Result<Value> {
    let o = v.as_object().ok_or_else(|| anyhow!("resonance: an object {{\"modes\": [...]}}"))?;
    for k in o.keys() {
        if !matches!(k.as_str(), "modes" | "sources" | "about" | "disturbances" | "motors" | "sensor") {
            bail!("resonance: no key \"{k}\" (modes, sources, about, disturbances, motors, sensor)");
        }
    }
    let modes = o.get("modes").and_then(Value::as_array).ok_or_else(|| anyhow!("resonance: \"modes\", a list"))?;
    if modes.is_empty() || modes.len() > MODES {
        bail!("resonance: 1 to {MODES} modes, not {}", modes.len());
    }
    let mut out = Vec::new();
    for (i, m) in modes.iter().enumerate() {
        let w = format!("resonance.modes[{i}]");
        let m = m.as_object().ok_or_else(|| anyhow!("{w}: an object {{\"hz\", \"damping\", \"drive\", \"sense\"}}"))?;
        for k in m.keys() {
            if !matches!(k.as_str(), "hz" | "damping" | "drive" | "sense" | "base" | "grid" | "about") {
                bail!("{w}: no key \"{k}\" (hz, damping, drive, sense, base, grid, about)");
            }
        }
        let hz = num(m.get("hz").unwrap_or(&Value::Null), &format!("{w}.hz"))?;
        if !(1.0..=5000.0).contains(&hz) {
            bail!("{w}.hz: 1 to 5000 Hz, not {hz}");
        }
        let damping = match m.get("damping") {
            Some(d) => num(d, &format!("{w}.damping"))?,
            None => 0.07,
        };
        if !(0.0..=DAMPING_MAX).contains(&damping) {
            bail!("{w}.damping: 0 to {DAMPING_MAX} (a ratio of critical damping), not {damping}");
        }
        let base = m.get("base").map(|b| b.as_str().unwrap_or("?")).unwrap_or("steps");
        if !matches!(base, "steps" | "head") {
            bail!("{w}.base: \"steps\" (on the belts, the default) or \"head\" (rings on the head), not {base}");
        }
        let mut n = Map::new();
        n.insert("hz".into(), json!(hz));
        n.insert("damping".into(), json!(damping));
        n.insert("drive".into(), vec3(m.get("drive").unwrap_or(&Value::Null), &format!("{w}.drive"))?);
        n.insert("sense".into(), vec3(m.get("sense").unwrap_or(&Value::Null), &format!("{w}.sense"))?);
        n.insert("base".into(), json!(base));
        if let Some(g) = m.get("grid") {
            let wg = format!("{w}.grid");
            let g = g.as_object().ok_or_else(|| anyhow!("{wg}: an object {{\"x\", \"y\", \"hz\", \"damping\", \"gain\"}}"))?;
            for k in g.keys() {
                if !matches!(k.as_str(), "x" | "y" | "hz" | "damping" | "gain") {
                    bail!("{wg}: no key \"{k}\" (x, y, hz, damping, gain)");
                }
            }
            let x = g.get("x").map(|x| axis(x, &format!("{wg}.x"))).transpose()?.unwrap_or_default();
            let y = g.get("y").map(|y| axis(y, &format!("{wg}.y"))).transpose()?.unwrap_or_default();
            if x.is_empty() && y.is_empty() {
                bail!("{wg}: places in x, in y, or both");
            }
            let mut gn = Map::new();
            if !x.is_empty() {
                gn.insert("x".into(), json!(x));
            }
            if !y.is_empty() {
                gn.insert("y".into(), json!(y));
            }
            for (k, positive) in [("hz", true), ("damping", true), ("gain", false)] {
                if let Some(t) = g.get(k) {
                    gn.insert(k.into(), table(t, x.len(), y.len(), &format!("{wg}.{k}"), positive)?);
                }
            }
            n.insert("grid".into(), Value::Object(gn));
        }
        if let Some(a) = m.get("about") {
            n.insert("about".into(), a.clone());
        }
        out.push(Value::Object(n));
    }
    let mut p = Map::new();
    p.insert("modes".into(), Value::Array(out));
    for k in ["sources", "about"] {
        if let Some(s) = o.get(k) {
            p.insert(k.into(), s.clone());
        }
    }
    // (planted disturbances and the sensor's timing: fsx.rs)
    crate::fsx::check_profile(o, &mut p)?;
    Ok(Value::Object(p))
}

/// The setting `resonance`: "model" (or off, default, null: the model's own), a profile, a list of
/// profiles (one for each accelerometer in the description's order; null keeps that one's), the
/// profile as JSON text, or the path of a file with it (read now: the setting keeps the profile).
pub fn check_setting(v: &Value) -> Result<Value> {
    match v {
        Value::Null => Ok(json!("model")),
        Value::Object(_) => check_profile(v),
        Value::Array(a) => {
            if a.is_empty() || a.len() > 2 {
                bail!("resonance: a list of one or two profiles, one for each accelerometer");
            }
            Ok(Value::Array(a.iter().map(|p| if p.is_null() { Ok(Value::Null) } else { check_profile(p) }).collect::<Result<_>>()?))
        }
        Value::String(s) => {
            let s = s.trim();
            match s.to_ascii_lowercase().as_str() {
                "model" | "off" | "default" | "" => return Ok(json!("model")),
                _ => {}
            }
            let text = if s.starts_with('{') || s.starts_with('[') {
                s.to_string()
            } else {
                let path = s.strip_prefix('@').unwrap_or(s);
                std::fs::read_to_string(path)
                    .map_err(|e| anyhow!("resonance: {path}: {e} (give \"model\", a profile as JSON, or a file with one)"))?
            };
            let v =
                crate::hw::netlist::jsonc::parse(&text).map_err(|e| anyhow!("resonance: not JSON (line {}: {})", e.line, e.what))?.value;
            // (a file may hold a whole fit's output: the profile under "resonance")
            let v = if v.get("resonance").is_some() && v.get("modes").is_none() { v["resonance"].clone() } else { v };
            check_setting(&v).and_then(|p| if p.is_string() { bail!("resonance: the file holds no profile") } else { Ok(p) })
        }
        _ => bail!("resonance: \"model\", a profile {{\"modes\": [...]}}, or a file with one"),
    }
}

/// The name of the file a `resonance` setting is read from (`check_setting`): its last part, no
/// folder; None for "model", a profile, or JSON text.
pub fn file_name(v: &Value) -> Option<String> {
    let s = v.as_str()?.trim();
    if s.is_empty() || s.starts_with('{') || s.starts_with('[') || matches!(s.to_ascii_lowercase().as_str(), "model" | "off" | "default") {
        return None;
    }
    let path = s.strip_prefix('@').unwrap_or(s);
    // (both kinds of separator, whichever system the path was written on)
    path.rsplit(['/', '\\']).next().filter(|n| !n.is_empty()).map(str::to_string)
}

/// The model's own frequencies, X and Y (Hz): the description's first accelerometer that gives
/// them ("hz": the Creator 5's), else the emulator's default (RES_DEFAULT_HZ).
pub fn model_hz(d: &Value) -> [f64; 2] {
    let mut all = vec![&d["accel"]];
    all.extend(d["accels"].as_array().into_iter().flatten());
    for a in all {
        if let (Some(x), Some(y)) = (a["hz"][0].as_f64(), a["hz"][1].as_f64()) {
            return [if x > 0.0 { x } else { 52.0 }, if y > 0.0 { y } else { 43.0 }];
        }
    }
    [52.0, 43.0]
}

/// The model's own profile, where its hardware gives one (an accelerometer part's set.resonance):
/// the description's first accelerometer that has one; Null where none does (the plain modes),
/// and where the description was made with the user's own (`describe`: it is on them then).
pub fn model_profile(d: &Value) -> Value {
    if !d["resonance_setting"].is_null() {
        return Value::Null;
    }
    let mut all = vec![&d["accel"]];
    all.extend(d["accels"].as_array().into_iter().flatten());
    all.into_iter().map(|a| &a["resonance"]).find(|r| r.is_object()).cloned().unwrap_or(Value::Null)
}

/// How many accelerometers the printer's description has (as the emulator counts them).
pub fn count(d: &Value) -> usize {
    usize::from(d["accel"].is_object()) + d["accels"].as_array().map(Vec::len).unwrap_or(0)
}

/// In a few words, for the list of tweaks that are on.
pub fn say(v: &Value) -> String {
    let modes = |p: &Value| p["modes"].as_array().map(Vec::len).unwrap_or(0);
    match v {
        Value::Object(_) => {
            format!("own profile, {} mode{}{}", modes(v), if modes(v) == 1 { "" } else { "s" }, crate::fsx::say_profile(v))
        }
        Value::Array(a) => format!(
            "own profiles ({})",
            a.iter()
                .map(|p| if p.is_null() { "the model's".to_string() } else { format!("{} modes", modes(p)) })
                .collect::<Vec<_>>()
                .join(", ")
        ),
        _ => "the model's".into(),
    }
}

/// The description's accelerometers, in order ("accel" - the ADXL345 entry - first, then "accels"), as the emulator counts them.
fn accels(d: &mut Value) -> Vec<&mut Value> {
    let mut out = Vec::new();
    let Some(o) = d.as_object_mut() else { return out };
    let (mut one, mut many) = (None, None);
    for (k, v) in o.iter_mut() {
        match k.as_str() {
            "accel" if v.is_object() => one = Some(v),
            "accels" => many = Some(v),
            _ => {}
        }
    }
    out.extend(one);
    if let Some(Value::Array(a)) = many {
        out.extend(a.iter_mut());
    }
    out
}

/// What the settings add to the description: the user's profile (`resonance`) onto its
/// accelerometers, and `accel_ideal` (less faithful: no noise, no offsets). Said in the guesses.
pub fn describe(d: &mut Value, settings: &Value, guesses: &mut Vec<String>) {
    if let Ok(p) = check_setting(&settings["resonance"]) {
        if !p.is_string() {
            let mut n = 0;
            for (i, a) in accels(d).into_iter().enumerate() {
                let mine = if p.is_array() { p.get(i).cloned().unwrap_or(Value::Null) } else { p.clone() };
                if !mine.is_null() {
                    a["resonance"] = mine;
                    n += 1;
                }
            }
            if n > 0 {
                // (what this run was started with: the window says when the setting differs from it)
                d["resonance_setting"] = p.clone();
                guesses.push(format!(
                    "accelerometer{}: how the carriage rings is the printer's own setting (resonance: {})",
                    if n == 1 { "" } else { "s" },
                    say(&p)
                ));
            }
        }
    }
    if crate::tweaks::check_setting("accel_ideal", &settings["accel_ideal"]).ok().as_ref().and_then(Value::as_str) == Some("on")
        && !accels(d).is_empty()
    {
        d["accel_ideal"] = json!(true);
        guesses.push("accelerometers without their noise and offsets (accel_ideal: less faithful than the printer)".into());
    }
    if crate::tweaks::check_setting("accel_exact", &settings["accel_exact"]).ok().as_ref().and_then(Value::as_str) == Some("on")
        && !accels(d).is_empty()
    {
        d["accel_exact"] = json!(true);
        guesses.push(
            "accelerometers that sample at the exact instant, their clock on time (accel_exact: less faithful than the printer)".into(),
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn two() -> Value {
        json!({"modes": [{"hz": 48, "damping": 0.06, "drive": [1, 0, 0], "sense": [1, 0, 0]},
                         {"hz": 120, "damping": 0.04, "drive": [1, 0], "sense": [0.5, 0.2, 0], "base": "head",
                          "grid": {"x": [0, 220], "y": [0, 220], "hz": [[1, 0.95], [1.05, 1]], "gain": [[1, 0], [1, 1]]}}],
               "sources": ["test"]})
    }

    #[test]
    fn a_profile_s_file_name() {
        assert_eq!(file_name(&json!("/home/someone/fits/k1c-fit.json")).as_deref(), Some("k1c-fit.json"));
        assert_eq!(file_name(&json!("@C:\\Users\\someone\\fit.json")).as_deref(), Some("fit.json"));
        assert_eq!(file_name(&json!("fit.json")).as_deref(), Some("fit.json"));
        for none in [json!("model"), json!("Default"), json!(""), json!("{\"modes\": []}"), json!({"modes": []}), Value::Null] {
            assert_eq!(file_name(&none), None, "{none}");
        }
        assert_eq!(count(&json!({"accel": {"cs": 1}, "accels": [{}, {}]})), 3);
        assert_eq!(count(&json!({})), 0);
        assert_eq!(model_hz(&json!({"accels": [{"cs": 1}, {"hz": [50, 40]}]})), [50.0, 40.0]);
        assert_eq!(model_hz(&json!({"accel": {"cs": 1}})), [52.0, 43.0]);
        let measured = json!({"modes": [{"hz": 50, "drive": [1, 0, 0], "sense": [1, 0, 0]}], "sources": ["a K1C"]});
        assert_eq!(model_profile(&json!({"accels": [{"cs": 1}, {"resonance": measured}]})), measured);
        assert_eq!(model_profile(&json!({"accel": {"resonance": measured}, "resonance_setting": measured})), Value::Null);
        assert_eq!(model_profile(&json!({"accel": {"cs": 1}})), Value::Null);
    }

    #[test]
    fn profiles() {
        let p = check_profile(&two()).unwrap();
        assert_eq!(
            p["modes"][0],
            json!({"hz": 48.0, "damping": 0.06, "drive": [1.0, 0.0, 0.0], "sense": [1.0, 0.0, 0.0], "base": "steps"})
        );
        assert_eq!(p["modes"][1]["drive"], json!([1.0, 0.0, 0.0]));
        assert_eq!(p["modes"][1]["grid"]["hz"], json!([[1.0, 0.95], [1.05, 1.0]]));
        assert_eq!(p["sources"], json!(["test"]));
        // a grid one way: a plain list
        let one = json!({"modes": [{"hz": 60, "drive": [0, 1, 0], "sense": [0, 1, 0], "grid": {"y": [0, 100, 200], "hz": [1, 1.1, 1.3]}}]});
        assert_eq!(check_profile(&one).unwrap()["modes"][0]["grid"]["hz"], json!([1.0, 1.1, 1.3]));
        assert_eq!(check_profile(&one).unwrap()["modes"][0]["damping"], json!(0.07));
        for (bad, says) in [
            (json!({"modes": []}), "1 to 8 modes"),
            (json!({"modes": [{"hz": 0, "drive": [1, 0, 0], "sense": [1, 0, 0]}]}), "1 to 5000 Hz"),
            (json!({"modes": [{"hz": 50, "damping": 1.5, "drive": [1, 0, 0], "sense": [1, 0, 0]}]}), "damping: 0 to 0.95"),
            (json!({"modes": [{"hz": 50, "drive": [1], "sense": [1, 0, 0]}]}), "drive: [x, y, z]"),
            (json!({"modes": [{"hz": 50, "drive": [1, 0, 0], "sense": [1, 0, 0], "base": "frame"}]}), "base"),
            (json!({"modes": [{"hz": 50, "drive": [1, 0, 0], "sense": [1, 0, 0], "grid": {"x": [10, 5], "hz": [1, 1]}}]}), "must go up"),
            (
                json!({"modes": [{"hz": 50, "drive": [1, 0, 0], "sense": [1, 0, 0], "grid": {"x": [0, 5], "y": [0, 5], "hz": [[1, 1]]}}]}),
                "2 rows",
            ),
            (json!({"modes": [{"hz": 50, "drive": [1, 0, 0], "sense": [1, 0, 0], "grid": {"x": [0, 5], "hz": [1, -1]}}]}), "above 0"),
            (json!({"modes": [{"hz": 50, "drive": [1, 0, 0], "sense": [1, 0, 0], "q": 3}]}), "no key \"q\""),
            (json!({"mode": []}), "no key \"mode\""),
        ] {
            let e = check_profile(&bad).unwrap_err().to_string();
            assert!(e.contains(says), "{bad}: {e}");
        }
    }

    #[test]
    fn settings_and_description() {
        assert_eq!(check_setting(&json!("off")).unwrap(), json!("model"));
        assert_eq!(check_setting(&Value::Null).unwrap(), json!("model"));
        let text = two().to_string();
        assert_eq!(check_setting(&json!(text)).unwrap(), check_profile(&two()).unwrap());
        let dir = std::env::temp_dir().join(format!("scribbler-resonance-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let f = dir.join("fit.json");
        std::fs::write(&f, format!("// a fit\n{}", json!({"resonance": two(), "fit": {"rms": 0.1}}))).unwrap();
        assert_eq!(check_setting(&json!(f.to_string_lossy())).unwrap(), check_profile(&two()).unwrap());
        assert!(check_setting(&json!(dir.join("none.json").to_string_lossy())).is_err());
        std::fs::remove_dir_all(&dir).ok();
        assert_eq!(say(&check_setting(&json!([null, two()])).unwrap()), "own profiles (the model's, 2 modes)");

        // onto the description: the ADXL345's "accel" first, then "accels"; nothing without the settings
        let d0 = json!({"accel": {"cs": "1:PA4"}, "accels": [{"type": "lis2dw", "cs": "2:PA4"}]});
        let mut d = d0.clone();
        let mut g = Vec::new();
        describe(&mut d, &json!({}), &mut g);
        assert_eq!((d.clone(), g.len()), (d0.clone(), 0));
        describe(&mut d, &json!({"resonance": [null, two()], "accel_ideal": "on"}), &mut g);
        assert!(d["accel"].get("resonance").is_none() && d["accels"][0]["resonance"]["modes"][1]["base"] == "head");
        assert_eq!(d["accel_ideal"], true);
        assert_eq!(g.len(), 2);
        let mut d = d0.clone();
        describe(&mut d, &json!({"resonance": two(), "accel_ideal": "off"}), &mut Vec::new());
        assert!(d["accel"]["resonance"].is_object() && d["accels"][0]["resonance"].is_object() && d.get("accel_ideal").is_none());
        let mut d = d0.clone();
        describe(&mut d, &json!({"accel_exact": "on"}), &mut g);
        assert_eq!((d["accel_exact"].clone(), g.len()), (json!(true), 3));
        // a printer without an accelerometer: nothing
        let mut d = json!({"mcus": []});
        describe(&mut d, &json!({"accel_ideal": "on"}), &mut Vec::new());
        assert_eq!(d, json!({"mcus": []}));
    }

    /// Today's per-model frequencies stay until measured: a shipped printer's accelerometer has a
    /// profile only with its measurements named (sources, and "measured" in its marks).
    #[test]
    fn shipped_profiles_are_measured() {
        let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("parts").join("printers");
        let mut files = Vec::new();
        for maker in std::fs::read_dir(&root).unwrap().flatten() {
            files.extend(
                std::fs::read_dir(maker.path()).unwrap().flatten().map(|f| f.path()).filter(|p| p.extension().is_some_and(|e| e == "json")),
            );
        }
        assert!(files.len() > 5);
        for path in files.iter().map(|p| p.display().to_string()) {
            let v: Value = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).unwrap();
            for (id, p) in v["parts"].as_object().into_iter().flatten() {
                let Some(r) = p["set"].get("resonance") else { continue };
                let p2 = check_profile(r).unwrap_or_else(|e| panic!("{path}: parts.{id}.set.resonance: {e}"));
                assert!(
                    p2["sources"].as_array().is_some_and(|s| !s.is_empty()),
                    "{path}: parts.{id}: a shipped profile names its measurements (sources)"
                );
                assert_eq!(p["marks"]["resonance"], "measured", "{path}: parts.{id}: a shipped profile is marked \"measured\"");
            }
        }
    }
}
