//! What the rest of the program asks of a printer's hardware file without being about hardware itself: which board
//! a chip is on (the chips' view, a crash report), and which part is on a pin (a capture's signal names).

use super::jsonc;
use serde_json::{json, Value};
use std::path::Path;

/// The printer's machine in the few words those readers want:
/// `{"boards": [{"id": "main", "part": "creality/k1-mainboard", "name": "K1 mainboard", "chips": [{"id": "mcu"}]}],
///   "parts": [{"id": "stepper_x", "kind": "motor/stepper", "sim": {"step": "mcu:PC2"}}]}`
///
/// A chip goes by its name in the printer (printer.json's), a part's pins are "chip:PIN". Null for a printer with no
/// hardware file of its own yet, or one that does not read (its start says what is wrong with it).
pub fn of_printer(dir: &Path) -> Value {
    if !super::adopted(dir) {
        return Value::Null;
    }
    let Ok(text) = std::fs::read_to_string(dir.join(crate::hw::FILE)) else { return Value::Null };
    let defs = super::defs_of(dir);
    let Ok((machine, _)) = super::read_text(&text, &defs) else { return Value::Null };
    let file = jsonc::parse(&text).map(|d| d.value).unwrap_or(Value::Null);
    let mut boards: Vec<Value> = Vec::new();
    for (role, entry) in file["boards"].as_object().into_iter().flatten() {
        let chips: Vec<Value> = machine.chips.iter().filter(|c| &c.board == role).map(|c| json!({"id": c.id})).collect();
        boards.push(
            json!({"id": role, "part": defs.board_id(entry), "name": defs.board(entry).and_then(|b| b["name"].as_str()), "chips": chips}),
        );
    }
    let parts: Vec<Value> = machine
        .parts
        .iter()
        .map(|p| {
            let pins: serde_json::Map<String, Value> = p
                .signals
                .iter()
                .filter_map(|(signal, pin)| machine.chips.get(pin.chip).map(|c| (signal.clone(), json!(format!("{}:{}", c.id, pin.pin)))))
                .collect();
            // "use": the words a capture sorts its signals by (the bridge's rule; a motor's driver)
            let about = if p.driver.is_some() { format!("{} driver", p.rule) } else { p.rule.clone() };
            json!({"id": p.id, "kind": p.is, "use": about, "sim": pins})
        })
        .collect();
    json!({"boards": boards, "parts": parts})
}
