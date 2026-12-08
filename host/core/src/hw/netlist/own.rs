//! A printer of the user's own (a generic Klipper printer: `crate::generic`) on a format 3 hardware file.
//!
//! Such a printer has no template: its hardware file is **drafted from its printer.cfg** (`draft`), once -
//! when the printer is made, or, for a printer made before this, at its next start (`adopt`). Where the
//! drafted file does not give, byte for byte, the printer.json the printer ran from until then, what
//! differs is listed in the file's draft block and said. The format 1 file it had is kept beside the new
//! one (`BEFORE`), its printer.json as `LEGACY_JSON`, and `unadopt` puts the files back.
//!
//! The file is a draft like any import's: `hw ID review` lists what in it is guessed, inferred or taken
//! from the configuration.

use super::adopt;

/// What the record and the lines call where the file came from.
pub const DRAFTED: &str = "a draft from its printer.cfg";

/// Does this printer get its hardware file from its printer.cfg (it is a generic printer, and its model has no template)?
pub fn is_own(m: &crate::machine::Machine) -> bool {
    let model = m.model();
    crate::generic::is_generic(&model) && model["id"].as_str().is_some_and(|id| adopt::template_for(id).is_none())
}

/// When a generic printer is made (`generic::new_printer`, after its first description): its hardware file,
/// drafted from its printer.cfg (`adopt::at_create`, which says what there is to say).
pub fn at_create(m: &mut crate::machine::Machine, say: &dyn Fn(&str)) -> anyhow::Result<()> {
    if !is_own(m) || super::adopted(&m.dir) {
        return Ok(());
    }
    adopt::at_create(m, None, say)
}
