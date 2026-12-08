//! A printer of the user's own (a generic Klipper printer: `crate::generic`) on a format 3 hardware file.
//!
//! Such a printer has no template: its hardware file is **drafted from its printer.cfg** (`draft`), once -
//! when the printer is made, or, for a printer made before this, at its next start. As with a template
//! (`adopt`), the printer moves only where the drafted file gives, byte for byte, the printer.json it runs
//! from now; else it stays as it is and says why. The format 1 file it had is kept beside the new one
//! (`BEFORE`), its printer.json as `LEGACY_JSON`, and `unadopt` takes the move back. Nothing is refused:
//! a printer that cannot move starts as before.
//!
//! The file is a draft like any import's: `hw ID review` lists what in it is guessed, inferred or taken
//! from the configuration.

use super::adopt::{self, By, Outcome};
use super::{draft, Defs, BEFORE, KEPT, KEPT_LOCK, LOCK};
use serde_json::{json, Map, Value};

/// What the record and the lines call where the file came from.
pub const DRAFTED: &str = "a draft from its printer.cfg";

/// Does this printer get its hardware file from its printer.cfg (it is a generic printer, and its model has no template)?
pub fn is_own(m: &crate::machine::Machine) -> bool {
    let model = m.model();
    crate::generic::is_generic(&model) && model["id"].as_str().is_some_and(|id| adopt::template_for(id).is_none())
}

/// The hardware file drafted from the printer's configuration as it is now (`cfg-now/printer.cfg`) and its
/// chips' firmware (`fw/`), titled as its printer.json is.
fn drafted(m: &crate::machine::Machine, now: &std::path::Path, title: Option<&str>) -> anyhow::Result<draft::Draft> {
    let o = draft::Options {
        model: Some(m.model()),
        fw: Some(m.dir.join("fw")),
        title: title.map(str::to_string),
        ..draft::Options::default()
    };
    draft::draft(now, &o)
}

/// Moves a generic printer onto a hardware file drafted from its printer.cfg, if that file gives its
/// printer.json byte for byte (or `anyway`, by hand). `by`: who asks (`adopt::By`).
pub(super) fn convert(m: &mut crate::machine::Machine, dry_run: bool, by: By, anyway: bool) -> anyhow::Result<Outcome> {
    let mut lines = Vec::new();
    if m.running() {
        anyhow::bail!("Switch the printer off first (scribbler stop {}).", m.id);
    }
    if by == By::Adopt && !dry_run {
        m.prepare().map_err(|e| anyhow::anyhow!("the printer's description could not be made as a start would make it: {e:#}"))?;
    }
    let now = m.dir.join("cfg-now").join("printer.cfg");
    let Ok(has) = std::fs::read(m.dir.join("printer.json")) else {
        anyhow::bail!("this printer has no printer.json to compare with: start it once");
    };
    let has_value: Value = serde_json::from_slice(&has)?;
    let d = drafted(m, &now, has_value["name"].as_str())?;
    let how = match by {
        By::Adopt => format!("`scribbler hw {} adopt`", m.id),
        By::Start => "itself at a start".to_string(),
        By::Create(_) => "`scribbler create`".to_string(),
    };
    // (the draft with the lines every printer's own file begins with)
    let text = format!(
        "// The hardware of this printer: its boards, the parts plugged into them, the mechanics (format {}).\n\
         // Drafted from the printer's printer.cfg by {how}. `scribbler hw {} review` lists what in it is guessed,\n\
         // inferred or taken from the configuration. Edit it by hand: it is checked at every start, and each\n\
         // problem is reported with its line. The printer's printer.cfg is not read to build the machine and\n\
         // nothing writes it.\n{}",
        super::FORMAT,
        m.id,
        d.text
    );
    let c = adopt::candidate(m, text, Defs::library(), &now)?;
    let identical = serde_json::to_vec_pretty(&c.made)? == has;
    let differences = if identical { Vec::new() } else { adopt::differences(&has_value, &c.made, ("now", "from the draft")) };
    lines.extend(c.notes.iter().cloned());
    let take_anyway = anyway && by == By::Adopt;
    if identical {
        lines.push(format!(
            "the hardware file drafted from its printer.cfg gives this printer's printer.json byte for byte ({} bytes)",
            has.len()
        ));
    } else {
        lines.push(format!(
            "{}: the hardware file drafted from its printer.cfg does not give this printer's printer.json. What differs (\"now\": as the printer runs; \"from the draft\": as the drafted file makes it):",
            if take_anyway && !dry_run { "Moved anyway (--anyway)" } else if take_anyway { "Would be moved anyway (--anyway)" } else { "NOT moved" }
        ));
        lines.extend(differences.iter().map(|l| format!("  {l}")));
        if !take_anyway {
            lines.push("The printer stays unchanged: it follows its printer.cfg.".into());
            return Ok(Outcome { identical, switched: false, lines, template: DRAFTED.to_string(), differences });
        }
    }
    // how each chip runs: into the file, as the settings say it now (a generic board's chips: simulated, the one way there is)
    let mut text = c.text.clone();
    for chip in c.read.chips.iter().filter(|c| !c.core) {
        let entry = c.made["mcus"].as_array().into_iter().flatten().find(|e| e["name"] == chip.id.as_str()).cloned().unwrap_or(Value::Null);
        let kind = if crate::simchips::chip_simulated_only(&entry) {
            crate::simchips::SIMULATED
        } else {
            crate::simchips::kind(&m.meta["settings"], &chip.id)
        };
        let (new, _) = super::run::set_in_text(&text, std::slice::from_ref(chip), &c.made["mcus"], None, kind, true, true, "")?;
        text = new;
        lines.push(format!("chip {}: {kind}", chip.id));
    }
    if dry_run {
        lines.push("dry run: the printer was not switched".into());
        return Ok(Outcome { identical, switched: false, lines, template: DRAFTED.to_string(), differences });
    }
    let (read, _) = super::read_text(&text, &c.defs)?;
    let chip_settings: Map<String, Value> = m.meta["settings"]
        .as_object()
        .into_iter()
        .flatten()
        .filter(|(k, _)| crate::simchips::is_setting(k))
        .map(|(k, v)| (k.clone(), v.clone()))
        .collect();
    std::fs::write(m.dir.join(super::LEGACY_JSON), &has)?;
    let file = m.dir.join(crate::hw::FILE);
    if file.is_file() {
        std::fs::rename(&file, m.dir.join(BEFORE))?;
        lines.push(format!("the earlier {} (format 1) is kept as {BEFORE}", crate::hw::FILE));
    }
    std::fs::write(m.dir.join(LOCK), crate::jsonfmt::to_string(&c.defs.lock(&read.uses)))?;
    super::run::save(&m.dir, &text)?;
    let _ = std::fs::remove_file(m.dir.join(KEPT));
    let _ = std::fs::remove_file(m.dir.join(KEPT_LOCK));
    if let Some(s) = m.meta["settings"].as_object_mut() {
        s.retain(|k, _| !crate::simchips::is_setting(k));
    }
    m.save()?;
    let how = match by {
        By::Start => "automatically at its start",
        By::Adopt if !identical => "by hand, with its differences accepted",
        By::Adopt => "by hand",
        By::Create(_) => "when it was made",
    };
    adopt::record(
        &m.dir,
        json!({"stamp": adopt::ms_now(), "moved": "to the template", "template": DRAFTED, "drafted": true, "how": how, "identical": identical,
               "bytes": has.len(), "differences": differences, "settings": chip_settings}),
    )?;
    lines.push(format!(
        "from its next start the printer runs from {} ({} parts on {} board(s)); its printer.cfg is no longer what builds the machine",
        file.display(),
        read.parts.len(),
        read.uses.iter().filter(|u| u.starts_with("boards/")).count()
    ));
    lines.push(format!("back to following its printer.cfg: scribbler hw {} unadopt", m.id));
    Ok(Outcome { identical, switched: true, lines, template: DRAFTED.to_string(), differences })
}

/// The one line a start or a `create` says of the move, or of why there was none.
fn said(m: &crate::machine::Machine, made: anyhow::Result<Outcome>, when: &str) -> String {
    match made {
        Ok(o) if o.switched => {
            let open = std::fs::read_to_string(m.dir.join(crate::hw::FILE))
                .ok()
                .and_then(|t| super::jsonc::parse(&t).ok())
                .map(|d| super::review::open_items(&d.value))
                .unwrap_or(0);
            format!(
                "hardware: {when} the printer moved to a hardware file of its own ({}, format {}), drafted from its printer.cfg - it gives byte for byte the hardware printer.cfg gave. \
                 The format 1 file is kept as {BEFORE}. {open} item(s) to look over: scribbler hw {} review. Back: scribbler hw {} unadopt",
                crate::hw::FILE,
                super::FORMAT,
                m.id,
                m.id
            )
        }
        Ok(o) => format!(
            "hardware: the printer stays as it is (it follows its printer.cfg; its {} is format 1): a format {} file drafted from its printer.cfg would differ in {} place(s) ({}{}). \
             `scribbler hw {} adopt --dry-run` lists them",
            crate::hw::FILE,
            super::FORMAT,
            o.differences.len(),
            o.differences.first().cloned().unwrap_or_default(),
            if o.differences.len() > 1 { "; ..." } else { "" },
            m.id
        ),
        Err(e) => format!(
            "hardware: the printer stays as it is (it follows its printer.cfg; its {} is format 1): no format {} file could be drafted from its printer.cfg ({e:#})",
            crate::hw::FILE,
            super::FORMAT
        ),
    }
}

/// At a start of a generic printer that still follows its printer.cfg, once the start has written its
/// printer.json: the move, where it can be made (`adopt::at_start` calls this for a model without a template).
pub(super) fn at_start(m: &mut crate::machine::Machine) -> Vec<String> {
    if !is_own(m) || adopt::taken_back(&m.dir) || m.model()["controllers"] == "absent" {
        return Vec::new();
    }
    if m.meta["mods"].as_object().is_some_and(|o| !o.is_empty()) {
        return Vec::new();
    }
    let made = convert(m, false, By::Start, false);
    vec![said(m, made, "at this start")]
}

/// When a generic printer is made (`generic::new_printer`, after its first description): the same move.
pub fn at_create(m: &mut crate::machine::Machine, say: &dyn Fn(&str)) {
    if !is_own(m) || super::adopted(&m.dir) {
        return;
    }
    let made = convert(m, false, By::Create(None), false);
    say(&said(m, made, "as it was made,"));
}
