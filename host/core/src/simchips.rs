//! Simulated controller chips: a printer's Klipper microcontroller as a model of our own in
//! place of its firmware running in an emulated processor (qemu/hw/arm/klipper_sim.c.inc).
//!
//! Chosen per printer and per chip, at any time; read at each start of the printer:
//!
//! - `chips=simulated | emulated` - every chip of the printer;
//! - `chip.NAME=simulated | emulated` - one chip, by the name `status` lists it under ("mcu",
//!   "nozzle", "bed") or by Klipper's ("nozzle_mcu", "leveling_mcu").
//!
//! Not set: emulated, as every printer was before. A simulated chip's emulator is started
//! with `sim=<firmware file>` and no `-kernel`: the file is read for its Klipper dictionary
//! (what the printer's Klipper must see as the firmware's own) and not run.
//!
//! What a simulated chip is not: see `LIMITS`.
use serde_json::{json, Value};
use std::path::Path;

use crate::machine::Machine;
use crate::qmp::Endpoints;

pub const SIMULATED: &str = "simulated";
pub const EMULATED: &str = "emulated";

/// For status and the help: what a simulated chip leaves out.
pub const LIMITS: &str = "A simulated chip is our model of Klipper's firmware, not the firmware: it has none of the firmware's own \
faults, takes no new program (the boot loader's version handshake is answered, and a program written through it is kept for its \
dictionary, but nothing of it runs), and has no processor to be overloaded - \"Timer too close\" comes only from a command that \
arrives late. A command it has no model of stops it with an error that names the command; set that chip back to emulated then.";

/// Status of a simulated chip whose flash was written through its boot loader while the printer ran, where the
/// model could not go over to the new program by itself.
pub const FLASHED: &str = "a new program was written to this chip's flash; the simulated chip carries on as before and uses the new \
program's dictionary from the printer's next whole start (stop, start), if it is Klipper";

/// The models whose new printers start with their chips simulated (made on a hardware template), and on which the
/// Hardware dial's "Simulated" turns them on: simulated chips have been seen to work through a print there, and since
/// 2026-12-10 through the model's first start as well, where it has a self-check. Elsewhere `--unproven` tries them;
/// `TAKEN_OFF` has the models that were here.
/// (The Nebula Pad's two: 2026-12-04, from firmware 1.1.0.12 - the KE's one chip, the CR-10 SE's
/// mainboard and tool head with its analogue probe.  The K1, K1 Max and K1 SE: 2026-12-04, the K1C's
/// chip files - G28, a prtouch mesh and a print each.  The K1C and K1 Max on the CFS-C line: 2026-12-04,
/// firmware V1.1.0.27, prtouch_v3 - G28, a 7 x 7 mesh and a print each.  The Sovol SV08: 2026-12-04,
/// image 2.3.3 and chip firmware 7.22, both chips on USB - G28, QUAD_GANTRY_LEVEL, a 9 x 9 mesh and a
/// print, against the same printer's emulated chips.  The FlashForge Creator 5 Pro and Creator 5:
/// 2026-12-04, OpenCreator's Kalico d949eb53 in all four chips - G28, PROBE_ACCURACY, tool changes,
/// a two-tool print; the Pro also SHAPER_CALIBRATE, the levelBoard's offset calibration, FIRMWARE_RESTART.
/// The Hi: 2026-12-05, the stock snapshot's three chips - G28 with the bed's z_align, a 9 x 9 mesh, the
/// printer's INPUTSHAPER on its two accelerometers (the same shapers as its emulated chips find) and a print.
/// The K2: 2026-12-05, the stock snapshot's two chips (firmware 1.1.7.1) - G28, an 11 x 11 mesh, the
/// printer's INPUTSHAPER on the tool head's accelerometer (the same shapers as its emulated chips find) and a print.
/// The K2 Pro: 2026-12-05, the same from its stock snapshot - G28, a 9 x 9 mesh, INPUTSHAPER and a print.
/// The U1: 2026-12-05, the stock snapshot's five chips (firmware 2.1.2.159; the main chip on its UART with its USB
/// port the firmware's CAN bridge, the four heads on USB) - the start script's version check, G28 on the nozzle's coil,
/// tool changes through all four heads, SHAPER_CALIBRATE on the first head's accelerometer (the same shapers as its
/// emulated chips find) and a two-tool print with its 7 x 7 mesh.
/// The Ender-3 V3 SE (Nebula Smart Kit) with SimpleAF: 2026-12-08, pellcorp's Kalico v2026.08.00-47 in its one chip
/// (e3v3se.bin), SimpleAF main at d509bce - the recipe e3v3se-simpleaf from a new printer (G28 on the CR-Touch, its
/// 12 x 12 mesh, flat as its emulated chip's, and a print); then with SimpleAF's load cell Z offset (the gauge on a
/// single HX711): LOAD_CELL_CALIBRATE with a weight on the bed, load cell taps within 0.001 mm of its emulated
/// chip's, and a print with the load cell wipe and Z tap.)
/// The QIDI Plus 4: 2026-12-09, its mainboard chip (Klipper v0.12.0-65 built for its STM32F402 as an STM32F401; the
/// tool head's STM32F103 on a serial line cannot be simulated yet and stayed emulated) - G28, Z_TILT_ADJUST on its two
/// Z motors and a print through QIDI's own PRINT_START (nozzle wipe, a 9 x 9 mesh, the filament width sensor on) to
/// its end, with fast heating.
const PROVEN: &[&str] = &[
    "k1c",
    "k1",
    "k1-max",
    "k1-se",
    "ender3-v3-ke",
    "cr10-se",
    "k1c-cfsc",
    "k1max-cfsc",
    "sovol-sv08",
    "flashforge-creator5-pro",
    "flashforge-creator5",
    "hi",
    "k2",
    "k2-pro",
    "snapmaker-u1",
    "ender3-v3-se",
    "qidi-plus4",
];

/// Models taken off `PROVEN`, and why (the owner, 2026-12-10). Their new printers start with emulated chips, where a
/// chip has a program to run. Simulated can be chosen by hand as before, with the reason said, and printers made
/// while the model was on the list keep running as they are.
///
/// The Ender-5 Max: in one of three whole self-checks with simulated chips (2026-12-10) a lift after a probe's touch
/// was cut short - Klipper's stop for the leveling board came after the mainboard had begun the lift - and every
/// point of the mesh after it was 1.8 to 3.2 mm too high. Whether its emulated chips are spared was not tested. Seen
/// before (2026-12-08): the self-check with the tilt answer, the mesh and the shapers of its emulated chips, and a print.
/// The K3: the self-check's nozzle offset calibration scans with an eddy sensor (eddy_xy_start_line and its kind),
/// which the simulated mainboard has no model of: it stops there. Seen before (2026-12-06, mcu0_110_G41-mcu0_121_000
/// and noz1_100_G30-noz1_110_000): G28, X and Y homed alone by the motors' stall flags and the tool head's knock, a
/// 9 x 9 mesh and a print.
const TAKEN_OFF: &[(&str, &str)] = &[
    ("ender5-max", "in one of three first-start self-checks with simulated chips the bed mesh came out 1.8 to 3.2 mm too high"),
    (
        "k3",
        "the first-start self-check can't finish with simulated chips: they have no model of the eddy sensor scans that calibrate the \
         nozzle offsets (homing, a bed mesh and a print have worked)",
    ),
];

pub fn proven(model: &Value) -> bool {
    model["id"].as_str().is_some_and(|id| PROVEN.contains(&id))
}

/// How a chip of a new printer runs when nothing is asked for (`can`: it has a simulated model and what that needs).
pub fn default_kind(model: &Value, can: bool) -> &'static str {
    if proven(model) && can {
        SIMULATED
    } else {
        EMULATED
    }
}

/// Why a model is no longer on the list of those proven with simulated chips; None: it never was taken off.
pub fn taken_off(model: &Value) -> Option<&'static str> {
    TAKEN_OFF.iter().find(|(id, _)| model["id"] == *id).map(|(_, why)| *why)
}

/// Simulated may be chosen for this model without `--unproven`: proven, or taken off the list (then with its reason).
pub fn by_hand(model: &Value) -> bool {
    proven(model) || taken_off(model).is_some()
}

/// Said where simulated chips are chosen by hand on a model that was taken off the list.
pub fn taken_off_note(model: &Value) -> Option<String> {
    let name = model["name"].as_str().unwrap_or("this model");
    taken_off(model).map(|why| format!("Emulated chips are recommended for the {name}: {why}."))
}

pub fn is_setting(key: &str) -> bool {
    key == "chips" || key.starts_with("chip.")
}

/// The printer's chips as its description names them.
pub fn names(desc: &Value) -> Vec<String> {
    desc["mcus"].as_array().into_iter().flatten().filter_map(|m| m["name"].as_str().map(str::to_string)).collect()
}

/// The description's short name for a chip Klipper's configuration names `name` ("leveling_mcu" -> "bed").
pub fn short_name(name: &str) -> &str {
    match name {
        "leveling_mcu" | "bed_mcu" => "bed",
        n => n.strip_suffix("_mcu").unwrap_or(n),
    }
}

/// The description's name for a chip called `name` there or in Klipper's configuration.
pub fn chip_named(desc: &Value, name: &str) -> Option<String> {
    let names = names(desc);
    let short = short_name(name);
    names.iter().find(|n| *n == name).or_else(|| names.iter().find(|n| *n == short)).cloned()
}

/// The chip families the simulated chip has a model of on a serial port of the board (the RP2040: on its UART0, an SKR
/// Pico on a Raspberry Pi's header).
const ON_SERIAL: &[&str] = &["gd32f303", "gd32e230", "at32f403a", "n32g455", "n32g430", "stm32f401", "rp2040"];
/// ... and on USB alone (klipper_sim_usb.c.inc).
const ON_USB: &[&str] = &["stm32f103", "at32f415", "rp2040", "stm32f446", "stm32g0b1"];
/// ... and on a CAN bus, by the canbus_uuid printer.cfg names (klipper_sim_can.c.inc; F5's generic boards: the EBB36).
const ON_CAN: &[&str] = &["stm32g0b1", "stm32f446"];
/// The families that have a simulated model only, no emulated one yet (F5: qemu/hw/arm/generic_chips.c.inc): a printer
/// with one of them runs it simulated, and setting it to emulated is refused. (The STM32F401 and F446 are emulated too:
/// qemu/hw/arm/stm32f4.c.)
const SIMULATED_ONLY: &[&str] = &["stm32g0b1"];

/// Whether a chip family has no emulated model yet (it can only be simulated).
pub fn simulated_only(family: &str) -> bool {
    SIMULATED_ONLY.contains(&family)
}

/// Whether a chip (an entry of the description's "mcus") can only be simulated: its family has no emulated model,
/// or no program for it is known (`cfg::Hints::simulated_only`).
pub fn chip_simulated_only(chip: &Value) -> bool {
    chip["simulated_only"] == true || chip["family"].as_str().is_some_and(simulated_only)
}

/// Marks the description's chips that the model says have no program of their own (models.json "chips": {NAME:
/// {"simulated_only": true}}, `cfg::Hints::simulated_only`) as `chip_simulated_only` - unless the printer in `dir` has
/// since been given one (`own_program`).
pub fn mark_simulated_only(desc: &mut Value, model: &Value, dir: &Path) {
    let names: Vec<String> = crate::cfg::Hints::of_model(model).simulated_only.iter().map(|n| short_name(n).to_string()).collect();
    for chip in desc["mcus"].as_array_mut().into_iter().flatten() {
        if chip["name"].as_str().is_some_and(|n| names.iter().any(|s| s == n) && !own_program(dir, n)) {
            chip["simulated_only"] = json!(true);
        }
    }
}

/// Whether the printer in `dir` holds a program of chip `name`'s own: one written into the chip through its boot
/// loader (`runner::CHIP_FLASH`), which the printer's updater only does with a file its firmware folder has for what
/// that loader calls itself. So a chip no published firmware has a program for (the stock Ender-5 Max's leveling
/// board) can be emulated from the day a firmware that does have one is put on the printer (SimpleAF's Kalico builds).
/// A program counts as the loader itself counts it: '_' at its 0x204 and 0x208 ("bed0_105_000").
pub fn own_program(dir: &Path, name: &str) -> bool {
    use std::io::Read;
    let mut head = [0u8; 0x20c];
    std::fs::File::open(dir.join(crate::runner::CHIP_FLASH).join(format!("{name}.bin")))
        .and_then(|mut f| f.read_exact(&mut head))
        .is_ok_and(|()| head[0x204] == b'_' && head[0x208] == b'_')
}

/// Writes into the description's chips what the model says their boot loaders call themselves (models.json "chips":
/// {NAME: {"loader": "mcu0_120_G32"}}, `cfg::Hints::loaders`): "loader", which the runner gives the chip's emulator
/// in place of the first half of its firmware file's name (`runner::chip_flash`).
pub fn mark_loaders(desc: &mut Value, model: &Value) {
    let loaders = crate::cfg::Hints::of_model(model).loaders;
    for chip in desc["mcus"].as_array_mut().into_iter().flatten() {
        let Some(name) = chip["name"].as_str() else { continue };
        if let Some((_, id)) = loaders.iter().find(|(n, _)| short_name(n) == name || n.as_str() == name) {
            chip["loader"] = json!(id);
        }
    }
}

/// Whether the chip (an entry of the description's "mcus") is on a CAN bus: printer.cfg names it by its canbus_uuid.
pub fn on_can(chip: &Value) -> bool {
    chip["canbus_uuid"].as_str().is_some_and(|u| !u.is_empty())
}

/// Whether a chip family has a simulated model at all - what the parts library's chip files say as
/// `"simulated"` (`hw::library` sets it from here, so there is one list). Whether a given chip can be
/// simulated - its port, its firmware file - is `can_simulate`'s to say. The GD32H737 is not in it: it
/// has a model as two printers' chips, not as a family - the Creator 5's mainboard chip (Kalico) and the
/// K3's (`k3_mainboard`).
pub fn family_simulated(family: &str) -> bool {
    ON_SERIAL.contains(&family) || ON_USB.contains(&family)
}

/// Whether the chip (an entry of the description's "mcus", or of the hardware file's chips) is the
/// Creality K3's mainboard chip: a GD32H737 with Creality's firmware, its file named as Creality's
/// chip files are ("mcu0_..."). Its model is klipper_sim_k3.c.inc; QEMU takes it only with that
/// firmware's dictionary.
pub fn k3_mainboard(chip: &Value) -> bool {
    chip["family"] == "gd32h737" && chip["board"] != "creator5" && chip["firmware"].as_str().is_some_and(|f| f.starts_with("mcu0_"))
}

/// Whether the chip is the Creality K3's tool head chip: a GD32F303 with Creality's firmware for it
/// ("noz1_..."; the K1 family's and the others' are "noz0_..."). Its own commands - the LSM6DSOE
/// accelerometer, the IMU homing's capture, `transparent_send` with a sequence number - are
/// klipper_sim_k3noz.c.inc's and klipper_sim_transparent.c.inc's.
pub fn k3_toolhead(chip: &Value) -> bool {
    chip["family"] == "gd32f303" && chip["firmware"].as_str().is_some_and(|f| f.starts_with("noz1_"))
}

/// What the simulated model of this chip leaves out that its printer's own Klipper can ask for:
/// said where simulated is chosen (the window's chip list, `scribbler hw ID run`), not only as the
/// chip's error when such a command comes. None: nothing beyond `LIMITS`.
pub fn model_gaps(chip: &Value) -> Option<&'static str> {
    if k3_toolhead(chip) {
        return Some(K3_TOOLHEAD_GAPS);
    }
    k3_mainboard(chip).then_some(K3_GAPS)
}

/// The K3's mainboard chip, simulated (docs/fidelity.md says the same).
pub const K3_GAPS: &str = "The K3's simulated mainboard chip has no model of the nozzle offset calibration's eddy scans \
(eddy_xy_start_scan, eddy_xy_stop_line, eddy_xy_stop_scan: XYZ_OFFSET_CALC) - use emulated chips for XYZ offset calibration; \
nor of query_current/send_current, mclib_config_stallthrs_add other than 0, z_align, uart, thermocouples, spi_shutdown and \
debug_write. Its motors' stall flag (sensorless homing of X and Y) is reckoned from the true speed and current, not from the \
firmware's own estimate: homing against the frame can be more reliable than on the printer.";

/// The K3's tool head chip, simulated (docs/fidelity.md says the same).
pub const K3_TOOLHEAD_GAPS: &str = "The K3's simulated tool head chip has no model of its software UART (config_uart, uart_send, \
config_uart_bus, set_uart_bus, uart_hw_send), of z_align (config_z_align_add, query_z_align), thermocouples, spi_shutdown and \
debug_write (the K3's Klipper did not send them in our recorded runs). Its accelerometer, the IMU homing's recording and transparent_send are \
modelled from the firmware's own code.";

/// Whether the chip (an entry of the description's "mcus") can be simulated; why not.
pub fn can_simulate(chip: &Value) -> Result<(), String> {
    let name = chip["name"].as_str().unwrap_or("?");
    let family = chip["family"].as_str().unwrap_or("");
    let serial = chip["serial"].as_str().unwrap_or("");
    // the Creator 5's four (Kalico's builds): its GD32H737 mainboard, N32G455 eBoard and heaterBoard, N32G430 levelBoard
    let creator5 = family == "gd32h737" && chip["board"] == "creator5";
    // the K3's mainboard chip (Creality's firmware with GigaDevice's motor library)
    let k3 = k3_mainboard(chip);
    // chips on USB alone (klipper_sim_usb.c.inc): the SV08's STM32F103s, the U1's AT32F415 heads, the BTT Eddy's RP2040
    // (as runner.rs tells a chip on USB: ttyACM<n>, udev's by-id name, or by the port it is in)
    let on_usb = serial.strip_prefix("/dev/ttyACM").is_some_and(|n| n.parse::<u32>().is_ok())
        || serial.starts_with("/dev/serial/by-id/usb-")
        || (serial.starts_with("/dev/serial/by-path/") && serial.contains("-usb-"));
    if on_can(chip) {
        if !ON_CAN.contains(&family) {
            return Err(format!("chip \"{name}\" ({family}) is on CAN: only the STM32G0B1 and STM32F446 can be simulated there yet"));
        }
    } else if ON_USB.contains(&family) && (on_usb || !ON_SERIAL.contains(&family)) {
        if !on_usb {
            return Err(format!("chip \"{name}\" ({family}) is not on USB: only on its USB port can it be simulated yet"));
        }
    } else if !ON_SERIAL.contains(&family) && !creator5 && !k3 {
        // (the AT32F403A: the Snapmaker U1's main chip, on a UART; its USB port stays the firmware's CAN bridge)
        return Err(format!("chip \"{name}\" ({family}) has no simulated model yet: the GD32F303 and GD32E230 chips of Creality's Klipper printers have, the Creator 5's, the K3's mainboard chip, the U1's AT32F403A, the STM32F103 and AT32F415 on USB, and the RP2040 on USB or a UART"));
    } else if !serial.starts_with("/dev/ttyS") && !serial.starts_with("/dev/ttyAMA") {
        return Err(format!("chip \"{name}\" is not on one of the board's serial ports: only those can be simulated yet"));
    }
    if chip["firmware"].as_str().unwrap_or("").is_empty() {
        return Err(format!(
            "chip \"{name}\" has no firmware file: a simulated chip gives out the firmware's own dictionary, which is read from that file"
        ));
    }
    Ok(())
}

/// Why a chip can only be simulated (`chip_simulated_only`), in a sentence.
fn only_simulated_why(chip: &Value) -> String {
    let name = chip["name"].as_str().unwrap_or("?");
    let family = chip["family"].as_str().unwrap_or("");
    if simulated_only(family) {
        format!("chip \"{name}\" ({family}) has no emulated model yet: it can only be simulated")
    } else {
        format!("chip \"{name}\" has no program of its own to run (none is published): it can only be simulated")
    }
}

/// The setting that holds a chip's chosen dictionary (`simdict`): its copy in the printer's folder.
pub fn dict_key(name: &str) -> String {
    format!("chip.{name}.dict")
}

/// A chip's setting as it may be given: "simulated" | "emulated", "simulated dict=FILE", or
/// {"run": "simulated", "dict": FILE}; `chip.NAME.dict=FILE` is simulated with that file. The kind
/// and the file, if one is given.
pub fn parse_setting(key: &str, value: &Value) -> Result<(&'static str, Option<String>), String> {
    let kind_of = |v: &str| match v.trim().to_ascii_lowercase().as_str() {
        "simulated" | "simulation" | "sim" => Some(SIMULATED),
        "emulated" | "emulation" | "firmware" => Some(EMULATED),
        _ => None,
    };
    let usage = || {
        format!(
            "{key}: simulated (our model of the chip speaks Klipper's protocol), emulated (the chip's firmware in an emulated processor), \
                            or \"simulated dict=FILE\" (simulated, speaking by the dictionary of the firmware file FILE)"
        )
    };
    if key.ends_with(".dict") {
        return match value {
            Value::String(f) if !f.trim().is_empty() => Ok((SIMULATED, Some(f.trim().to_string()))),
            _ => Err(format!("{key}: the firmware file whose dictionary the simulated chip speaks by")),
        };
    }
    let (kind, dict) = match value {
        Value::String(s) => match s.trim().split_once(char::is_whitespace) {
            Some((k, rest)) => match rest.trim().strip_prefix("dict=") {
                Some(f) if !f.trim().is_empty() => (kind_of(k), Some(f.trim().to_string())),
                _ => (None, None),
            },
            None => (kind_of(s), None),
        },
        Value::Object(o) => (
            o.get("run").and_then(Value::as_str).and_then(kind_of),
            o.get("dict").and_then(Value::as_str).filter(|f| !f.is_empty()).map(str::to_string),
        ),
        _ => (None, None),
    };
    match (kind, dict) {
        (None, _) => Err(usage()),
        (Some(EMULATED), Some(_)) => Err(format!("{key}: dict= goes with simulated (an emulated chip runs its own program)")),
        (Some(k), d) => Ok((k, d)),
    }
}

/// Checks `key=value` against the printer's description; the settings to store ({key: value},
/// the chip under its description's name). `chips=...` also takes every chip's own setting away.
/// A chip simulated with a chosen file: its `dict_key` holds the file as given, for the caller to
/// check and copy (`simdict::take`); one set any other way: its `dict_key` is taken away (null).
pub fn check_setting(desc: &Value, settings: &Value, key: &str, value: &Value) -> Result<Value, String> {
    let (kind, dict) = parse_setting(key, value)?;
    let key = key.strip_suffix(".dict").unwrap_or(key);
    let chips = desc["mcus"].as_array().cloned().unwrap_or_default();
    if chips.is_empty() {
        return Err(format!("{key}: this printer has no controller chips that are emulated"));
    }
    let mut out = json!({});
    if key == "chips" {
        if dict.is_some() {
            return Err("chips: dict= is for one chip (chip.NAME=simulated dict=FILE): each chip's dictionary is of its own program".into());
        }
        if kind == SIMULATED {
            for c in &chips {
                can_simulate(c)?;
            }
        } else if let Some(c) = chips.iter().find(|c| chip_simulated_only(c)) {
            return Err(format!("chips: {}", only_simulated_why(c)));
        }
        out["chips"] = json!(kind);
        for k in settings.as_object().into_iter().flatten().map(|(k, _)| k).filter(|k| k.starts_with("chip.")) {
            out[k] = Value::Null;
        }
        return Ok(out);
    }
    let asked = key.strip_prefix("chip.").unwrap_or("");
    let Some(name) = chip_named(desc, asked) else {
        return Err(format!("{key}: this printer's chips are {}", names(desc).join(", ")));
    };
    let chip = chips.iter().find(|c| c["name"] == name.as_str()).unwrap_or(&Value::Null);
    if kind == SIMULATED {
        can_simulate(chip)?;
    } else if chip_simulated_only(chip) {
        return Err(format!("{key}: {}", only_simulated_why(chip)));
    }
    out[format!("chip.{name}")] = json!(kind);
    out[dict_key(&name)] = dict.map(Value::String).unwrap_or(Value::Null);
    Ok(out)
}

/// The chosen dictionary's copy ("chip-dict/mcu/FILE") of a chip that is to be simulated with one.
pub fn dict_of<'a>(settings: &'a Value, name: &str) -> Option<&'a str> {
    simulated(settings, name).then(|| settings[dict_key(name)].as_str()).flatten()
}

/// The kind a chip is to be at the next start.
pub fn kind(settings: &Value, name: &str) -> &'static str {
    let of = |v: &Value| match v.as_str() {
        Some(SIMULATED) => Some(SIMULATED),
        Some(EMULATED) => Some(EMULATED),
        _ => None,
    };
    of(&settings[format!("chip.{name}")]).or_else(|| of(&settings["chips"])).unwrap_or(EMULATED)
}

pub fn simulated(settings: &Value, name: &str) -> bool {
    kind(settings, name) == SIMULATED
}

/// "chips" of the printer's status: each chip with the kind it is set to, its firmware file and,
/// while the printer runs, what its emulator says it is (a simulated chip: its state, the
/// commands and steps so far, the error it stopped with).
pub fn status(m: &Machine) -> Value {
    let desc = m.desc();
    // (a printer that runs from its hardware file: how each chip runs is the file's to say - `hw::netlist::run`)
    let settings = &crate::hw::netlist::run::settings(m);
    let running = m.running();
    let ends = Endpoints::load(&m.run_dir());
    let mut list = Vec::new();
    for (index, c) in desc["mcus"].as_array().into_iter().flatten().enumerate() {
        let Some(name) = c["name"].as_str() else { continue };
        let mut e = json!({"name": name, "kind": kind(settings, name), "firmware": c["firmware"], "family": c["family"], "said": kind(settings, name)});
        // simulated with the dictionary of a file chosen for it (`simdict`): said wherever the kind is
        if let Some(rel) = dict_of(settings, name) {
            e["dictionary_from"] = json!(crate::simdict::shown(rel));
            e["said"] = json!(crate::simdict::said(rel));
        }
        if let Err(why) = can_simulate(c) {
            e["emulated_only"] = json!(why);
        } else if let Some(gaps) = model_gaps(c) {
            e["gaps"] = json!(gaps); // (what its model leaves out: said where simulated is chosen)
        }
        // thermistors of printer.cfg on this chip's inputs that nothing simulated is on (cfg.rs): they read as unplugged
        let unwired = unwired_sensors(&desc, index);
        if !unwired.is_empty() {
            e["unwired_sensors"] = json!(unwired);
        }
        if running {
            let said = ends
                .find(&format!("{name}-qmp"))
                .and_then(|q| crate::qmp::ask(&q, "qom-get", json!({"path": "/machine", "property": "sim-state"})).ok())
                .and_then(|v| v.as_str().map(str::to_string));
            if let Some(said) = said {
                let now = if said.starts_with(SIMULATED) { SIMULATED } else { EMULATED };
                e["running_as"] = json!(now);
                if now == SIMULATED {
                    e["state"] = json!(word(&said, "state"));
                    for k in ["commands", "steps", "late", "wakes", "unmodelled"] {
                        e[k] = json!(word(&said, k).and_then(|v| v.parse::<u64>().ok()));
                    }
                    if let Some(err) = said.split("error=\"").nth(1).and_then(|r| r.split('"').next()) {
                        e["error"] = json!(err);
                    }
                    // a program flashed since the start whose dictionary the running model could not take
                    // (klipper_sim_board.c.inc sim_flash_look(): a chip on USB or CAN, or no Klipper dictionary in it)
                    if said.split_whitespace().any(|w| w == "flash=newer") {
                        e["flashed"] = json!(FLASHED);
                    }
                }
                if now != kind(settings, name) {
                    e["note"] = json!(format!("{} from the next start", e["said"].as_str().unwrap_or(kind(settings, name))));
                }
            }
        }
        list.push(e);
    }
    json!(list)
}

/// The file a chip's emulator is given: the program written through its boot loader where one
/// is kept (runner.rs `chip_flash`), else the printer's copy of the firmware's own.
pub fn firmware_file(dir: &std::path::Path, chip: &Value) -> Option<std::path::PathBuf> {
    let name = chip["name"].as_str()?;
    let flashed = dir.join(crate::runner::CHIP_FLASH).join(format!("{name}.bin"));
    if flashed.is_file() {
        return Some(flashed);
    }
    let f = dir.join("fw").join(chip["firmware"].as_str().filter(|f| !f.is_empty())?);
    f.is_file().then_some(f)
}

/// Whether the file has a Klipper dictionary in it (what a simulated chip gives out as its
/// own), found as the chip's emulator finds it (`simdict`). Kept per file, size and time: the
/// window asks every few seconds.
fn has_dictionary(file: &std::path::Path) -> bool {
    use std::collections::HashMap;
    use std::sync::Mutex;
    /// A file as last seen: its path, size and date.
    type Seen = (std::path::PathBuf, u64, Option<std::time::SystemTime>);
    static SEEN: Mutex<Option<HashMap<Seen, bool>>> = Mutex::new(None);
    let meta = std::fs::metadata(file).ok();
    let key = (file.to_path_buf(), meta.as_ref().map_or(0, |m| m.len()), meta.and_then(|m| m.modified().ok()));
    if let Some(known) = SEEN.lock().ok().and_then(|s| s.as_ref().and_then(|s| s.get(&key).copied())) {
        return known;
    }
    let has =
        crate::simdict::in_file(file).ok().flatten().is_some_and(|f| f.dict["commands"].is_object() && f.dict["responses"].is_object());
    if let Ok(mut s) = SEEN.lock() {
        s.get_or_insert_with(HashMap::new).insert(key, has);
    }
    has
}

/// For the window's list of chips: `status`'s entries, each with whether it can be switched to
/// simulated now ("can_simulate") and why not ("why_not": no model of the chip's kind, no
/// firmware file, no dictionary in it), "unproven" where simulated chips have not been seen
/// through a print on this model (the choice stays; the window says it), with "not_recommended" where the
/// model was taken off the list (`TAKEN_OFF`), "simulated_only" where the
/// chip has no other way to run (`chip_simulated_only`: the window offers no "Emulated" for it) with
/// "simulated_only_why", and its Klipper name.
pub fn window(m: &Machine) -> Value {
    let model = m.model();
    let mut desc = m.desc();
    mark_simulated_only(&mut desc, &model, &m.dir);
    let mut list = status(m);
    for e in list.as_array_mut().into_iter().flatten() {
        let name = e["name"].as_str().unwrap_or("").to_string();
        let chip = desc["mcus"].as_array().into_iter().flatten().find(|c| c["name"] == name.as_str()).cloned().unwrap_or(Value::Null);
        let why = if let Some(w) = e["emulated_only"].as_str() {
            Some(w.to_string())
        } else {
            match firmware_file(&m.dir, &chip) {
                None => Some(format!("chip \"{name}\": its firmware file is not in the printer's folder (fw/{})", chip["firmware"].as_str().unwrap_or("?"))),
                Some(f) if !has_dictionary(&f) => Some(crate::simdict::own_check(&m.dir, &chip).err()
                    .unwrap_or_else(|| format!("chip \"{name}\": no Klipper dictionary was found in its firmware file, and a simulated chip gives out the firmware's own"))),
                Some(_) => None,
            }
        };
        // simulated with the dictionary of a chosen file (dict=FILE): wherever the chip has a model, whatever its own program
        e["can_choose_dictionary"] = json!(e["emulated_only"].is_null());
        // a chip that has a model can be chosen on any printer; where simulated chips have not been seen through a
        // print on the model the window says so beside the choice, it does not take the choice away
        // (a model taken off the list: its reason, and "not_recommended" - the window's word in place of "unproven". Not
        // beside a chip that can only be simulated, the Ender-5 Max's leveling board: there is nothing to choose)
        if let (None, Some(note)) = (&why, taken_off_note(&model)) {
            if !chip_simulated_only(&chip) {
                e["unproven"] = json!(note);
                e["not_recommended"] = json!(true);
            }
        } else if why.is_none() && !proven(&model) {
            e["unproven"] = json!(format!("Simulated chips have not been seen through a whole print on the {} yet (so far: {}). If one stops at a command it has no model of, \
                                           Klipper names the command; set that chip back to emulated then.", model["name"].as_str().unwrap_or("this model"), proven_names()));
        }
        // what the model leaves out: beside the choice (the window shows "unproven" as the choice's own words)
        if let (None, Some(gaps)) = (&why, e["gaps"].as_str().map(str::to_string)) {
            if let Some(u) = e["unproven"].as_str() {
                e["unproven"] = json!(format!("{u} {gaps}"));
            }
        }
        e["can_simulate"] = json!(why.is_none());
        e["why_not"] = json!(why);
        // a chip that can only be simulated (a generic board's family with no emulated model, a chip with no program
        // of its own): the window offers no "Emulated" for it
        if chip_simulated_only(&chip) {
            e["simulated_only"] = json!(true);
            e["simulated_only_why"] = json!(if chip["family"].as_str().is_some_and(simulated_only) {
                "scribbler has no emulated model of this kind of chip yet"
            } else {
                "its firmware is not available, so there is nothing to emulate"
            });
        }
        e["klipper"] = json!(match name.as_str() {
            "mcu" => "mcu".to_string(),
            "bed" => "leveling_mcu".to_string(),
            n => format!("{n}_mcu"),
        });
    }
    list
}

fn proven_names() -> String {
    PROVEN
        .iter()
        .map(|id| crate::machine::model(id).and_then(|m| m["name"].as_str().map(str::to_string)).unwrap_or_else(|| id.to_string()))
        .collect::<Vec<_>>()
        .join(", ")
}

/// What the chip's emulator says of each thermistor on chip number `index` that the description
/// lists as unwired (printer_boards.c's line, the same words).
pub fn unwired_sensors(desc: &Value, index: usize) -> Vec<String> {
    desc["unwired_sensors"]
        .as_array()
        .into_iter()
        .flatten()
        .filter(|u| u["mcu"].as_u64() == Some(index as u64))
        .map(|u| {
            format!(
                "{} ({}'s sensor): nothing simulated on this pin - it reads as unplugged",
                u["pin"].as_str().unwrap_or("?"),
                u["section"].as_str().unwrap_or("?")
            )
        })
        .collect()
}

fn word(said: &str, key: &str) -> Option<String> {
    said.split_whitespace().find_map(|w| w.strip_prefix(&format!("{key}=")).map(str::to_string))
}

/// One line for the window and the help: which chips are which.
pub fn note(desc: &Value, settings: &Value) -> String {
    let names = names(desc);
    if names.is_empty() {
        return "This printer has no controller chips that are emulated.".into();
    }
    let each: Vec<String> = names
        .iter()
        .map(|n| format!("{n} {}", dict_of(settings, n).map(crate::simdict::said).unwrap_or_else(|| kind(settings, n).to_string())))
        .collect();
    format!(
        "Controller chips: {}. Each can be our own model of the chip (simulated: no emulated processor, far less of this \
             computer) or its real firmware in emulation: set ID chip.NAME=simulated|emulated, or chips=... for all; from the \
             printer's next start. A simulated chip speaks by its own program's dictionary, or by that of a firmware file you \
             choose: set ID chip.NAME=simulated dict=FILE (the printer's disk and the chip's flash are not changed). {LIMITS}",
        each.join(", ")
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    fn k1() -> Value {
        json!({"mcus": [{"name": "mcu", "family": "gd32f303", "serial": "/dev/ttyS7", "firmware": "mcu0_120_G32-mcu0_004_000.bin"},
                        {"name": "nozzle", "family": "gd32f303", "serial": "/dev/ttyS1", "firmware": "noz0_120_G30-noz0_003_000.bin"},
                        {"name": "bed", "family": "gd32e230", "serial": "/dev/ttyS9", "firmware": "bed0_110_G21-bed0_004_000.bin"}]})
    }

    #[test]
    fn a_chip_may_be_simulated_with_a_chosen_files_dictionary() {
        let d = k1();
        let want = json!({"chip.mcu": "simulated", "chip.mcu.dict": "/x/klipper.bin"});
        assert_eq!(check_setting(&d, &json!({}), "chip.mcu", &json!("simulated dict=/x/klipper.bin")).unwrap(), want);
        assert_eq!(check_setting(&d, &json!({}), "chip.mcu", &json!({"run": "simulated", "dict": "/x/klipper.bin"})).unwrap(), want);
        assert_eq!(check_setting(&d, &json!({}), "chip.mcu.dict", &json!("/x/klipper.bin")).unwrap(), want);
        // a path with spaces in it stays whole
        assert_eq!(
            parse_setting("chip.mcu", &json!("simulated dict=C:\\My Files\\a b.hex")).unwrap(),
            (SIMULATED, Some("C:\\My Files\\a b.hex".to_string()))
        );
        assert!(check_setting(&d, &json!({}), "chip.mcu", &json!("emulated dict=/x/klipper.bin"))
            .unwrap_err()
            .contains("goes with simulated"));
        assert!(check_setting(&d, &json!({}), "chips", &json!("simulated dict=/x/klipper.bin")).unwrap_err().contains("for one chip"));
        assert!(check_setting(&d, &json!({}), "chip.mcu", &json!("simulated dict=")).is_err());
        // emulated, or simulated by its own dictionary, takes the choice away; chips=... takes every chip's
        assert_eq!(check_setting(&d, &json!({}), "chip.mcu", &json!("emulated")).unwrap()["chip.mcu.dict"], Value::Null);
        let set = json!({"chip.mcu": "simulated", "chip.mcu.dict": "chip-dict/mcu/k.bin"});
        assert_eq!(
            check_setting(&d, &set, "chips", &json!("emulated")).unwrap(),
            json!({"chips": "emulated", "chip.mcu": null, "chip.mcu.dict": null})
        );
        assert_eq!(dict_of(&set, "mcu"), Some("chip-dict/mcu/k.bin"));
        assert_eq!(dict_of(&json!({"chip.mcu": "emulated", "chip.mcu.dict": "chip-dict/mcu/k.bin"}), "mcu"), None);
        assert!(note(&d, &set).contains("mcu simulated with the dictionary from k.bin"));
    }

    #[test]
    fn a_chip_is_emulated_unless_set() {
        assert_eq!(kind(&json!({}), "mcu"), EMULATED);
        assert_eq!(kind(&json!({"chips": "simulated"}), "nozzle"), SIMULATED);
        assert_eq!(kind(&json!({"chips": "simulated", "chip.mcu": "emulated"}), "mcu"), EMULATED);
        assert_eq!(kind(&json!({"chips": "simulated", "chip.mcu": "emulated"}), "bed"), SIMULATED);
        assert!(simulated(&json!({"chip.nozzle": "simulated"}), "nozzle") && !simulated(&json!({"chip.nozzle": "simulated"}), "mcu"));
    }

    #[test]
    fn settings_are_checked_against_the_printers_chips() {
        let d = k1();
        assert_eq!(
            check_setting(&d, &json!({}), "chip.nozzle_mcu", &json!("simulated")).unwrap(),
            json!({"chip.nozzle": "simulated", "chip.nozzle.dict": null})
        );
        assert_eq!(
            check_setting(&d, &json!({}), "chip.leveling_mcu", &json!("Emulated")).unwrap(),
            json!({"chip.bed": "emulated", "chip.bed.dict": null})
        );
        assert_eq!(
            check_setting(&d, &json!({"chip.mcu": "emulated", "network": "wifi"}), "chips", &json!("simulated")).unwrap(),
            json!({"chips": "simulated", "chip.mcu": null})
        );
        assert!(check_setting(&d, &json!({}), "chip.extruder", &json!("simulated")).unwrap_err().contains("mcu, nozzle, bed"));
        assert!(check_setting(&d, &json!({}), "chips", &json!("fast")).is_err());
        assert!(check_setting(&json!({"mcus": []}), &json!({}), "chips", &json!("simulated")).is_err());
        // a chip of a kind without a model, or on a line it cannot be simulated on, stays emulated: said when asked, and any chip can be set back
        let sv08 = json!({"mcus": [{"name": "mcu", "family": "stm32f103", "serial": "/dev/ttyACM0", "firmware": "a.bin"}]});
        assert!(check_setting(&sv08, &json!({}), "chips", &json!("simulated")).is_ok());
        assert!(check_setting(&sv08, &json!({}), "chip.mcu", &json!("emulated")).is_ok());
        let u1 = json!({"mcus": [{"name": "mcu", "family": "at32f403a", "serial": "/dev/ttyS6", "firmware": "a.bin"},
                                 {"name": "e0", "family": "at32f415", "serial": "/dev/serial/by-path/platform-xhci-hcd.0.auto-usb-0:1.1:1.0", "firmware": "b.bin"}]});
        // (the U1: its main chip on the board's UART and its heads on USB, all with a model)
        assert!(check_setting(&u1, &json!({}), "chips", &json!("simulated")).is_ok());
        assert!(check_setting(&u1, &json!({}), "chip.e0", &json!("simulated")).is_ok());
        assert!(can_simulate(&json!({"name": "mcu", "family": "at32f403a", "serial": "/dev/ttyACM0", "firmware": "a.bin"}))
            .unwrap_err()
            .contains("serial ports"));
        // a GD32H737: the Creator 5's and the K3's mainboard chips have a model, no other
        let h737 = json!({"mcus": [{"name": "mcu", "family": "gd32h737", "serial": "/dev/ttyS1", "firmware": "a.bin"}]});
        assert!(check_setting(&h737, &json!({}), "chips", &json!("simulated")).unwrap_err().contains("no simulated model"));
        let k3 = json!({"mcus": [{"name": "mcu", "family": "gd32h737", "serial": "/dev/ttyS2", "firmware": "mcu0_110_G41-mcu0_121_000.bin"},
                                 {"name": "nozzle", "family": "gd32f303", "serial": "/dev/ttyS1", "firmware": "noz1_100_G30-noz1_110_000.bin"}]});
        assert!(check_setting(&k3, &json!({}), "chip.mcu", &json!("simulated")).is_ok());
        // (and its tool head chip: klipper_sim_k3noz.c.inc)
        assert!(check_setting(&k3, &json!({}), "chip.nozzle", &json!("simulated")).is_ok());
        assert!(check_setting(&k3, &json!({}), "chips", &json!("simulated")).is_ok());
        assert!(k3_toolhead(&k3["mcus"][1]) && !k3_toolhead(&json!({"family": "gd32f303", "firmware": "noz0_120_G30.bin"})));
        assert!(k3_mainboard(&k3["mcus"][0]) && !k3_mainboard(&k3["mcus"][1]) && !k3_mainboard(&h737["mcus"][0]));
        assert!(model_gaps(&k3["mcus"][0])
            .is_some_and(|g| g.contains("eddy_xy") && g.contains("use emulated chips for XYZ offset calibration")));
        assert!(model_gaps(&k3["mcus"][1]).is_some_and(|g| g.contains("uart_send") && g.contains("z_align")));
        assert!(model_gaps(&json!({"family": "gd32f303", "firmware": "noz0_120_G30.bin"})).is_none());
        assert!(can_simulate(&json!({"name": "x", "family": "stm32f103", "serial": "/dev/ttyS3", "firmware": "a.bin"}))
            .unwrap_err()
            .contains("not on USB"));
        let usb = json!({"mcus": [{"name": "mcu", "family": "gd32f303", "serial": "/dev/ttyACM0", "firmware": "a.bin"}]});
        assert!(can_simulate(&usb["mcus"][0]).unwrap_err().contains("serial ports"));
        // an RP2040 on USB (an Eddy, an SKR Pico on a cable) or on its UART0 (an SKR Pico on a Pi's header); not on CAN
        for serial in ["/dev/serial/by-id/usb-Klipper_rp2040_4550357128922FAC-if00", "/dev/ttyAMA0", "/dev/ttyS1"] {
            assert!(can_simulate(&json!({"name": "mcu", "family": "rp2040", "serial": serial, "firmware": "a.uf2"})).is_ok(), "{serial}");
        }
        assert!(can_simulate(&json!({"name": "mcu", "family": "rp2040", "serial": "/dev/ttyUSB0", "firmware": "a.uf2"}))
            .unwrap_err()
            .contains("serial ports"));
        assert!(is_setting("chips") && is_setting("chip.mcu") && !is_setting("chip") && !is_setting("cfs"));
    }

    /// A simulated chip's emulator is given its firmware as `sim=` and no -kernel; the others' lines stay as they were.
    #[cfg(unix)]
    #[test]
    fn a_simulated_chips_command_line() {
        use crate::runner::{chip_args, Chip};
        let line = |a: Vec<std::ffi::OsString>| a.iter().map(|a| a.to_string_lossy().to_string()).collect::<Vec<_>>().join(" ");
        let k1 = crate::board::Board::by_id("k1").unwrap();
        let mut ends = Endpoints::new(std::path::Path::new("/run/x"));
        let nozzle =
            Chip { n: 1, name: "nozzle".into(), firmware: "nozzle.bin".into(), uart: 1, usb: false, stand_in_as: None, loader: None };
        let settings = json!({"chip.nozzle": "simulated"});
        assert_eq!(line(chip_args(&k1, &settings, &nozzle, std::path::Path::new("/m/fw/noz,1.bin"), &mut ends)),
                   "-display none -icount shift=3,sleep=on,align=on -M printer-boards,desc=printer.json,chip=1,world=world,bootloader=on,line-rate=on,supply-net=on,sim=/m/fw/noz,,1.bin \
                    -serial unix:nozzle.sock,server=on,wait=off -monitor unix:nozzle-mon.sock,server=on,wait=off -qmp unix:nozzle-qmp.sock,server=on,wait=off");
        let mcu = Chip { n: 0, name: "mcu".into(), firmware: "mcu.bin".into(), uart: 7, usb: false, stand_in_as: None, loader: None };
        let l = line(chip_args(&k1, &settings, &mcu, std::path::Path::new("/m/fw/mcu.bin"), &mut ends));
        assert!(
            l.contains("chip=0,world=world,bootloader=on,line-rate=on,supply-net=on,reset-line=on,swd=on -kernel /m/fw/mcu.bin ")
                && !l.contains("sim=")
        );
    }

    /// The replay comparison (tools/simchip-replay.py): recorded conversations of emulated chips
    /// played into the simulated chip's engine, its answers compared with the recorded ones.
    /// The recordings hold what a user's firmware said, so they are not in the repository:
    /// SCRIBBLER_SIMCHIP_RECORDINGS names a folder with, for each chip, tap-NAME.log (a run's)
    /// and NAME-dict.json or NAME.bin (its dictionary, or the firmware file it is in).
    /// `cargo test -- --ignored replay`; needs a C compiler and python3.
    #[test]
    #[ignore]
    fn replay_of_recorded_chips_is_equivalent() {
        let Some(dir) = std::env::var_os("SCRIBBLER_SIMCHIP_RECORDINGS") else {
            eprintln!("SCRIBBLER_SIMCHIP_RECORDINGS is not set: nothing to replay");
            return;
        };
        let tool = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tools/simchip-replay.py");
        let out = std::process::Command::new("python3").arg("-I").arg(tool).arg("--all").arg(dir).output().expect("python3");
        print!("{}", String::from_utf8_lossy(&out.stdout));
        eprint!("{}", String::from_utf8_lossy(&out.stderr));
        assert!(out.status.success(), "a simulated chip did not answer as the recorded one did");
    }

    #[test]
    fn unwired_sensors_are_said_per_chip() {
        let d = json!({"mcus": [{"name": "mcu"}, {"name": "nozzle"}],
                       "unwired_sensors": [{"mcu": 0, "channel": 15, "section": "heater_generic chamber_heater", "pin": "PC5"}]});
        assert_eq!(
            unwired_sensors(&d, 0),
            vec!["PC5 (heater_generic chamber_heater's sensor): nothing simulated on this pin - it reads as unplugged"]
        );
        assert!(unwired_sensors(&d, 1).is_empty() && unwired_sensors(&json!({}), 0).is_empty());
    }

    #[test]
    fn the_note_names_each_chip() {
        let n = note(&k1(), &json!({"chip.nozzle": "simulated"}));
        assert!(n.contains("mcu emulated, nozzle simulated, bed emulated") && n.contains("chip.NAME=simulated|emulated"));
        assert!(
            proven(&json!({"id": "k1c"}))
                && proven(&json!({"id": "cr10-se"}))
                && proven(&json!({"id": "hi"}))
                && proven(&json!({"id": "k2"}))
                && proven(&json!({"id": "k2-pro"}))
                && proven(&json!({"id": "snapmaker-u1"}))
                && proven(&json!({"id": "ender3-v3-se"}))
        );
    }

    /// The models taken off the list: not proven, not named as proven, chosen by hand as before and with their reason.
    #[test]
    fn a_model_taken_off_the_list_can_be_chosen_by_hand() {
        for id in ["k3", "ender5-max"] {
            let m = crate::machine::model(id).unwrap();
            let name = m["name"].as_str().unwrap();
            assert!(!proven(&m) && by_hand(&m) && taken_off(&m).is_some(), "{id}");
            assert!(!proven_names().split(", ").any(|n| n == name), "{}", proven_names());
            assert!(taken_off_note(&m).unwrap().starts_with(&format!("Emulated chips are recommended for the {name}: ")));
            assert_eq!(default_kind(&m, true), EMULATED, "a new {name} starts with emulated chips");
        }
        // no model is on both lists; one that never was on it is neither proven nor chosen without being asked for
        assert!(TAKEN_OFF.iter().all(|(id, _)| !PROVEN.contains(id)));
        assert!(by_hand(&json!({"id": "k1c"})) && taken_off_note(&json!({"id": "k1c"})).is_none());
        assert!(default_kind(&json!({"id": "k1c"}), true) == SIMULATED && default_kind(&json!({"id": "k1c"}), false) == EMULATED);
        assert!(!by_hand(&json!({"id": "ender3-v4"})));
    }

    /// The Ender-5 Max's leveling board has no program of its own: it is marked from the model, and emulating it
    /// (alone or with every chip) is refused, while simulating it is not.
    #[test]
    fn a_chip_without_a_program_is_only_simulated() {
        let model = crate::machine::model("ender5-max").unwrap();
        let mut desc = json!({"mcus": [
            {"name": "mcu", "family": "gd32f303", "serial": "/dev/ttyS1", "firmware": "mcu0_001_G32-mcu0_005_000.bin"},
            {"name": "bed", "family": "gd32e230", "serial": "/dev/ttyS6", "firmware": "bed0_110_G21-bed0_003_000.bin"}
        ]});
        let dir = std::env::temp_dir().join(format!("scribbler-simonly-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join(crate::runner::CHIP_FLASH)).unwrap();
        mark_simulated_only(&mut desc, &model, &dir);
        assert!(!chip_simulated_only(&desc["mcus"][0]) && chip_simulated_only(&desc["mcus"][1]));
        // a program written into the chip through its loader (a firmware that has one for it): it may be emulated
        let mut program = vec![0u8; 0x400];
        program[0x200..0x20c].copy_from_slice(b"bed0_105_000");
        let file = dir.join(crate::runner::CHIP_FLASH).join("bed.bin");
        std::fs::write(&file, &program[..0x100]).unwrap();
        assert!(!own_program(&dir, "bed"), "a file cut short is no program");
        std::fs::write(&file, &program).unwrap();
        let mut again = desc.clone();
        again["mcus"][1].as_object_mut().unwrap().remove("simulated_only");
        mark_simulated_only(&mut again, &model, &dir);
        assert!(own_program(&dir, "bed") && !chip_simulated_only(&again["mcus"][1]));
        let _ = std::fs::remove_dir_all(&dir);
        let s = json!({});
        let e = check_setting(&desc, &s, "chip.bed", &json!("emulated")).unwrap_err();
        assert!(e.contains("no program of its own"), "{e}");
        assert!(check_setting(&desc, &s, "chips", &json!("emulated")).is_err());
        assert!(check_setting(&desc, &s, "chip.leveling_mcu", &json!("simulated")).is_ok());
        assert!(check_setting(&desc, &s, "chip.mcu", &json!("emulated")).is_ok());
    }
}
