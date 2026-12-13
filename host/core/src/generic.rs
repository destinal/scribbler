//! Generic Klipper printers (F5, stage 1): a printer of the user's own - a Voron, a Trident, a modified
//! Ender - on a common Linux board with common controller boards, made from the user's own files:
//!
//! - the host computer's SD card image (`sd-image`, boards.json; the BTT CB1 for now: the "h616" board's
//!   variant "cb1", qemu/hw/arm/h616.c's `btt-cb1` machine, which starts from the card). The image is
//!   copied and given the size of a card (a power of two, 8 GiB at least: what QEMU's SD card takes);
//!   the image's own first start grows its file system into the rest, as on a new card;
//! - the printer's printer.cfg (`cfg=FILE`): copied once, now, into the card's printer_data/config, as
//!   the user would copy it onto their card - the user's file, placed, never touched by this program
//!   afterwards (printer.cfg stays vanilla). The machine the simulator moves is read from it at each
//!   start, as for every printer that follows its printer.cfg;
//! - each controller chip's Klipper firmware (`fw.NAME=klipper.bin`, NAME as printer.cfg names the chip:
//!   `[mcu]` is "mcu", `[mcu EBBCan]` "EBBCan"), kept in the printer's fw/ as NAME.bin. How each chip runs is
//!   the hardware file's to say, drafted from printer.cfg when the printer is made (`hw::netlist::own`):
//!   emulated where the family has an emulated model (the STM32F401 and F446), simulated where it has none
//!   (`simchips::simulated_only`); `create`'s run= chooses (simulated on this model with --unproven too).
//!
//! What is put on the card besides, as for every printer made with it: adb (nocry-adbd and a unit of
//! ours, `sovol::add_adb`; on by default, chosen only when the printer is made). Nothing else: no
//! network or CAN configuration is written - a chip on CAN needs the image's can0 brought up the way its
//! user does it on the real computer.
//!
//! Chips on CAN (`canbus_uuid` in printer.cfg): a USB-CAN adapter (candleLight, Linux's gs_usb) in the
//! board's USB socket, its bus joined to each such chip's emulator (`board_can_args`, `chip_can_args`;
//! qemu/hw/arm/usb_can.c, klipper_sim_can.c.inc), at the bit rate the chip's firmware was built for.

use crate::machine::Machine;
use crate::runner::{Chip, NO_UART};
use anyhow::{anyhow, bail, Context, Result};
use serde_json::{json, Value};
use std::ffi::OsString;
use std::path::{Path, PathBuf};

/// The image kind of boards.json: a whole SD card's image, as its user writes it to a card.
pub const KIND: &str = "sd-image";

/// The smallest card made: 8 GiB (BTT's CB1 images ask for 8 GB or more).
const CARD_MIN: u64 = 8 << 30;

/// Whether a model is a generic Klipper printer (models.json "generic": true).
pub fn is_generic(model: &Value) -> bool {
    model["generic"] == true
}

/// A Raspberry Pi's 40-pin header UART as printer.cfg names it (the PL011 with Bluetooth off, as MainsailOS has it).
fn pi_header_uart(serial: &str) -> bool {
    matches!(serial.trim(), "/dev/ttyAMA0" | "/dev/serial0")
}

/// Whether printer.cfg puts a chip on the Raspberry Pi's 40-pin header UART: the PL011 with Bluetooth off, or the mini
/// UART (ttyS0) where Bluetooth keeps the PL011, as on DietPi.
fn header_uart_chip(cfg: &Path, chip: &str) -> bool {
    crate::cfg::read(cfg)
        .iter()
        .filter(|(s, _)| if chip == "mcu" { s.as_str() == "mcu" } else { s.strip_prefix("mcu ").map(str::trim) == Some(chip) })
        .any(|(_, sec)| sec.get("serial").is_some_and(|v| pi_header_uart(v) || v.trim() == "/dev/ttyS0"))
}

/// The options of `create` that are a generic printer's: cfg=FILE, fw.NAME=FILE, network=KIND, wifi_network=NAME,
/// first_boot=unattended and dietpi_software=ID,ID (a DietPi card's unattended first start).
pub fn is_option(key: &str) -> bool {
    key == "cfg"
        || key.starts_with("fw.")
        || key == "network"
        || key == "wifi_network"
        || key == "first_boot"
        || key == "dietpi_software"
        || key == "usb_driver"
}

/// usb_driver=dwc2: the Pi's USB port on the mainline dwc2 driver (`rpiboot::FirstStart::usb_dwc2`, TEMPORARY).
fn usb_dwc2_of(options: &Value) -> Result<bool> {
    match options["usb_driver"].as_str() {
        None | Some("") => Ok(false),
        Some("dwc2") => Ok(true),
        Some(o) => bail!("usb_driver={o}: \"dwc2\" (the mainline driver, as MainsailOS sets it) is the one there is"),
    }
}

/// first_boot=unattended (with dietpi_software=ID,ID: DietPi's software titles it installs): the DietPi titles; None
/// without it.
fn unattended_of(options: &Value) -> Result<Option<Vec<String>>> {
    let software: Vec<String> =
        options["dietpi_software"].as_str().unwrap_or("").split([',', ' ']).filter(|w| !w.is_empty()).map(str::to_string).collect();
    if let Some(w) = software.iter().find(|w| !w.chars().all(|c| c.is_ascii_alphanumeric())) {
        bail!("dietpi_software={w}: DietPi's software IDs are letters and digits (\"git\", \"python3\"; dietpi-software list)");
    }
    match options["first_boot"].as_str() {
        None | Some("") if software.is_empty() => Ok(None),
        None | Some("") => bail!("dietpi_software= goes with first_boot=unattended"),
        Some("unattended") => Ok(Some(software)),
        Some(o) => bail!("first_boot={o}: \"unattended\" (DietPi's unattended first start) is the one there is"),
    }
}

/// The network a new printer is made with (network=, else the model's) and, on Wi-Fi, the network it is set
/// up to join where its card is set up when it is made (a Raspberry Pi's: wifi_network=, "scribbler" if not given).
fn network_of(m: &Value, board: &crate::board::Board, options: &Value) -> Result<(String, Option<String>)> {
    let network = options["network"].as_str().or(m["network"].as_str()).unwrap_or("none").to_string();
    let kinds: Vec<&str> = m["networks"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    if !kinds.contains(&network.as_str()) {
        bail!("network={network}: this model's are {}", kinds.join(", "));
    }
    let rpi = board.image_kind() == crate::rpiboot::KIND;
    let ssid = options["wifi_network"].as_str();
    if let Some(s) = ssid.filter(|_| network != "wifi" || !rpi) {
        bail!("wifi_network={s}: only for a Raspberry Pi made with network=wifi");
    }
    if let Some(s) = ssid.filter(|s| !crate::rpiboot::WIFI_NETWORKS.iter().any(|(n, _)| n == s)) {
        bail!("wifi_network={s}: scribbler's networks are \"scribbler\" (WPA2, password \"scribbler\") and \"scribbler-open\"");
    }
    Ok((network.clone(), (network == "wifi" && rpi).then(|| ssid.unwrap_or("scribbler").to_string())))
}

/// The size of the card an image goes onto: a power of two, 8 GiB at least.
pub fn card_bytes(image_bytes: u64) -> u64 {
    image_bytes.max(CARD_MIN).next_power_of_two()
}

/// The chips of a printer.cfg, by the names it gives them ("mcu", "EBBCan"): every [mcu] and [mcu NAME]
/// but Klipper's own "rpi"/host process (`serial: /tmp/klipper_host_mcu`), which runs on the computer itself.
pub fn chips_of(cfg: &crate::cfg::Config) -> Vec<String> {
    cfg.iter()
        .filter(|(s, _)| *s == "mcu" || s.starts_with("mcu "))
        .filter(|(_, sec)| !sec.get("serial").is_some_and(|v| v.contains("klipper_host_mcu")))
        .map(|(s, _)| s.strip_prefix("mcu").unwrap_or(s).trim())
        .map(|n| if n.is_empty() { "mcu".to_string() } else { n.to_string() })
        .collect()
}

/// The firmware file given for a chip: fw.NAME as printer.cfg writes the name, or in another case.
fn firmware_option<'a>(options: &'a Value, chip: &str) -> Option<&'a str> {
    options.get(format!("fw.{chip}")).and_then(Value::as_str).or_else(|| {
        options.as_object()?.iter().find(|(k, _)| k.strip_prefix("fw.").is_some_and(|n| n.eq_ignore_ascii_case(chip)))?.1.as_str()
    })
}

/// What the New printer dialog shows of a generic printer's files while they are chosen (nothing is
/// copied): for each chip printer.cfg names, how Klipper finds it ("serial" or "canbus_uuid"), the
/// firmware file given for it (`options` as `create` takes them: fw.NAME) and what that file is for -
/// its "mcu" (the dictionary's), the "board" of the parts library with that chip, whether scribbler
/// can run it ("runs"), or "problem" in plain words.
pub fn read(cfg: &Path, options: &Value) -> Value {
    if !cfg.is_file() {
        return json!({"ok": false, "error": format!("{}: no such file", cfg.display())});
    }
    let text = crate::cfg::read(cfg);
    let names = chips_of(&text);
    if names.is_empty() {
        return json!({"ok": false, "error": "This printer.cfg has no [mcu] section: no controller board to run."});
    }
    let chips: Vec<Value> = names
        .iter()
        .map(|name| {
            let sec = text
                .iter()
                .find(
                    |(s, _)| if name == "mcu" { s.as_str() == "mcu" } else { s.strip_prefix("mcu ").map(str::trim) == Some(name.as_str()) },
                )
                .map(|(_, sec)| sec);
            let serial = sec.and_then(|s| s.get("serial")).map(|v| v.trim().to_string());
            let uuid = sec.and_then(|s| s.get("canbus_uuid")).map(|v| v.trim().to_string()).filter(|u| !u.is_empty());
            let mut c = json!({"name": name, "serial": serial, "canbus_uuid": uuid, "on_can": uuid.is_some()});
            let Some(file) = firmware_option(options, name) else {
                return c;
            };
            c["file"] = json!(file);
            let mcu = crate::firmware::dictionary(Path::new(file)).and_then(|d| d["config"]["MCU"].as_str().map(str::to_string));
            let Some(mcu) = mcu else {
                c["problem"] = json!("Not a Klipper firmware (it has no Klipper dictionary).");
                return c;
            };
            c["mcu"] = json!(mcu);
            match crate::cfg::generic_family(&mcu) {
                Some(family) => {
                    c["family"] = json!(family);
                    let board = crate::hw::library::list("boards").into_iter().filter(|(id, b)| {
                        !id.starts_with("creality/")
                            && !crate::hw::netlist::unknown::is_chip_board(id)
                            && b["chips"].as_array().is_some_and(|cs| cs.iter().any(|ch| ch["family"] == family))
                    });
                    let boards: Vec<_> = board.collect();
                    if let [(_, b)] = boards[..] {
                        c["board"] = b["name"].clone();
                    }
                    if uuid.is_none() && !serial.as_deref().is_some_and(|s| s.contains("usb-") || pi_header_uart(s)) {
                        c["problem"] = json!(
                            "scribbler runs this chip on USB, on CAN or on a Raspberry Pi's header UART (/dev/ttyAMA0, /dev/serial0); printer.cfg has it on another serial line."
                        );
                    } else {
                        c["runs"] = json!(true);
                    }
                }
                None => c["problem"] = json!(format!("A firmware for {mcu}: scribbler can't run that chip on a generic printer yet.")),
            }
            c
        })
        .collect();
    json!({"ok": true, "chips": chips})
}

/// What a printer is made of, checked before anything is copied.
pub struct Plan {
    pub image: PathBuf,
    pub cfg: PathBuf,
    /// (the chip's printer.cfg name, its firmware file, what the firmware's dictionary says it is for)
    pub chips: Vec<(String, PathBuf, String)>,
}

/// Checks a generic printer's files (`create`'s source and options): the image is a card's with the
/// board's loader on it, printer.cfg is there and names its chips, each chip has a Klipper firmware.
pub fn plan(m: &Value, source: Option<&Path>, options: &Value, say: &dyn Fn(&str)) -> Result<Plan> {
    let image = match source {
        Some(f) => f.to_path_buf(),
        None => crate::firmware::for_model(m, say)?,
    };
    if crate::board::Board::of_model(m).is_some_and(|b| b.image_kind() == crate::rpiboot::KIND) {
        if !crate::rpiboot::is_image(&image) {
            bail!(
                "{} is not a Raspberry Pi SD card image (an MBR, a FAT boot partition with bootcode.bin, start.elf and config.txt): \
                 give the card's .img (unpacked, not .img.xz)",
                image.display()
            );
        }
    } else if !crate::sovol::is_image(&image) {
        bail!(
            "{} is not an SD card image with the board's loader on it (an MBR, the SPL at 8 KiB): give the card's .img (unpacked, not .img.xz)",
            image.display()
        );
    }
    let cfg = options["cfg"].as_str().filter(|c| !c.is_empty()).map(PathBuf::from).ok_or_else(|| {
        anyhow!("cfg=FILE: the printer's printer.cfg (it is copied onto the card once, as you would copy it, and never changed afterwards)")
    })?;
    if !cfg.is_file() {
        bail!("cfg={}: no such file", cfg.display());
    }
    let text = crate::cfg::read(&cfg);
    let names = chips_of(&text);
    if names.is_empty() {
        bail!("{} names no controller chip ([mcu])", cfg.display());
    }
    for k in options.as_object().into_iter().flatten().filter_map(|(k, _)| k.strip_prefix("fw.")) {
        if !names.iter().any(|n| n.eq_ignore_ascii_case(k)) {
            bail!("fw.{k}: printer.cfg has no chip \"{k}\" (its chips: {})", names.join(", "));
        }
    }
    let mut chips = Vec::new();
    let mut missing = Vec::new();
    for name in &names {
        let Some(file) = firmware_option(options, name) else {
            missing.push(format!("fw.{name}=klipper.bin"));
            continue;
        };
        let file = PathBuf::from(file);
        let mcu = crate::firmware::dictionary(&file)
            .and_then(|d| d["config"]["MCU"].as_str().map(str::to_string))
            .ok_or_else(|| anyhow!("fw.{name}={}: not a Klipper firmware (no dictionary in it)", file.display()))?;
        chips.push((name.clone(), file, mcu));
    }
    if !missing.is_empty() {
        bail!("each chip of printer.cfg needs its Klipper firmware, the file flashed into it: {}", missing.join(" "));
    }
    Ok(Plan { image, cfg, chips })
}

/// Stores a file in the card's system (its second partition) with the owner of the folder it goes into,
/// as the user copying it there would leave it. Folders that are missing are made with that owner too.
pub fn put_file(card: &Path, path: &str, bytes: &[u8]) -> Result<()> {
    let offset = crate::disk::mbr_partition(card, 2).context("the card has no second partition (its system)")?;
    crate::disk::Fs { image: card, offset }.settle()?;
    let part = ext4fs::Part::open(card, offset, None, true).with_context(|| format!("opening {}", card.display()))?;
    let mut fs = ext4fs::Fs::open_rw(Box::new(part)).map_err(|e| anyhow!("the card's system cannot be written to here: {e}"))?;
    let dir = path.rsplit_once('/').map(|(d, _)| d).filter(|d| !d.is_empty()).unwrap_or("/");
    // the nearest folder that is there: whose the new ones and the file are
    let mut at = dir.to_string();
    let owner = loop {
        if let Ok(st) = fs.stat_path(&at) {
            break (st.uid, st.gid);
        }
        match at.rsplit_once('/') {
            Some((up, _)) if !up.is_empty() => at = up.to_string(),
            _ => break (0, 0),
        }
    };
    fs.mkdir_all(dir, 0o755, owner.0, owner.1).map_err(|e| anyhow!("could not make {dir} on the card: {e}"))?;
    fs.write_file(path, &mut std::io::Cursor::new(bytes), 0o644, owner.0, owner.1)
        .map_err(|e| anyhow!("could not store {path} on the card: {e}"))?;
    fs.sync()?;
    Ok(())
}

/// The printer being made: its folder, id, name and model's id (`machine::create_with`).
pub struct NewPrinter<'a> {
    pub dir: &'a Path,
    pub id: &'a str,
    pub name: &'a str,
    pub model_id: &'a str,
}

/// Makes a generic printer in `p.dir` (`machine::create_with`, which removes the folder again on an error).
pub fn new_printer(
    p: NewPrinter,
    m: &Value,
    source: Option<&Path>,
    options: &Value,
    adbd: Option<&Path>,
    say: &dyn Fn(&str),
) -> Result<()> {
    let NewPrinter { dir, id, name, model_id } = p;
    let plan = plan(m, source, options, say)?;
    let board = crate::board::Board::of_model(m).ok_or_else(|| anyhow!("the model's board is unknown"))?;
    let (network, wifi) = network_of(m, &board, options)?;
    if (unattended_of(options)?.is_some() || usb_dwc2_of(options)?) && board.image_kind() != crate::rpiboot::KIND {
        bail!("first_boot= and usb_driver=: only for a Raspberry Pi's card");
    }
    let card = dir.join("disk.img");
    say(&format!("copying {}", plan.image.file_name().unwrap_or_default().to_string_lossy()));
    crate::machine::copy_sparse(&plan.image, &card, say)?;
    let bytes = card_bytes(std::fs::metadata(&card)?.len());
    std::fs::OpenOptions::new().write(true).open(&card)?.set_len(bytes)?;
    say(&format!("an SD card of {} GiB (the image's first start grows its system into it)", bytes >> 30));
    // printer.cfg, where the image's Klipper reads it: once, as the user would copy it
    let (home, _) = board.data_home().ok_or_else(|| anyhow!("the board has no home folder for printer_data (boards.json data.dir)"))?;
    // (DietPi's user is "dietpi", where Raspberry Pi OS and MainsailOS have "pi")
    let own_home = (crate::rpiboot::card_system(&card) == Some(crate::rpiboot::CardSystem::DietPi)).then_some(crate::rpiboot::DIETPI_HOME);
    let home = own_home.unwrap_or(home);
    let at = format!("{home}/printer_data/config/printer.cfg");
    put_file(&card, &at, &std::fs::read(&plan.cfg)?)?;
    say(&format!("printer.cfg: {} copied to {at} on the card (it is yours: never changed by this program)", plan.cfg.display()));
    // each chip's firmware, under its printer.cfg name
    let fw = dir.join("fw");
    std::fs::create_dir_all(&fw)?;
    let mut programs = serde_json::Map::new();
    for (chip, file, mcu) in &plan.chips {
        std::fs::copy(file, fw.join(format!("{chip}.bin"))).with_context(|| format!("copying {}", file.display()))?;
        let sha = crate::firmware::file_sha256(file)?;
        say(&format!("chip {chip}: {} (Klipper for {mcu})", file.display()));
        programs.insert(chip.clone(), json!({"file": format!("{chip}.bin"), "from": file.file_name().unwrap_or_default().to_string_lossy(), "mcu": mcu, "sha256": sha}));
    }
    if let Some(adbd) = adbd {
        crate::sovol::add_adb(&card, dir, adbd, None, false)?;
        say("adb: a unit on the printer runs nocry-adbd on port 5555 of its network");
    }
    // a Raspberry Pi: its card set up as a person sets up a new card before the first start (the printer's copy
    // only): the Wi-Fi network, and a login on the serial console unless a board is wired to the header's UART
    let mut card_setup = Value::Null;
    if board.image_kind() == crate::rpiboot::KIND {
        let header_board = plan.chips.iter().map(|(chip, _, _)| chip).find(|chip| header_uart_chip(&plan.cfg, chip));
        let unattended = unattended_of(options)?;
        let setup = crate::rpiboot::FirstStart {
            wifi: wifi.as_deref(),
            serial_console: header_board.is_none(),
            unattended: unattended.as_deref(),
            usb_dwc2: usb_dwc2_of(options)?,
        };
        let said = crate::rpiboot::first_start_files(&card, &setup)?;
        said.iter().for_each(|l| say(l));
        card_setup = json!({"done": said, "serial_console": header_board.is_none(),
                            "how": "set on the printer's copy of the card before its first start, in the files a person edits by hand; the system is a normal one and nothing inside it is changed"});
        if let Some(chip) = header_board {
            card_setup["serial_console_off"] =
                json!(format!("chip \"{chip}\" is on the 40-pin header's UART, which the serial console would use"));
        }
    }
    let mut meta = json!({"name": name, "model": model_id, "created": crate::machine::now(),
                          "firmware": plan.image.file_name().unwrap_or_default().to_string_lossy(),
                          "config_from": plan.cfg.file_name().unwrap_or_default().to_string_lossy(),
                          "chip_programs": programs, "mods": {},
                          "settings": {"network": network, "chips": crate::simchips::SIMULATED}});
    if adbd.is_some() {
        meta["settings"]["adb"] = json!(true);
    }
    if let Some(ssid) = &wifi {
        let how = if own_home.is_some() {
            "DietPi's way: dietpi-wifi.txt and dietpi.txt on the card"
        } else {
            "Raspberry Pi Imager's way: cloud-init's network-config on the card"
        };
        meta["wifi_setup"] = json!({"network": ssid, "how": how});
    }
    if !card_setup.is_null() {
        meta["card_setup"] = card_setup;
    }
    if let Some(home) = own_home {
        meta["data_home"] = json!(home);
    }
    let mut mach = Machine { id: id.to_string(), dir: dir.to_path_buf(), meta };
    mach.save()?;
    if let Some(note) = mach.prepare_new()? {
        say(&note);
    }
    // its hardware file: drafted from its printer.cfg (`hw::netlist::own`)
    crate::hw::netlist::own::at_create(&mut mach, say)?;
    say("ready");
    Ok(())
}

/// A chip whose line to the board is a CAN bus (`runner::chips`: neither on a UART nor on USB).
pub fn on_can(c: &Chip) -> bool {
    c.uart == NO_UART && !c.usb
}

/// The endpoint of a CAN chip's side of the bus.
fn can_end(c: &Chip) -> String {
    format!("{}-can", c.name)
}

/// The bit rate of the CAN chips of a printer's description: their firmware's (CANBUS_FREQUENCY), the first
/// one's; 1 Mbit/s where none says.
fn can_bitrate(desc: &Value) -> u64 {
    desc["mcus"].as_array().into_iter().flatten().find_map(|m| m["can_bitrate"].as_u64()).unwrap_or(1_000_000)
}

/// What a CAN chip's emulator gets besides a chip's own: its controller joined to the bus by a socket.
pub fn chip_can_args(c: &Chip, ends: &mut crate::qmp::Endpoints) -> Vec<OsString> {
    if !on_can(c) {
        return Vec::new();
    }
    vec!["-machine".into(), "can=bus".into(), "-chardev".into(), ends.get(&can_end(c)).qemu_chardev_server("bus").into()]
}

/// What the board's emulator gets for the printer's chips on CAN: a USB-CAN adapter (candleLight) in its
/// USB socket whose bus has those chips on it, at their firmware's bit rate.
/// `bus`: the bus and the port of the socket it is in (`Board::can_bus`).
pub fn board_can_args(dir: &Path, chips: &[Chip], bus: Option<(&str, &str)>, ends: &mut crate::qmp::Endpoints) -> Vec<OsString> {
    let can: Vec<&Chip> = chips.iter().filter(|c| on_can(c)).collect();
    let Some((bus, port)) = bus.filter(|_| !can.is_empty()) else { return Vec::new() };
    let desc: Value = std::fs::read(dir.join("printer.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or(Value::Null);
    let mut a: Vec<OsString> = Vec::new();
    for c in &can {
        a.push("-chardev".into());
        a.push(ends.get(&can_end(c)).qemu_chardev(&format!("can-{}", c.name), 500).into());
    }
    let units: Vec<String> = can.iter().map(|c| format!("can-{}", c.name)).collect();
    a.push("-device".into());
    a.push(format!("scribbler-usb-can,id=can0,bus={bus},port={port},bitrate={},units={}", can_bitrate(&desc), units.join(":")).into());
    a
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dietpi_unattended_first_start_options() {
        assert_eq!(unattended_of(&json!({})).unwrap(), None);
        assert_eq!(unattended_of(&json!({"first_boot": "unattended"})).unwrap(), Some(vec![]));
        assert_eq!(
            unattended_of(&json!({"first_boot": "unattended", "dietpi_software": "git,python3"})).unwrap(),
            Some(vec!["git".to_string(), "python3".to_string()])
        );
        assert!(unattended_of(&json!({"dietpi_software": "git"})).is_err(), "only with first_boot=unattended");
        assert!(unattended_of(&json!({"first_boot": "unattended", "dietpi_software": "git;rm"})).is_err());
        assert!(unattended_of(&json!({"first_boot": "later"})).is_err());
    }

    #[test]
    fn cards_are_a_power_of_two() {
        assert_eq!(card_bytes(5_337_251_840), 8 << 30);
        assert_eq!(card_bytes(9 << 30), 16 << 30);
        assert_eq!(card_bytes(1), 8 << 30);
    }

    #[test]
    fn the_voron_names_its_two_chips() {
        let dir = std::env::temp_dir().join(format!("scribbler-generic-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let cfg = dir.join("printer.cfg");
        std::fs::write(&cfg, include_str!("generic/voron24-octopus-ebb36.cfg")).unwrap();
        let text = crate::cfg::read(&cfg);
        assert_eq!(chips_of(&text), ["mcu", "EBBCan"]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn options() {
        assert!(is_option("cfg") && is_option("fw.mcu") && is_option("fw.EBBCan") && !is_option("chips"));
        let o = json!({"fw.mcu": "a.bin", "fw.ebbcan": "b.bin"});
        assert_eq!(firmware_option(&o, "mcu"), Some("a.bin"));
        assert_eq!(firmware_option(&o, "EBBCan"), Some("b.bin"));
        assert_eq!(firmware_option(&o, "other"), None);
    }

    /// A stand-in firmware file: only a dictionary (what cfg.rs reads of one); never run.
    fn dict_only(config: Value) -> Vec<u8> {
        use std::io::Write;
        let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
        z.write_all(json!({"config": config}).to_string().as_bytes()).unwrap();
        z.finish().unwrap()
    }

    #[test]
    fn the_dialog_reads_each_chip_and_what_its_firmware_is_for() {
        let dir = std::env::temp_dir().join(format!("scribbler-generic-read-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let cfg = dir.join("printer.cfg");
        std::fs::write(&cfg, include_str!("generic/voron24-octopus-ebb36.cfg")).unwrap();
        let (octopus, ebb, other, junk) = (dir.join("o.bin"), dir.join("e.bin"), dir.join("x.bin"), dir.join("j.bin"));
        std::fs::write(&octopus, dict_only(json!({"MCU": "stm32f446xx"}))).unwrap();
        std::fs::write(&ebb, dict_only(json!({"MCU": "stm32g0b1xx"}))).unwrap();
        std::fs::write(&other, dict_only(json!({"MCU": "lpc1769"}))).unwrap();
        std::fs::write(&junk, b"not a firmware").unwrap();
        // printer.cfg alone: the two chips, how Klipper finds each
        let r = read(&cfg, &json!({}));
        let c = &r["chips"];
        assert_eq!(
            (&c[0]["name"], &c[0]["on_can"], &c[1]["name"], &c[1]["canbus_uuid"]),
            (&json!("mcu"), &json!(false), &json!("EBBCan"), &json!("4b194b3a6c2d"))
        );
        assert!(c[0]["serial"].as_str().unwrap().contains("usb-Klipper_stm32f446xx") && c[0].get("file").is_none());
        // the firmware files: what each is for, the board with that chip, whether it runs
        let r = read(&cfg, &json!({"fw.mcu": octopus, "fw.EBBCan": ebb}));
        let c = &r["chips"];
        assert_eq!(
            (&c[0]["mcu"], &c[0]["board"], &c[0]["runs"]),
            (&json!("stm32f446xx"), &json!("BigTreeTech Octopus v1.1 (STM32F446)"), &json!(true))
        );
        // (the library has two boards with a G0B1 - the EBB36 and the SKR Mini E3 V3.0: the firmware alone does not
        // tell which, so none is named; the import tells them apart by the configuration's pins)
        assert_eq!((&c[1]["family"], &c[1]["board"], &c[1]["runs"]), (&json!("stm32g0b1"), &Value::Null, &json!(true)));
        // another chip's firmware, a file that is not one: said
        let r = read(&cfg, &json!({"fw.mcu": other, "fw.EBBCan": junk}));
        assert!(r["chips"][0]["problem"].as_str().unwrap().contains("lpc1769"));
        assert_eq!(r["chips"][1]["problem"], "Not a Klipper firmware (it has no Klipper dictionary).");
        // no such printer.cfg
        assert_eq!(read(&dir.join("none.cfg"), &json!({}))["ok"], false);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_voron_described() {
        let dir = std::env::temp_dir().join(format!("scribbler-generic-desc-{}", std::process::id()));
        let fw = dir.join("fw");
        std::fs::create_dir_all(&fw).unwrap();
        let cfg = dir.join("printer.cfg");
        std::fs::write(&cfg, include_str!("generic/voron24-octopus-ebb36.cfg")).unwrap();
        std::fs::write(fw.join("mcu.bin"), dict_only(json!({"MCU": "stm32f446xx"}))).unwrap();
        std::fs::write(fw.join("EBBCan.bin"), dict_only(json!({"MCU": "stm32g0b1xx", "CANBUS_FREQUENCY": 1000000}))).unwrap();
        let model = crate::machine::model("generic-cb1").unwrap();
        let (d, _) = crate::cfg::describe_with(&cfg, Some(&fw), &crate::cfg::Hints::of_model(&model)).unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        let mcus = d["mcus"].as_array().unwrap();
        // the Octopus on USB, with the number its by-id name has; the EBB36 on CAN by its canbus_uuid, at its firmware's rate
        assert_eq!((mcus[0]["family"].as_str(), mcus[0]["uid"].as_str()), (Some("stm32f446"), Some("3A0028001951303439363932")), "{d:#}");
        assert_eq!(
            (mcus[1]["family"].as_str(), mcus[1]["canbus_uuid"].as_str(), mcus[1]["can_bitrate"].as_u64()),
            (Some("stm32g0b1"), Some("4b194b3a6c2d"), Some(1_000_000))
        );
        assert!(crate::simchips::on_can(&mcus[1]) && !crate::simchips::on_can(&mcus[0]));
        // the thermistors on their converters' inputs: the bed's PF3 (ADC3 IN9), the hot end's PA3 on the EBB36 (IN3)
        let text = d.to_string();
        assert!(text.contains("\"adc_channel\":73") && text.contains("\"adc_channel\":3"), "{d:#}");
    }

    #[test]
    fn an_adxl345_on_the_octopuss_exp2_header() {
        // one board: the sensor on the Octopus's SPI1 (EXP2, select PA4), the bus named by its number
        let dir = std::env::temp_dir().join(format!("scribbler-generic-exp2-{}", std::process::id()));
        let fw = dir.join("fw");
        std::fs::create_dir_all(&fw).unwrap();
        let cfg = dir.join("printer.cfg");
        let text = "[mcu]\nserial: /dev/serial/by-id/usb-Klipper_stm32f446xx_3A0028001951303439363932-if00\n\
                    [printer]\nkinematics: corexy\n[adxl345]\ncs_pin: PA4\nspi_bus: spi1\n\
                    [resonance_tester]\naccel_chip: adxl345\nprobe_points: 150, 150, 20\n";
        std::fs::write(&cfg, text).unwrap();
        std::fs::write(fw.join("mcu.bin"), dict_only(json!({"MCU": "stm32f446xx"}))).unwrap();
        let model = crate::machine::model("generic-cb1").unwrap();
        let (d, _) = crate::cfg::describe_with(&cfg, Some(&fw), &crate::cfg::Hints::of_model(&model)).unwrap();
        assert_eq!(d["accels"], json!([{"type": "adxl345", "cs": "0:PA4", "bus": 1, "map": [1, 2, 3], "feels": "xy"}]), "{d:#}");
        assert!(d.get("accel").is_none());
        // the import puts it on the board's EXP2 header, as a sensor on a hardware SPI bus
        let o = crate::hw::netlist::draft::Options {
            firmware: [("mcu".to_string(), fw.join("mcu.bin"))].into_iter().collect(),
            ..Default::default()
        };
        let draft = crate::hw::netlist::draft::draft(&cfg, &o);
        let _ = std::fs::remove_dir_all(&dir);
        let draft = draft.unwrap();
        let part = draft.file["parts"]["adxl345"].clone();
        assert_eq!((&part["is"], &part["on"]), (&json!("accel/adxl345-spi"), &json!("main.EXP2")), "{part:#}");
    }

    #[test]
    fn the_can_bus_joins_the_board_and_the_chip() {
        let dir = std::env::temp_dir().join(format!("scribbler-generic-can-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("printer.json"), json!({"mcus": [{"name": "mcu"}, {"name": "EBBCan", "can_bitrate": 500000}]}).to_string())
            .unwrap();
        let mut ends = crate::qmp::Endpoints::new(&dir);
        let usb = Chip { n: 0, name: "mcu".into(), firmware: "mcu.bin".into(), uart: NO_UART, usb: true, stand_in_as: None, loader: None };
        let can =
            Chip { n: 1, name: "EBBCan".into(), firmware: "EBBCan.bin".into(), uart: NO_UART, usb: false, stand_in_as: None, loader: None };
        let line = |a: Vec<OsString>| a.iter().map(|s| s.to_string_lossy().to_string()).collect::<Vec<_>>().join(" ");
        assert!(chip_can_args(&usb, &mut ends).is_empty());
        assert!(line(chip_can_args(&can, &mut ends)).starts_with("-machine can=bus -chardev "));
        let board = line(board_can_args(&dir, &[usb.clone(), can.clone()], Some(("usb-bus.1", "1")), &mut ends));
        assert!(
            board.contains(",id=can-EBBCan,")
                && board.ends_with("-device scribbler-usb-can,id=can0,bus=usb-bus.1,port=1,bitrate=500000,units=can-EBBCan"),
            "{board}"
        );
        assert!(board_can_args(&dir, &[usb], Some(("usb-bus.1", "1")), &mut ends).is_empty());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_can_chip_is_neither_on_a_uart_nor_on_usb() {
        let c = |uart, usb| Chip { n: 1, name: "EBBCan".into(), firmware: "EBBCan.bin".into(), uart, usb, stand_in_as: None, loader: None };
        assert!(on_can(&c(NO_UART, false)));
        assert!(!on_can(&c(NO_UART, true)) && !on_can(&c(1, false)));
    }
}
