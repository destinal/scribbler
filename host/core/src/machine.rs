//! The printers: each a directory under the work directory's "machines" with machine.json (name,
//! model, mods, settings), disk.img (its eMMC), cfg/ and fw/ (the Klipper configuration and the
//! chips' firmware as its firmware ships them), printer.json (the simulator's description, made
//! at each start from the configuration then in force) and, while started, its run directory.

use crate::board::Board;
use crate::qmp::{ask, Endpoints, Qmp};
use crate::{allwinner, cfg, cfs, disk, firmware, mods, nano, paths, proto};
use anyhow::{anyhow, bail, Context, Result};
use indexmap::IndexMap;
use serde_json::{json, Value};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

/// Of a started printer with a network, reachable on this computer at net_port, +1, ...: its web
/// page, Creality's LAN protocol, and Fluidd and Moonraker where installed.
pub const GUEST_PORTS: [u16; 4] = [80, 9999, 4408, 7125];

/// The printer's ports added since GUEST_PORTS, each at a port of this computer of its own
/// (the machine's "net_more": {"4409": port}), so that the ports printers already had stay as
/// they were: Mainsail beside Fluidd, as SimpleAF puts it; and the printer's SSH server, where
/// its firmware runs one (`ssh -p PORT root@127.0.0.1`, the port in status's net_more under "22");
/// and the camera's stream, where the firmware serves one on 8080 (mjpg_streamer or ustreamer: the
/// K1 family's, OpenCreator's on the Creator 5 - http://127.0.0.1:PORT/?action=stream, net_more "8080").
pub const MORE_GUEST_PORTS: [u16; 3] = [4409, SSH_GUEST_PORT, CAMERA_GUEST_PORT];

/// The SSH server's port on a printer: forwarded, and no web page.
pub const SSH_GUEST_PORT: u16 = 22;

/// The camera streamer's port on a printer: forwarded, and no web page of its own (a stream).
pub const CAMERA_GUEST_PORT: u16 = 8080;

/// The printer's setting for a system of the user's own, started in place of the one on its disk
/// (`set ID kernel=FILE`, the Ingenic X2000E boards), and the copy of that file in the printer's folder.
pub const OWN_KERNEL: &str = "kernel";
pub const OWN_KERNEL_FILE: &str = "own-kernel.uimage";

/// Whether `image` is a kernel the board's emulator can start by itself: a legacy uImage that the
/// loader does not have to unpack (x2000.c). The error completes "FILE ...".
pub fn check_own_kernel(image: &[u8]) -> std::result::Result<(), String> {
    if image.len() < 64 || image[..4] != [0x27, 0x05, 0x19, 0x56] {
        return Err("is not a uImage (a kernel image with U-Boot's 64-byte header)".into());
    }
    if image[31] != 0 {
        return Err("is a uImage the loader would have to unpack; only one that unpacks itself can be started".into());
    }
    let size = u32::from_be_bytes([image[12], image[13], image[14], image[15]]) as usize;
    if size > image.len() - 64 {
        return Err("is cut short".into());
    }
    Ok(())
}

/// The setting `ports`: the printer's TCP ports to bring to this computer beside the usual ones,
/// "5560,8000" (or a list of numbers); "off" or nothing: none. At most eight.
pub fn check_ports(v: &Value) -> std::result::Result<Vec<u16>, String> {
    let words: Vec<String> = match v {
        Value::Array(a) => a.iter().map(|x| x.as_str().map(str::to_string).unwrap_or_else(|| x.to_string())).collect(),
        Value::Number(n) => vec![n.to_string()],
        Value::String(t) if t == "off" || t.is_empty() => Vec::new(),
        Value::String(t) => t.split(',').map(|w| w.trim().to_string()).collect(),
        _ => return Err("ports: port numbers of the printer, comma-separated (ports=5560,8000), or off".into()),
    };
    let mut list: Vec<u16> = Vec::new();
    for w in words {
        let p = w.parse::<u16>().ok().filter(|p| *p != 0).ok_or_else(|| format!("ports: \"{w}\" is not a port number (1 to 65535)"))?;
        if GUEST_PORTS.contains(&p) || MORE_GUEST_PORTS.contains(&p) {
            return Err(format!("ports: the printer's port {p} is on this computer already (see status)"));
        }
        if !list.contains(&p) {
            list.push(p);
        }
    }
    if list.len() > 8 {
        return Err("ports: at most eight".into());
    }
    Ok(list)
}

/// Where the ports of MORE_GUEST_PORTS are given from (below them: net_port's, from 8401 up)
const MORE_PORTS_FROM: u64 = 8701;

/// The stock configuration and its mods, which the machine is described from with setting
/// hardware=stock (`Machine::hardware_config`).
pub const HARDWARE_CFG: &str = "cfg-hw";
/// In cfg-now, where fitted parts' lines were added to the description's copy of printer.cfg:
/// printer.cfg as the printer itself has it (not a .cfg: nothing that reads the folder's
/// configuration files takes it).
pub const AS_ON_PRINTER: &str = "printer.cfg.as-on-printer";

/// Where Klipper writes its log, in the order looked for - the one place for the CLI's `log`,
/// the window's Logs tab, `logs`, the report and the annotation of Klipper's lines: on the
/// printer (through adb), and below the data directory in the printer's storage.
/// OpenCreator from Scratch (the Creator 5) names it printer.log, in its own folder; the
/// Snapmaker U1 keeps it in another partition, linked back.
pub const KLIPPER_LOGS: [&str; 6] = [
    "/usr/data/printer_data/logs/klippy.log",
    "/mnt/UDISK/printer_data/logs/klippy.log",
    "/cxsw/printer_data/logs/klippy.log",
    "/home/*/printer_data/logs/klippy.log",
    "/usr/data/opencreator/klipper/logs/printer.log",
    "/oem/klippylogs/klippy.log",
];
pub const KLIPPER_LOGS_STORED: [&str; 3] =
    ["printer_data/logs/klippy.log", "opencreator/klipper/logs/printer.log", "klippylogs/klippy.log"];
/// In cfg-now: the names of the files in the printer's configuration folder at the last start.
pub const NAMES: &str = "names.txt";

/// The one line said where fitted parts are not in the printer's own configuration.
pub fn fitted_notice(id: &str, parts: &[String]) -> String {
    format!("Fitted on the simulated printer, not in the printer's printer.cfg: {}. The firmware's configuration does not mention {} until you add the exported lines yourself (scribbler hw {id} export-config); scribbler does not write the printer's configuration.",
            parts.join(", "), if parts.len() == 1 { "it" } else { "them" })
}

pub fn models() -> Value {
    let mut all: Value = serde_json::from_str(include_str!("models.json")).expect("models.json");
    // a variant ("variant_of": the Creator 5 made from an OCFS package, `ocfs`) is its base model under an id,
    // a name, a firmware and words of its own: listed as a model, and the printer made of it is the base model
    let bases = all.as_array().cloned().unwrap_or_default();
    for m in all.as_array_mut().into_iter().flatten() {
        if let Some(base) = m["variant_of"].as_str().and_then(|b| bases.iter().find(|o| o["id"] == b && o["variant_of"].is_null())) {
            let mut whole = base.clone();
            for (k, v) in m.as_object().into_iter().flatten() {
                whole[k.as_str()] = v.clone();
            }
            *m = whole;
        }
    }
    all
}

pub fn model(id: &str) -> Option<Value> {
    models().as_array()?.iter().find(|m| m["id"] == id).cloned()
}

/// The models, each with whether its firmware is on this computer or can be fetched.
pub fn models_listed() -> Value {
    let mut all = models();
    // the operating systems a new one can have (`os_choice`; the firmware folders scanned once for all)
    let (plain, found) = (all.as_array().cloned().unwrap_or_default(), crate::os_choice::scan());
    for m in all.as_array_mut().unwrap() {
        m["systems"] = json!(crate::os_choice::choices_found(m["id"].as_str().unwrap_or(""), &plain, &found));
        let files: Vec<String> =
            m["firmware"]["files"].as_array().into_iter().flatten().filter_map(|s| s.as_str().map(str::to_string)).collect();
        let ocfs = crate::ocfs::is_variant(m);
        m["firmware_at_hand"] = json!(if ocfs { crate::ocfs::find_package(m).is_some() } else { firmware::find(&files).is_some() });
        // (an OCFS package named before its release is published: never downloaded, as it has no SHA-256 to check)
        m["can_fetch"] =
            json!((m["firmware"]["fetch"].is_string() || m["firmware"]["fetch"].is_object()) && (!ocfs || crate::ocfs::published(m)));
        // whether a printer of it can be made at all (a model the emulator cannot run yet says why not in "why")
        m["can_make"] = json!(m["state"] != "not yet" && m["pad"].is_string());
        if let Some(b) = Board::of_model(m) {
            if b.image_kind() == crate::flashforge::KIND && !crate::ocfs::is_variant(m) {
                // made from an owner's eMMC (a folder of dumps or an image) and a folder of the chips' firmware: chosen in the dialog
                m["source_needed"] = json!(["dumps", "image"]);
                m["chips_folder"] = json!(true);
            }
            m["board"] = b.summary();
            // a serial touch screen with a processor of its own (the Plus 4's): the version it is told by default (`serial_screen`)
            if b.serial_screen().is_some() {
                let (version, from) =
                    crate::serial_screen::program_version(&b, None).unwrap_or((crate::serial_screen::VERSION_FALLBACK, "default"));
                m["serial_screen"] = json!({"version": version, "version_from": from, "label": crate::serial_screen::program_label(&b, None),
                                            "image_says": crate::serial_screen::IMAGE_SAYS});
            }
        }
        // the boot loaders a new one can be given, the usual one first (none where the firmware brings its own)
        m["boot_loaders"] = json!(firmware::boot_loaders(m));
        // the window's "Developer access" for it (`developer::access`)
        m["developer"] = crate::developer::access(m);
        // the window's "Skip the first-start pages and calibration" for it (`first_start`)
        m["skip_setup"] = crate::first_start::offer(m);
    }
    // A printer with several firmware lines (each a model of its own here, as its files and
    // settings differ): every model of it lists them all, the printer's first line first.
    let listed = all.clone();
    for m in all.as_array_mut().unwrap() {
        let of = m["line_of"].as_str().or(m["id"].as_str()).unwrap_or("").to_string();
        let lines: Vec<Value> = listed
            .as_array()
            .into_iter()
            .flatten()
            .filter(|o| o["id"] == of.as_str() || o["line_of"] == of.as_str())
            .map(|o| json!({"id": o["id"], "line": o["line"], "state": o["state"]}))
            .collect();
        if lines.len() > 1 {
            m["lines"] = json!(lines);
        }
    }
    all
}

pub(crate) fn now() -> f64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0)
}

fn valid_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 80 && id.chars().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-')
}

pub(crate) fn slug(name: &str) -> String {
    let mut s = String::new();
    for c in name.to_lowercase().chars() {
        if c.is_ascii_alphanumeric() {
            s.push(c);
        } else if !s.ends_with('-') && !s.is_empty() {
            s.push('-');
        }
    }
    let s = s.trim_matches('-').chars().take(40).collect::<String>();
    let s = if s.is_empty() { "printer".to_string() } else { s };
    let mut out = s.clone();
    let mut n = 1;
    while paths::machines().join(&out).exists() {
        n += 1;
        out = format!("{s}-{n}");
    }
    out
}

fn tail(path: &Path, bytes: u64) -> Vec<u8> {
    let Ok(mut f) = std::fs::File::open(path) else { return Vec::new() };
    let len = f.seek(SeekFrom::End(0)).unwrap_or(0);
    let _ = f.seek(SeekFrom::Start(len.saturating_sub(bytes)));
    let mut out = Vec::new();
    let _ = f.read_to_end(&mut out);
    out
}

fn last_lines(text: &str, n: usize) -> String {
    let lines: Vec<&str> = text.lines().collect();
    lines[lines.len().saturating_sub(n)..].join("\n")
}

/// Fast heating's default: a heater at full power heats this many times faster.
pub const FAST_HEAT: f64 = 20.0;

/// A setting FOR TESTS ONLY, in no window: the boot stage of the Creator 5's Nations chips (eBoard, heater board, level
/// board) starts the application by itself when nobody has come for this many seconds of the chip's time after its
/// reset. FlashForge's real boot stage is not known to do this - what it does unwoken was never read, and the model
/// waits for ever (0, the default). It exists so that a recovery can be shown to hold either way (n32g4xx.c n32_leave()).
pub const N32_STAGE_TIMEOUT: &str = "n32_stage_timeout";

/// `n32_stage_timeout`, checked: whole seconds, 0 (never) to 3600.
pub fn check_stage_timeout(v: &Value) -> Result<Value> {
    let n = v.as_u64().or_else(|| v.as_str().and_then(|s| s.parse().ok())).filter(|n| *n <= 3600);
    let Some(n) = n else {
        bail!(
            "n32_stage_timeout (for tests only): seconds after which a Nations chip's boot stage starts the application on its own, \
               0..3600; 0 = it waits for ever, as modelled. FlashForge's real boot stage is not known to do this"
        )
    };
    Ok(json!(n))
}

/// The settings of the simulated heaters, checked: fast_heat (on|off, or how many times faster
/// a heater heats while Klipper holds it at full power, 2..100; on: FAST_HEAT) and heat_scale
/// (1..10: the whole heating and cooling curve that many times faster).
pub fn check_heat_setting(k: &str, v: &Value) -> Result<Value> {
    let n = v.as_f64().or_else(|| v.as_str().and_then(|s| s.trim().parse().ok()));
    if k == "fast_heat" {
        match (v.as_str().map(str::trim), v.as_bool(), n) {
            (Some("on"), ..) | (_, Some(true), _) => Ok(json!("on")),
            (Some("off"), ..) | (_, Some(false), _) => Ok(json!("off")),
            (_, _, Some(1.0)) => Ok(json!("off")),
            (_, _, Some(n)) if (2.0..=100.0).contains(&n) => Ok(json!(n)),
            _ => bail!("fast_heat: on (a heater at full power heats {FAST_HEAT} times faster, until Klipper backs it off near its target), off, or 2..100 (that many times)"),
        }
    } else {
        match n {
            Some(n) if (1.0..=10.0).contains(&n) => Ok(json!(n)),
            _ => bail!("heat_scale: 1..10 (every heater heats and cools that many times faster, at every power: its PID was not tuned for that; 1: real)"),
        }
    }
}

/// The Klipper chips the printer's attachments run, as printer.cfg names them ([mcu eddy] of an
/// eddy probe of its own chip, [mcu NAME] of a CAN toolhead board): not the firmware folder's.
fn attached_chips(attachments: &Value) -> Vec<String> {
    let probes = attachments["probes"].as_array().into_iter().flatten().filter_map(|p| p["chip"].as_str());
    let units = attachments["units"].as_array().into_iter().flatten().filter_map(|u| u["name"].as_str());
    probes.chain(units).map(str::to_string).collect()
}

/// The description's "heat" from the settings (check_heat_setting), for the simulator's heaters
/// (printer_boards.c, heat_advance); none while both are as real.
pub fn heat_description(settings: &Value) -> Option<Value> {
    let fast = check_heat_setting("fast_heat", &settings["fast_heat"])
        .ok()
        .map(|v| match v.as_str() {
            Some("on") => FAST_HEAT,
            Some(_) => 1.0,
            None => v.as_f64().unwrap_or(1.0),
        })
        .unwrap_or(1.0);
    let scale = check_heat_setting("heat_scale", &settings["heat_scale"]).ok().and_then(|v| v.as_f64()).unwrap_or(1.0);
    (fast > 1.0 || scale > 1.0).then(|| json!({"fast": fast, "scale": scale}))
}

pub struct Machine {
    pub id: String,
    pub dir: PathBuf,
    pub meta: Value,
}

pub fn list() -> Vec<Machine> {
    let mut ids: Vec<String> =
        std::fs::read_dir(paths::machines()).into_iter().flatten().flatten().map(|e| e.file_name().to_string_lossy().to_string()).collect();
    ids.sort();
    ids.iter().filter_map(|id| Machine::open(id).ok()).collect()
}

/// What ties a started printer to the program that started it (`Machine::start_tied`): the
/// writing end of a pipe the printer's `scribbler run` reads. Dropped - or the program gone
/// by a crash or a kill - the printer is switched off; `keep` lets it run on by itself. Only
/// for a program whose user asked that its printers never outlive it (the launcher with
/// "Stop them" chosen for its quit); every other start is untied.
pub struct Tie(std::process::ChildStdin);

impl Tie {
    /// The printer goes on running whatever becomes of this program.
    pub fn keep(mut self) {
        let _ = self.0.write_all(b"k");
        let _ = self.0.flush();
    }
}

/// Where a printer's coupling to filament boxes is read (the description's "box").
#[derive(Clone, Copy)]
pub(crate) enum BoxesFrom<'a> {
    /// the printer's own hardware file (`"boxes"`)
    File,
    /// a hardware file that is not yet the printer's, read
    Machine(&'a crate::hw::netlist::Machine),
    /// a printer.cfg ([box], [cut]): a printer that has no hardware file yet
    Config(&'a Path),
}

impl Machine {
    pub fn open(id: &str) -> Result<Machine> {
        let dir = paths::machines().join(id);
        if !valid_id(id) {
            bail!("no such printer");
        }
        let meta = serde_json::from_slice(&std::fs::read(dir.join("machine.json")).map_err(|_| anyhow!("no such printer: {id}"))?)?;
        Ok(Machine { id: id.to_string(), dir, meta })
    }

    pub fn save(&self) -> Result<()> {
        let tmp = self.dir.join("machine.json.new");
        std::fs::write(&tmp, serde_json::to_vec_pretty(&self.meta)?)?;
        std::fs::rename(tmp, self.dir.join("machine.json"))?;
        Ok(())
    }

    pub fn name(&self) -> String {
        self.meta["name"].as_str().unwrap_or(&self.id).to_string()
    }

    pub fn model(&self) -> Value {
        // as the fitted hardware mods make it (the K1 CFS kit: a model that can have boxes)
        crate::hardware_mods::model_with_kit(self.base_model(), crate::hardware_mods::kit_of(self).as_ref())
    }

    /// The printer's model as models.json has it, without what fitted mods add.
    pub(crate) fn base_model(&self) -> Value {
        model(self.meta["model"].as_str().unwrap_or("")).unwrap_or_else(|| json!({"name": self.meta["model"], "pad": "nebula"}))
    }

    /// The printer's settings with what its hardware file owns of them: the K1 CFS kit and the boxes on its
    /// cable (`hw::netlist::kit::settings_over`; a printer that follows its printer.cfg: its settings as they are).
    pub fn hw_settings(&self) -> Value {
        let mut s = self.meta["settings"].clone();
        crate::hw::netlist::kit::settings_over(&self.dir, &mut s);
        s
    }

    /// The board its Linux runs on, by name: "nebula" (the Nebula Pad), "k1", "t113".
    pub fn pad(&self) -> String {
        self.model()["pad"].as_str().unwrap_or("nebula").to_string()
    }

    /// What the launcher knows of that board (boards.json).
    pub fn board(&self) -> Result<Board> {
        let pad = self.pad();
        Board::of_model(&self.model()).or_else(|| Board::by_id(&pad)).ok_or_else(|| anyhow!("unknown board \"{pad}\""))
    }

    /// Where printer_data is kept on a board that has it on its SD card (the K3: "/cxsw", the
    /// card being one file system with no partitions); "" where it is on a partition of the
    /// printer's own storage.
    fn data_dir(&self) -> String {
        // (a Raspberry Pi printer whose card's system keeps printer_data in another home: DietPi's /home/dietpi)
        if let Some(home) = self.meta["data_home"].as_str() {
            return home.to_string();
        }
        self.board().ok().and_then(|b| b.data_card_dir().or(b.data_home().map(|(dir, _)| dir)).map(str::to_string)).unwrap_or_default()
    }

    /// The image file that printer_data is in: the SD card's, or the printer's storage.
    fn data_image(&self) -> PathBuf {
        match (self.data_dir().is_empty(), self.board().ok().and_then(|b| b.card().map(str::to_string))) {
            (false, Some(card)) => self.dir.join(card),
            _ => self.image(),
        }
    }

    fn data_fs<'a>(&self, image: &'a Path) -> Option<disk::Fs<'a>> {
        if let Some((_, n)) = self.board().ok().as_ref().and_then(|b| b.data_home()) {
            return disk::mbr_partition(image, n).map(|offset| disk::Fs { image, offset });
        }
        if self.data_dir().is_empty() {
            disk::Fs::open(image, &self.data_partition())
        } else {
            image.exists().then_some(disk::Fs { image, offset: 0 })
        }
    }

    /// A NAND printer's Klipper configuration: (UBIFS volume, its directory there).
    fn config_volume(&self) -> Option<(String, String)> {
        self.board().ok().and_then(|b| b.config_volume().map(|(v, d)| (v.to_string(), d.to_string())))
    }

    fn data_partition(&self) -> String {
        self.board().map(|b| b.data_partition().to_string()).unwrap_or_else(|_| "userdata".into())
    }

    /// A directory of printer_data, where it really is: the data file system and the path
    /// there, or - where it is a link into another partition of the image, named by the place
    /// that partition is mounted at (the Snapmaker U1: printer_data is on "oem", its gcodes and
    /// logs are links to /userdata/gcodes and /userdata/logs) - that partition's file system
    /// and the path in it.
    fn data_place<'a>(&self, image: &'a Path, dir: &str) -> Option<(disk::Fs<'a>, String)> {
        let fs = self.data_fs(image)?;
        let path = format!("{}/printer_data/{dir}", self.data_dir());
        if let Some(target) = fs.link_target(&path) {
            if let Some((part, rest)) = target.strip_prefix('/').and_then(|t| t.split_once('/')) {
                if let Some(other) = disk::Fs::open(image, part) {
                    return Some((other, format!("/{rest}")));
                }
            }
        }
        Some((fs, path))
    }

    /// A log the printer keeps in printer_data/logs ("moonraker.log"), as its storage has it;
    /// empty: not there. While the printer runs, what it has not yet written out is missing.
    pub fn stored_log(&self, name: &str) -> Vec<u8> {
        let image = self.data_image();
        let Some((fs, dir)) = self.data_place(&image, "logs") else { return Vec::new() };
        fs.read(&format!("{dir}/{name}"))
    }

    /// Before anything is written into, or read for writing back from, one of the image's file
    /// systems: only while the printer is off, and with what the file system's journal holds put
    /// in its place first (`disk::Fs::settle`: a printer here is switched off, never shut down,
    /// and its Linux would replay the journal over what is written now - seen on a K1 Max and
    /// the Hi).
    pub(crate) fn may_write(&self, fs: &disk::Fs) -> Result<()> {
        if self.running() {
            bail!("The printer is on: its storage is changed from outside only while it is off.");
        }
        fs.settle()
    }

    /// Its disk image: the file its setting `disk` names, wherever it is, else disk.img in its folder (`diskimage`).
    pub fn image(&self) -> PathBuf {
        crate::diskimage::path(&self.dir, &self.meta["settings"])
    }

    /// Where the emulators' sockets and logs go. Socket paths must stay short (about 100
    /// characters), so a printer deep in the file system runs in the temporary directory.
    pub fn run_dir(&self) -> PathBuf {
        let own = self.dir.join("run");
        if cfg!(windows) {
            return own;
        }
        let user = std::env::var("USER").unwrap_or_default();
        run_dir_among(own, &std::env::temp_dir(), &user, &self.id)
    }

    pub fn endpoints(&self) -> Endpoints {
        Endpoints::load(&self.run_dir())
    }

    /// Switched on: its `scribbler run` lives (it holds the run's lock, `runner::run_lives`) -
    /// whether or not its board's emulator answers just now, which a busy monitor or host puts
    /// off. Without that lock (a run by an older scribbler; asked in the run itself): the board's
    /// emulator answers.
    pub fn running(&self) -> bool {
        crate::runner::run_lives(&self.dir) || self.pad_answers()
    }

    /// The board's emulator answers on its monitor within a second.
    fn pad_answers(&self) -> bool {
        self.endpoints().find("pad-qmp").map(|e| Qmp::connect(&e, Duration::from_secs(1)).is_ok()).unwrap_or(false)
    }

    pub fn desc(&self) -> Value {
        std::fs::read(self.dir.join("printer.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or(Value::Null)
    }

    pub(crate) fn chip_names(&self) -> Vec<String> {
        self.desc()["mcus"].as_array().into_iter().flatten().filter_map(|m| m["name"].as_str().map(str::to_string)).collect()
    }

    fn first_chip_qmp(&self) -> Result<crate::qmp::Endpoint> {
        let name = self.chip_names().into_iter().next().unwrap_or_else(|| "mcu".into());
        self.endpoints().find(&format!("{name}-qmp")).ok_or_else(|| anyhow!("the printer is not running"))
    }

    // ---- its configuration: the firmware's, or what the printer has made of it since

    /// printer.cfg and the files beside it, as the printer will read them; and whether they
    /// are the printer's own (true) or still the firmware's (it has never been started).
    pub fn read_config(&self) -> (IndexMap<String, String>, bool) {
        self.read_config_of(&self.data_image())
    }

    /// The same out of `image` - the printer's data image, or a copy of it (`described`, a dry run).
    fn read_config_of(&self, image: &Path) -> (IndexMap<String, String>, bool) {
        let mut files = IndexMap::new();
        let mut own = false;
        let image = image.to_path_buf();
        // where it is: printer_data/config of the data file system, or (NAND) a UBIFS volume's
        let (store, dir): (Option<Box<dyn disk::Files>>, String) = match self.config_volume() {
            Some((volume, dir)) => {
                (crate::nand::UbifsVolume::open(&self.image(), &volume).map(|v| Box::new(v) as Box<dyn disk::Files>), dir)
            }
            None => {
                (self.data_fs(&image).map(|f| Box::new(f) as Box<dyn disk::Files + '_>), format!("{}/printer_data/config", self.data_dir()))
            }
        };
        if let Some(fs) = store {
            let entries: Vec<disk::Entry> = fs.list(&dir).into_iter().filter(|e| !e.dir).collect();
            // (Sovol's includes mainsail.cfg and timelapse.cfg are links into those programs' own directories)
            let links: Vec<String> = entries.iter().filter(|e| e.link).map(|e| e.name.clone()).collect();
            let names: Vec<String> = entries.into_iter().map(|e| e.name).collect();
            if names.iter().any(|n| n == "printer.cfg") {
                own = true;
                for n in names {
                    // printer-20260101_120000.cfg: Klipper's copies from before each SAVE_CONFIG
                    let backup = n.strip_prefix("printer-").map(|r| r.starts_with(|c: char| c.is_ascii_digit())).unwrap_or(false);
                    if n.ends_with(".cfg") && !backup {
                        let path = format!("{dir}/{n}");
                        let data = if links.contains(&n) { fs.read_following(&path) } else { fs.read(&path) };
                        files.insert(n.clone(), String::from_utf8_lossy(&data).to_string());
                    }
                }
            }
        }
        for f in cfg::matching(&self.dir.join("cfg"), "*.cfg") {
            let n = f.file_name().unwrap().to_string_lossy().to_string();
            if !files.contains_key(&n) {
                files.insert(n, String::from_utf8_lossy(&std::fs::read(&f).unwrap_or_default()).to_string());
            }
        }
        (files, own)
    }

    /// The names of everything in the printer's configuration folder as its storage has it now
    /// (read only; for a printer that is off): to report files left there by earlier versions
    /// of this program. Empty where the folder cannot be read.
    pub fn config_names(&self) -> Vec<String> {
        let image = self.data_image();
        let (store, dir): (Option<Box<dyn disk::Files>>, String) = match self.config_volume() {
            Some((volume, dir)) => {
                (crate::nand::UbifsVolume::open(&self.image(), &volume).map(|v| Box::new(v) as Box<dyn disk::Files>), dir)
            }
            None => {
                (self.data_fs(&image).map(|f| Box::new(f) as Box<dyn disk::Files + '_>), format!("{}/printer_data/config", self.data_dir()))
            }
        };
        store.map(|fs| fs.list(&dir).into_iter().filter(|e| !e.dir).map(|e| e.name).collect()).unwrap_or_default()
    }

    /// The printer's configuration as the last start read it off the printer (`prepare` keeps it
    /// in cfg-now): the files, printer.cfg as the printer has it - without the lines of fitted
    /// parts that `prepare` adds on this computer only for the simulated machine's description.
    pub fn config_last_seen(&self) -> IndexMap<String, String> {
        let now = self.dir.join("cfg-now");
        let mut files: IndexMap<String, String> = cfg::matching(&now, "*.cfg")
            .into_iter()
            .map(|p| (p.file_name().unwrap().to_string_lossy().to_string(), std::fs::read_to_string(&p).unwrap_or_default()))
            .collect();
        if let Ok(t) = std::fs::read_to_string(now.join(AS_ON_PRINTER)) {
            files.insert("printer.cfg".into(), t);
        }
        files
    }

    /// Fitted parts (machine.json's "mods") whose lines the printer's printer.cfg, as last seen
    /// at a start, does not have: they are on the simulated printer only, until the user adds the
    /// exported lines (`hw ID export-config`). Nothing of this program writes them.
    pub fn fitted_not_in_config(&self) -> Vec<String> {
        let want = self.meta["mods"].as_object().cloned().unwrap_or_default();
        if want.is_empty() {
            return Vec::new();
        }
        let text = self.config_last_seen().get("printer.cfg").cloned().unwrap_or_default();
        want.iter()
            .filter(|(id, values)| {
                mods::by_id(id).filter(|m| m.available()).is_some_and(|m| text.is_empty() || m.apply(&text, values) != text)
            })
            .map(|(id, _)| id.clone())
            .collect()
    }

    /// For mods: each chip with the pins its firmware keeps for itself and what its firmware can do.
    pub fn chip_table(&self) -> Vec<Value> {
        let fw = self.dir.join("fw");
        let mut out = Vec::new();
        for c in self.desc()["mcus"].as_array().into_iter().flatten() {
            let name = c["name"].as_str().unwrap_or("mcu");
            let d = c["firmware"].as_str().and_then(|f| firmware::dictionary(&fw.join(f)));
            let config = d.as_ref().map(|d| d["config"].clone()).unwrap_or(Value::Null);
            let mut reserved = Vec::new();
            for (k, v) in config.as_object().into_iter().flatten() {
                if k.starts_with("RESERVE_PINS") || k == "INITIAL_PINS" {
                    reserved.extend(v.as_str().unwrap_or("").split(',').map(|p| p.trim().trim_start_matches('!').to_string()));
                }
            }
            let mut commands: Vec<String> =
                d.as_ref().and_then(|d| d["commands"].as_object()).map(|c| c.keys().cloned().collect()).unwrap_or_default();
            commands.sort();
            let cfg_name = c["cfg_name"].as_str().unwrap_or(match name {
                "nozzle" => "nozzle_mcu",
                "bed" => "leveling_mcu",
                n => n,
            });
            out.push(json!({"name": name, "cfg_name": cfg_name, "reserved": reserved,
                            "chip": config["MCU"].as_str().or(c["family"].as_str()).unwrap_or(""),
                            "clock": config["CLOCK_FREQ"], "commands": commands, "firmware": c["firmware"],
                            "serial": c["serial"]}));
        }
        out
    }

    /// The description's "box" - what the simulated machine shares with filament boxes, or with
    /// a feed unit that has a filament for each hot end ("paths": 4) - for a printer whose
    /// settings fit it with one. The coupling itself is the hardware file's (`"boxes"`).
    pub fn box_member(&self) -> Option<Value> {
        self.box_member_in(&self.desc())
    }

    /// As `box_member`, with the simulated machine's description `d` (the K1 CFS kit's coupling is
    /// to switches of the description: hardware_mods.rs).
    pub fn box_member_in(&self, d: &Value) -> Option<Value> {
        self.box_member_with(
            d,
            self.boxes_from(&self.dir.join("cfg-now").join("printer.cfg")),
            crate::hardware_mods::kit_of(self),
            &self.hw_settings(),
        )
    }

    /// Where this printer's coupling to filament boxes is read: its hardware file; for a printer that has none
    /// yet, the configuration at `cfg` (the reading its new file is compared with).
    fn boxes_from<'a>(&self, cfg: &'a Path) -> BoxesFrom<'a> {
        if crate::hw::netlist::adopted(&self.dir) {
            BoxesFrom::File
        } else {
            BoxesFrom::Config(cfg)
        }
    }

    /// `box_member_in` with where the coupling is read, the kit and the settings given (a hardware file not yet
    /// the printer's: `hw ID adopt`).
    fn box_member_with(&self, d: &Value, from: BoxesFrom<'_>, kit: Option<Value>, settings: &Value) -> Option<Value> {
        let model = crate::hardware_mods::model_with_kit(self.base_model(), kit.as_ref());
        let settings = settings.clone();
        let coupling = || match from {
            BoxesFrom::File => crate::hw::netlist::boxes::coupling_of(&self.dir, d),
            BoxesFrom::Machine(m) => crate::hw::netlist::boxes::coupling(m, d),
            BoxesFrom::Config(cfg) => cfg::box_coupling(cfg, d),
        };
        if let (None, Some(k)) = (crate::runner::units_test(&self.dir), &kit) {
            if cfs::count(&model, &settings) == 0 && crate::units::wanted(&model, &settings).is_empty() {
                return None;
            }
            return crate::hardware_mods::box_coupling_kit(d, k);
        }
        if let Some(text) = crate::runner::units_test(&self.dir) {
            // a development test (runner.rs, UNITS_TEST): coupled as the units in the file want it
            let mut b = coupling();
            if text.lines().any(|l| l.starts_with("unit ")) && !text.lines().any(|l| l.trim() == "heads 1") {
                b["paths"] = json!(4);
            }
            return Some(b);
        }
        if cfs::count(&model, &settings) > 0 || !crate::units::wanted(&model, &settings).is_empty() {
            // (a CFS mini alone, running its own program, is coupled as a box: units.rs)
            Some(coupling())
        } else if nano::fitted(&self.model(), &self.meta["settings"]) {
            let mut b = coupling();
            if !nano::one_head(&self.model()) {
                b["paths"] = json!(4);
            }
            Some(b)
        } else {
            None
        }
    }

    /// The feed unit's own program for this board ("300", "200"), of the firmware package this
    /// printer was made from: in the printer's directory, taken there from the package's
    /// unpacked files when it is not (a printer made before the launcher kept them).
    pub fn unit_program(&self, hardware: &str) -> Result<PathBuf> {
        let dir = self.dir.join(nano::UNIT_PROGRAMS);
        if let Some(name) = nano::program_in(&dir, hardware) {
            return Ok(dir.join(name));
        }
        let package = self.meta["firmware"].as_str().unwrap_or("");
        // (the K3's package has them in fw/cfs_nano, the i7's and i8's in fw/cfsnano)
        let in_root = |root: &std::path::Path| {
            nano::PACKAGE_DIRS
                .iter()
                .map(|d| root.join("usr/share/klipper/fw").join(d))
                .find(|d| nano::program_in(d, hardware).is_some())
                .unwrap_or_else(|| root.join("usr/share/klipper/fw/cfs_nano"))
        };
        let mut from = in_root(&paths::cache().join(package).join("root"));
        if nano::program_in(&from, hardware).is_none() {
            // the package itself, if it is still where firmware is kept
            if let Some(file) = paths::firmware_dirs().into_iter().map(|d| d.join(package)).find(|f| !package.is_empty() && f.is_file()) {
                from = in_root(&firmware::unpacked(&file, &|_| {})?);
            }
        }
        let Some(name) = nano::program_in(&from, hardware) else {
            bail!("the feed unit's own program (cfs4_{hardware}_...bin) was not found: this printer's firmware package \"{package}\" is no longer on this computer. \
                   Put the files of its usr/share/klipper/fw/cfs_nano into {}", dir.display());
        };
        std::fs::create_dir_all(&dir)?;
        std::fs::copy(from.join(&name), dir.join(&name))?;
        Ok(dir.join(name))
    }

    /// The own program of a unit of `units` (the lite, the mini), of the firmware package this printer was made from.
    pub fn units_program(&self, u: &crate::units::Unit) -> Result<PathBuf> {
        let package = self.meta["firmware"].as_str().unwrap_or("");
        let mut root = paths::cache().join(package).join("root");
        if crate::units::program_in(&root.join("usr/share/klipper/fw").join(u.package_dir), u.hardware).is_none() {
            if let Some(file) = paths::firmware_dirs().into_iter().map(|d| d.join(package)).find(|f| !package.is_empty() && f.is_file()) {
                root = firmware::unpacked(&file, &|_| {})?;
            }
        }
        if crate::units::program_in(&root.join("usr/share/klipper/fw").join(u.package_dir), u.hardware).is_none()
            && crate::hardware_mods::kit_of(self).is_some()
        {
            // the K1 CFS kit: the K1's package has no box program - one of a Hi's or a K2's package unpacked here
            if let Some(other) = crate::hardware_mods::program_root(u.package_dir, u.hardware) {
                root = other;
            }
        }
        crate::units::program(u, &self.dir, Some(&root))
    }

    /// Where the simulated machine is described from, with setting "hardware" = "stock": the
    /// stock configuration the printer was made with (cfg/) and the mods fitted to it, in
    /// HARDWARE_CFG - not the printer's own printer.cfg, which another firmware replaces with
    /// one of its own (SimpleAF: Kalico's [load_cell_probe] for Creality's [prtouch_v2], its
    /// own includes): the bed's gauges and everything else stay what was fitted. None: from
    /// the printer's own configuration (cfg-now), as before ("config", the default).
    fn hardware_config(&self, mods: &serde_json::Map<String, Value>, into: &Path) -> Result<Option<PathBuf>> {
        if self.meta["settings"]["hardware"].as_str() != Some("stock") {
            return Ok(None);
        }
        let stock = self.dir.join("cfg");
        let mut text = std::fs::read_to_string(stock.join("printer.cfg"))
            .context("hardware=stock: the printer's stock configuration (cfg/printer.cfg) is missing")?;
        for (id, values) in mods {
            if let Some(m) = mods::by_id(id).filter(|m| m.available()) {
                text = m.apply(&text, values);
            }
        }
        let dir = into.join(HARDWARE_CFG);
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir)?;
        for f in cfg::matching(&stock, "*.cfg") {
            std::fs::copy(&f, dir.join(f.file_name().unwrap()))?;
        }
        std::fs::write(dir.join("printer.cfg"), text)?;
        Ok(Some(dir.join("printer.cfg")))
    }

    /// A Raspberry Pi's card: the VideoCore firmware's part read from it - kernel, RAM disk, device tree, overlays and
    /// its plan (`rpiboot::boot_files`), at each start and when the Pi rebooted itself (`rpiboot::REBOOTED`).
    pub fn pi_boot_files(&self) -> Result<()> {
        if let Some(b) = self.board().ok().filter(|b| b.image_kind() == crate::rpiboot::KIND) {
            crate::rpiboot::boot_files(&self.image(), &self.dir, &self.id, crate::rpiboot::pi_of(b.machine()))?;
        }
        Ok(())
    }

    /// Before a start: the configuration as the printer has it (read, never written), with the
    /// lines of fitted parts added on this computer only; the description made from it. Returns something the user should know, if anything.
    ///
    /// The machine is the printer's hardware file's (hw::netlist). A printer without one is not described here:
    /// the error says how it gets one (`start` gives it one first; `prepare_unmoved` is that step's reading).
    pub fn prepare(&self) -> Result<Option<String>> {
        self.described(None, false).map(|(note, _)| note)
    }

    /// `prepare` for a printer as it is made: with its hardware file where it has one already, else from its
    /// printer.cfg (the file comes next: `hw::netlist::adopt::at_create`).
    pub(crate) fn prepare_new(&self) -> Result<Option<String>> {
        if crate::hw::netlist::adopted(&self.dir) {
            self.prepare()
        } else {
            self.prepare_unmoved()
        }
    }

    /// `prepare` for a printer that has no hardware file yet - one being made, or one made by an earlier version at
    /// its first start with this one: the machine as its printer.cfg describes it (cfg.rs, the importer's reader),
    /// which `hw::netlist::adopt` then compares its new hardware file with. With a file: `prepare`.
    pub(crate) fn prepare_unmoved(&self) -> Result<Option<String>> {
        self.described(None, true).map(|(note, _)| note)
    }

    /// The printer.json a start would write now, made WITHOUT changing anything: nothing is written into
    /// the printer's storage (no journal settled, none of a start's fixes applied) nor into its folder
    /// (cfg-now, printer.json, the machine file and the chips' firmware stay as they are). What it
    /// needs on disk - the configuration's copy, as `prepare` keeps one in cfg-now - goes into `into`,
    /// a folder of the caller's (`into`/cfg-now/printer.cfg is then the configuration it was made
    /// from). For asking "what would a start make of this printer" (`hw ID adopt --dry-run`). Where
    /// the printer was switched off without a shutdown, what its Linux saved last may be in the
    /// journal only: a start settles it first, this reads past it.
    pub fn description_now(&self, into: &Path) -> Result<Vec<u8>> {
        self.described(Some(into), true).map(|(_, json)| json)
    }

    /// `prepare` (`into` None), or the same description made without writing anything of the printer's
    /// (`description_now`): (something the user should know, printer.json's bytes).
    /// `unmoved`: a printer with no hardware file is described from its printer.cfg (the move's comparison).
    fn described(&self, into: Option<&Path>, unmoved: bool) -> Result<(Option<String>, Vec<u8>)> {
        let dry = into.is_some();
        // (disk_changes=discard: the disk image is only read here as well - its journal settled on a copy - so the file stays as it was: `diskimage`)
        let untouched = dry || crate::diskimage::discards(&self.meta["settings"]);
        // a Creator 5, while it is off: adb's line in its early hook kept (a printer made with adb); its
        // start-up's model name and its camera streamer's set-up changed only with their settings on,
        // else read and said (`flashforge::before_start`)
        if !dry {
            crate::flashforge::before_start(self);
        }
        // (dry: the configuration's copy goes into the caller's folder, under the same names as in the
        // printer's, so that the description's title is the same)
        let base = into.map(Path::to_path_buf).unwrap_or_else(|| self.dir.clone());
        if !untouched && self.config_volume().is_none() && !self.running() {
            // printer.cfg as the printer left it: what it saved last may be only in the journal
            // of a file system it did not unmount (`disk::Fs::settle`; a failure there stops
            // the writing below, not the start)
            let image = self.data_image();
            if let Some(fs) = self.data_fs(&image) {
                let _ = fs.settle();
            }
        }
        // A dry run of a printer whose data file system has its last changes only in its journal (switched off, not
        // shut down): what a start settles first must be read settled, or the configuration read is an older one
        // (seen: a K1 Max on the CFS-C line read with the belts' figures of before). Nothing of the printer's may be
        // written, so the image is copied (copy-on-write where the file system can) into the work folder's tmp,
        // settled there, read, and removed.
        struct View(Option<PathBuf>);
        impl Drop for View {
            fn drop(&mut self) {
                if let Some(p) = &self.0 {
                    let _ = std::fs::remove_file(p);
                }
            }
        }
        let mut view = View(None);
        if untouched && self.config_volume().is_none() && !self.running() {
            let image = self.data_image();
            if self.data_fs(&image).is_some_and(|fs| crate::ext4::needs_recovery(fs.image, fs.offset)) {
                let dir = crate::paths::work().join("tmp");
                std::fs::create_dir_all(&dir)?;
                let nanos = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0);
                let copy = dir.join(format!("dry-{}-{nanos}.img", std::process::id()));
                view.0 = Some(copy.clone());
                let cow = crate::snapshot::copy_image(&image, &copy)?;
                match self.data_fs(&copy).map(|fs| fs.settle()) {
                    Some(Ok(())) => println!("the printer was switched off with its last changes only in its storage's journal: read from a copy of the image with the journal settled \
                                              ({}; removed again) - the printer's own image is not touched", if cow { "copy-on-write" } else { "copied in full" }),
                    _ => {
                        println!("the printer's storage has its last changes only in its journal, and a copy of it could not be settled: the configuration is read as it stands on the \
                                  image, which may be older than what a start reads");
                        view = View(None);
                        let _ = std::fs::remove_file(&copy);
                    }
                }
            }
        }
        let read_from = view.0.clone().unwrap_or_else(|| self.data_image());
        let (mut files, _) = self.read_config_of(&read_from);
        let text = files.get("printer.cfg").cloned().unwrap_or_default();
        // (a printer that runs from its hardware file - hw/netlist, format 3 - starts without one)
        let adopted = crate::hw::netlist::adopted(&self.dir);
        if text.is_empty() && !adopted {
            bail!("this printer has no printer.cfg");
        }
        // Fitted parts (machine.json's "mods"): their lines go into the copy of printer.cfg the
        // simulated machine is described from, on this computer only. Nothing is written into
        // the printer: its printer.cfg and its Klipper stay as they are (the user adds the
        // exported lines themselves: `hw ID export-config`). Lines an earlier version of this
        // program wrote there are left alone too (reported by `hw ID`).
        let want = self.meta["mods"].as_object().cloned().unwrap_or_default();
        let mut new = text.clone();
        let mut missing = Vec::new();
        for (id, values) in &want {
            if let Some(m) = mods::by_id(id).filter(|m| m.available()) {
                let with = m.apply(&new, values);
                if with != new {
                    missing.push(id.clone());
                }
                new = with;
            }
        }
        let mut note = None;
        if !missing.is_empty() {
            note = Some(fitted_notice(&self.id, &missing));
        }
        let differs = new != text;
        files.insert("printer.cfg".into(), new);
        let now = base.join("cfg-now");
        // a Creator 5's saved calibration (its firmware reads it over the configuration's figures): out of its
        // storage, read only, while the emulator does not have the image open; while it runs, as its start read it
        let image_own = self.image();
        let calibration = if self.running() {
            std::fs::read_to_string(self.dir.join("cfg-now").join(cfg::CALIBRATION)).ok()
        } else {
            crate::flashforge::calibration_in(self, if self.data_image() == self.image() { &read_from } else { &image_own })
        };
        let _ = std::fs::remove_dir_all(&now);
        std::fs::create_dir_all(&now)?;
        for (n, t) in &files {
            std::fs::write(now.join(n), t)?;
        }
        if let Some(text) = &calibration {
            std::fs::write(now.join(cfg::CALIBRATION), text)?;
            // the configuration's own figures (`cfg::read` would take the saved ones beside it: nothing would differ)
            let mut with = cfg::read_own(&now.join("printer.cfg"));
            let (taken, differ) = cfg::saved_calibration(&mut with, text);
            if taken > 0 && !dry {
                println!("calibration: {taken} figures of [creator5_toolchanger] are the printer's saved calibration's ({}, read out of its storage {}; nothing written), as its firmware takes them over the configuration's: {}", cfg::CALIBRATION_ON_PRINTER,
                         if self.running() { "at its last start - it is running" } else { "now, before the start" },
                         if differ.is_empty() { "each as the configuration has it".to_string() } else {
                             format!("{} from the saved calibration, other than the configuration's ({}) - the simulated nozzles and cup use the saved ones (and the tool holders, on a printer without its own hardware file; with one, holder positions are hardware: `hw ID` shows where the firmware thinks each is)",
                                     cfg::calibration_said(&differ), differ.join(", "))
                         });
            }
        }
        if differs {
            // printer.cfg as the printer has it (`config_last_seen`)
            std::fs::write(now.join(AS_ON_PRINTER), &text)?;
        }
        // (the folder's names, as they were at this start)
        let _ = std::fs::write(now.join(NAMES), self.config_names().join("\n"));
        if self.model()["controllers"] == "absent" {
            // a printer whose controller chips are not emulated yet: its board runs alone, the
            // serial lines to the chips silent, and there is no simulated machine to describe
            let json = serde_json::to_vec_pretty(&json!({"mcus": [], "controllers": "absent"}))?;
            if !dry {
                std::fs::write(self.dir.join("printer.json"), &json)?;
            }
            return Ok((note, json));
        }
        // chips whose firmware is a file of the maker's beside the image (the SV08's): into the printer's directory
        if !dry {
            crate::sovol::chip_firmware(&self.model(), &self.dir.join("fw"))?;
        }
        let hardware =
            if adopted { now.join("printer.cfg") } else { self.hardware_config(&want, &base)?.unwrap_or_else(|| now.join("printer.cfg")) };
        if let (Some(text), Some(dir)) = (&calibration, hardware.parent().filter(|d| *d != now)) {
            // (hardware=stock: the stock configuration's copy; the calibration is the printer's all the same)
            std::fs::write(dir.join(cfg::CALIBRATION), text)?;
        }
        let mut hints = cfg::Hints::of_model(&self.model());
        hints.elsewhere = attached_chips(&self.meta["attachments"]);
        // (its hardware file is the machine: printer.cfg is not read to build it, only for what the firmware imposes)
        let (d, guesses) = if adopted && dry {
            // (read and lowered as a start does, without the start's notes, history and lock)
            let c = crate::hw::netlist::checked(self, &now)?;
            (c.out.description, c.out.guesses)
        } else if adopted {
            crate::hw::netlist::at_start(self, &now)?
        } else if unmoved {
            cfg::describe_with(&hardware, Some(&self.dir.join("fw")), &hints)?
        } else {
            bail!("{}", crate::hw::no_file(&self.id));
        };
        let mut d = d;
        // boards that hang behind one of the chips (the board's "behind"): into that chip's entry
        for (chip, boards) in self.board().map(|b| b.behind()).unwrap_or_default() {
            for m in d["mcus"].as_array_mut().into_iter().flatten() {
                let name = m["name"].as_str().unwrap_or("");
                if name == chip || Some(name) == chip.strip_suffix("_mcu") {
                    m["behind"] = json!(boards);
                }
            }
        }
        let mut guesses = guesses;
        self.describe_rest_from(&mut d, &mut guesses, &now.join("printer.cfg"));
        // chips of the configuration left out for want of firmware: Klipper will not reach them (cfg.rs no_firmware)
        let left_out: Vec<&String> = guesses.iter().filter(|g| g.contains(cfg::LEFT_OUT)).collect();
        if !left_out.is_empty() {
            let said = left_out.iter().map(|g| g.as_str()).collect::<Vec<_>>().join("\n");
            note = Some(match note {
                Some(n) => format!("{n}\n{said}"),
                None => said,
            });
        }
        let json = serde_json::to_vec_pretty(&d)?;
        if !dry {
            std::fs::write(self.dir.join("printer.json"), &json)?;
        }
        Ok((note, json))
    }

    /// What `prepare` adds to the description after the configuration's part of it (cfg.rs's, or
    /// the printer's hardware file's): the fitted kit, the coupling to the filament boxes, the
    /// guesses, and "heat" from the settings. (`hw ID adopt` compares with exactly this.)
    #[cfg(test)]
    pub(crate) fn describe_rest(&self, d: &mut Value, guesses: &mut Vec<String>) {
        self.describe_rest_from(d, guesses, &self.dir.join("cfg-now").join("printer.cfg"))
    }

    /// `describe_rest` for a printer whose configuration's copy is at `cfg` (cfg-now's printer.cfg, or a copy made
    /// without writing it): read only for the boxes' coupling of a printer that has no hardware file yet.
    pub(crate) fn describe_rest_from(&self, d: &mut Value, guesses: &mut Vec<String>, cfg: &Path) {
        self.describe_rest_with(d, guesses, self.boxes_from(cfg), crate::hardware_mods::kit_of(self), &self.hw_settings())
    }

    /// `describe_rest` for a hardware file that is not yet the printer's, read as `machine` (`hw ID adopt` compares
    /// what it would make): the boxes' coupling is that file's.
    pub(crate) fn describe_rest_of(&self, d: &mut Value, guesses: &mut Vec<String>, machine: &crate::hw::netlist::Machine) {
        self.describe_rest_with(d, guesses, BoxesFrom::Machine(machine), crate::hardware_mods::kit_of(self), &self.hw_settings())
    }

    /// `describe_rest_from` with where the boxes' coupling is read, the K1 CFS kit and the settings given: those of
    /// a hardware file that is not yet the printer's (`hw ID adopt` compares what it would make).
    pub(crate) fn describe_rest_with(
        &self,
        d: &mut Value,
        guesses: &mut Vec<String>,
        from: BoxesFrom<'_>,
        kit: Option<Value>,
        settings: &Value,
    ) {
        // fitted hardware the configuration does not know (the K1 CFS kit's head: hardware_mods.rs)
        if let Some(k) = &kit {
            guesses.extend(crate::hardware_mods::describe_kit(d, k));
        }
        if let Some(b) = self.box_member_with(d, from, kit, settings) {
            d["box"] = b;
        }
        // the accelerometers: the user's own resonance profile, noiseless (both off unless chosen; `resonance`)
        crate::resonance::describe(d, &self.meta["settings"], guesses);
        d["guesses"] = json!(guesses);
        if let Some(h) = heat_description(&self.meta["settings"]) {
            d["heat"] = h;
        }
    }

    // ---- running it

    /// Starts the printer (a `scribbler run` of its own that outlives this program) and waits
    /// until its board's emulator answers.
    pub fn start(&mut self) -> Result<Option<String>> {
        self.start_with(false).map(|(note, _)| note)
    }

    /// As `start`, but the printer is tied to this program: should this program go without
    /// having said `Tie::keep` - a crash, a kill - the printer is switched off. For a program
    /// that stays (the launcher). No tie comes back for a printer that was running already.
    pub fn start_tied(&mut self) -> Result<(Option<String>, Option<Tie>)> {
        self.start_with(true)
    }

    /// Gives the printer the ports of this computer it does not have yet and needs, none that
    /// another printer has: net_port (and the three after it: GUEST_PORTS) and net_more
    /// (MORE_GUEST_PORTS) with a network, adb_port with the adb daemon. Ports it has stay; a
    /// copy of another printer has that one's, which are removed from it first to give it its
    /// own. Called with the work folder's ports held, and saved before they are let go (`give_ports`,
    /// `ports_for_start`).
    fn allocate_ports(&mut self) {
        let others: Vec<Machine> = list().into_iter().filter(|m| m.id != self.id).collect();
        let mut used: Vec<u64> = Vec::new();
        for m in others.iter().chain(std::iter::once(&*self)) {
            if let Some(p) = m.meta["net_port"].as_u64() {
                used.extend(p..p + GUEST_PORTS.len() as u64);
            }
            used.extend(m.meta["net_more"].as_object().into_iter().flat_map(|o| o.values().filter_map(Value::as_u64)));
            used.extend(m.meta["adb_port"].as_u64());
            used.extend(m.meta["adb_uart_port"].as_u64());
        }
        // (nor one something else of this computer listens on: a printer of another work directory; nor one where
        // adb servers look for Android emulators: `ports::KEPT_CLEAR`)
        let taken = |used: &[u64], p: u64| crate::ports::taken(used, p, &crate::ports::free_now);
        let network = self.meta["settings"]["network"].as_str().unwrap_or("none").to_string();
        if network != "none" && !self.meta["net_port"].is_u64() {
            let mut port = 8401;
            while (port..port + GUEST_PORTS.len() as u64).any(|p| taken(&used, p)) {
                port += GUEST_PORTS.len() as u64;
            }
            self.meta["net_port"] = json!(port);
            used.extend(port..port + GUEST_PORTS.len() as u64);
        }
        if network != "none" {
            if !self.meta["net_more"].is_object() {
                self.meta["net_more"] = json!({});
            }
            for g in self.more_guest_ports() {
                if !self.meta["net_more"][g.to_string()].is_u64() {
                    let port = crate::ports::first_from(MORE_PORTS_FROM, &used, &crate::ports::free_now);
                    self.meta["net_more"][g.to_string()] = json!(port);
                    used.push(port);
                }
            }
        }
        // development: the adb daemon put on the printer, on a port of this computer
        let adb = self.board().ok().and_then(|b| b.adb().map(|_| ())).is_some() && self.meta["settings"]["adb"] == true;
        if adb && !self.meta["adb_port"].is_u64() {
            let port = crate::ports::first_from(crate::ports::ADB_FROM, &used, &crate::ports::free_now);
            self.meta["adb_port"] = json!(port);
            used.push(port);
        }
        // ... and the port on which its run serves the adb line of its spare UART (`adblink`)
        if self.meta["settings"]["adb_uart"].is_u64() && !self.meta["adb_uart_port"].is_u64() {
            let port = crate::ports::first_from(crate::ports::ADB_UART_FROM, &used, &crate::ports::free_now);
            self.meta["adb_uart_port"] = json!(port);
        }
    }

    /// Gives the printer the ports it lacks (`allocate_ports`) and saves them, as one step that no
    /// other program choosing ports in this work folder can come between (`ports::hold`).
    pub fn give_ports(&mut self) -> Result<()> {
        let _held = crate::ports::hold(&paths::work())?;
        self.ports_as_saved();
        let before = self.meta.clone();
        self.allocate_ports();
        if self.meta != before {
            self.save()?;
        }
        Ok(())
    }

    /// The ports another program gave this printer since it was read here: they are its ports.
    fn ports_as_saved(&mut self) {
        let Ok(saved) = Machine::open(&self.id) else { return };
        for k in ["net_port", "net_more", "adb_port", "adb_uart_port"] {
            if !saved.meta[k].is_null() {
                self.meta[k] = saved.meta[k].clone();
            }
        }
    }

    /// A start's part of the same: the kept ports that something else listens on now, or another
    /// printer keeps, are given up for new ones (`ports`). Saved; the lines that say what moved.
    pub(crate) fn ports_for_start(&mut self) -> Result<Vec<String>> {
        let _held = crate::ports::hold(&paths::work())?;
        self.ports_as_saved();
        let others: Vec<(String, Value)> = list().into_iter().filter(|m| m.id != self.id).map(|m| (m.id, m.meta)).collect();
        let adb = self.board().ok().and_then(|b| b.adb().map(|_| ())).is_some() && self.meta["settings"]["adb"] == true;
        let moved = crate::ports::give_up_taken(&mut self.meta, &others, adb, &crate::ports::free_now);
        self.allocate_ports();
        self.save()?;
        Ok(crate::ports::said(&moved, &self.meta))
    }

    /// The printer's ports added since GUEST_PORTS that it was given (`allocate_ports`): (its
    /// port on the printer, the port of this computer).
    pub fn net_more(&self) -> Vec<(u16, u64)> {
        self.more_guest_ports().iter().filter_map(|g| self.meta["net_more"][g.to_string()].as_u64().map(|p| (*g, p))).collect()
    }

    /// MORE_GUEST_PORTS and the ports the printer's setting `ports` adds.
    fn more_guest_ports(&self) -> Vec<u16> {
        let mut all = MORE_GUEST_PORTS.to_vec();
        // (the camera's WebRTC page, with the browser live view on: `liveview`)
        let live = (self.meta["settings"][crate::liveview::KEY] == "on").then_some(crate::liveview::GUEST_PORT as u64);
        for p in self.meta["settings"]["ports"].as_array().into_iter().flatten().filter_map(Value::as_u64).chain(live) {
            if !all.contains(&(p as u16)) {
                all.push(p as u16);
            }
        }
        all
    }

    fn start_with(&mut self, tied: bool) -> Result<(Option<String>, Option<Tie>)> {
        if self.running() {
            return Ok((None, None));
        }
        // (one of its chips running by itself, `scribbler board`: the printer would start a second emulator of it)
        if let Some(b) = crate::runner::alone::state(self) {
            bail!(
                "chip \"{}\" of this printer is running by itself: stop it first (scribbler board {} stop)",
                b["chip"].as_str().unwrap_or("?"),
                self.id
            );
        }
        self.quit_emulators();
        // (a run just stopped by other means than `stop` may still be removing its sockets)
        crate::runner::wait_gone(&self.dir, Duration::from_secs(10));
        // (a Creator 5 made before its changes to the printer's disk became settings: recorded as on, once)
        crate::flashforge::before_start_record(self);
        // the network its setting chooses: there, where its hardware file has the network devices as parts
        let network = self.meta["settings"]["network"].as_str().unwrap_or("none").to_string();
        if let Ok(board) = self.board() {
            crate::hw::netlist::net::check(&self.dir, &network, |kind| board.network_device(kind).is_some())
                .map_err(|e| anyhow!("{}", e.replace("hw ID", &format!("hw {}", self.id))))?;
        }
        // its disk image there, and used by no other running printer (`diskimage`)
        crate::diskimage::before_start(self)?;
        // a K1-family or Nebula Pad disk made before it had its chip's size: grown by the room after its table, once
        let grown = crate::diskimage::grow_old_ingenic(self)?;
        // a Nebula Pad printer made with adb on the line its board no longer gives adb (ttyS6): its script follows, once
        let adb_moved = crate::ingenic::adb_line_follows_board(self)?;
        // an image started by its extlinux.conf: U-Boot's part - the kernel, RAM disk and device tree it names (`extlinux`)
        // (and the parts of the board that are not modelled taken out of the device tree it is given)
        if let Some(b) = self.board().ok().filter(|b| b.image_kind() == crate::extlinux::KIND) {
            crate::extlinux::boot_files(&self.image(), &self.dir, &b.kernel_absent())?;
        }
        // a Raspberry Pi's card: the VideoCore firmware's part - kernel, RAM disk, device tree, overlays and its plan (`rpiboot`)
        self.pi_boot_files()?;
        // a printer made by an earlier version, with no hardware file of its own yet (it followed its printer.cfg): it
        // is given one here first, by itself (hw::netlist::adopt::at_start; said in the note) - compared with the
        // machine its printer.cfg describes, read this once. Its printer.json is then made from the file, as
        // every printer's is. A printer that cannot be given one does not start: the error says what to do.
        let absent = self.model()["controllers"] == "absent";
        if !crate::hw::netlist::adopted(&self.dir) && !absent {
            self.prepare_unmoved()?;
        }
        let moved = crate::hw::netlist::adopt::at_start(self);
        if !crate::hw::netlist::adopted(&self.dir) && !absent {
            bail!("{}", moved.join("\n"));
        }
        let mut note = self.prepare()?;
        if let Some(g) = grown {
            note = Some(note.into_iter().chain([g]).collect::<Vec<_>>().join("\n"));
        }
        if let Some(a) = adb_moved {
            note = Some(note.into_iter().chain([a]).collect::<Vec<_>>().join("\n"));
        }
        if !moved.is_empty() {
            note = Some(note.into_iter().chain(moved).collect::<Vec<_>>().join("\n"));
        }
        self.meta["started"] = json!(now());
        // its kept ports that something else listens on now, or another printer keeps: new ones (`ports`)
        let lines = self.ports_for_start()?;
        if !lines.is_empty() {
            note = Some(note.into_iter().chain(lines).collect::<Vec<_>>().join("\n"));
        }
        let run = self.run_dir();
        // where the last run left the head (its motion.log goes with the run's folder): this start begins there (runner)
        if let Some(p) = crate::motion::last_place(&run.join("motion.log")) {
            let _ = std::fs::write(self.dir.join(crate::motion::HEAD_FILE), serde_json::to_vec(&p)?);
        }
        // ... and the plastic laid on the bed stays there: the record from the last clear of the bed on (motion::kept)
        let laid = crate::motion::kept(&run);
        let _ = std::fs::remove_dir_all(&run);
        std::fs::create_dir_all(&run)?;
        if let Some(laid) = laid {
            let _ = std::fs::write(run.join("motion.log"), laid);
        }
        let log_path = self.dir.join("launch.log");
        let mut log = std::fs::File::create(&log_path)?;
        if let Some(n) = &note {
            // (what the user should know heads the start's log; `scribbler run` writes on after it)
            use std::io::Write;
            writeln!(log, "{n}")?;
        }
        // detached from this program and from anything that ends this program's group of processes (`detach`)
        let mut cmd = crate::detach::command(&paths::cli(), &["run", &self.id], &format!("scribbler printer {}", self.id));
        cmd.stdin(Stdio::null()).stdout(log.try_clone()?).stderr(log).current_dir(&self.dir);
        if tied {
            // the tie: `scribbler run`'s standard input is a pipe whose other end this program holds (runner::tied)
            cmd.stdin(Stdio::piped()).env("SCRIBBLER_TIED", "1");
        } else {
            cmd.env_remove("SCRIBBLER_TIED");
        }
        let mut child = crate::detach::spawn(&mut cmd).with_context(|| format!("starting {}", paths::cli().display()))?;
        let tie = child.stdin.take().map(Tie);
        let until = Instant::now() + Duration::from_secs(60);
        // (started once its board's emulator answers: the run's lock alone is taken before any emulator is)
        while !self.pad_answers() {
            if child.try_wait()?.is_some() || Instant::now() > until {
                let _ = child.kill();
                let text = String::from_utf8_lossy(&tail(&log_path, 2000)).trim().to_string();
                bail!("the printer did not start: {}", text.lines().last().unwrap_or("no reason given"));
            }
            std::thread::sleep(Duration::from_millis(150));
        }
        Ok((note, tie))
    }

    fn quit_emulators(&self) {
        for e in self.endpoints().all_qmp() {
            let _ = ask(&e, "quit", Value::Null);
        }
    }

    /// Pulls the plug.
    pub fn stop(&self) -> Result<()> {
        // USB sticks the printer may have written to: its Linux is asked to let go of them first
        crate::usb::before_stop(self);
        // its run is told this is a stop: emulators ending now are not a failure (`runner::STOPPING`)
        let _ = std::fs::write(self.run_dir().join(crate::runner::STOPPING), b"");
        self.quit_emulators();
        for _ in 0..50 {
            if !self.running() {
                break;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        // ... and its `scribbler run` has ended: it removes its sockets last, and a start right
        // after this must not lose its own to that
        crate::runner::wait_gone(&self.dir, Duration::from_secs(10));
        Ok(())
    }

    /// Holds every emulator of the printer still, or lets them go on.
    pub fn pause(&self, on: bool) -> Result<()> {
        for e in self.endpoints().all_qmp() {
            ask(&e, if on { "stop" } else { "cont" }, Value::Null)?;
        }
        Ok(())
    }

    pub fn paused(&self) -> bool {
        self.endpoints()
            .find("pad-qmp")
            .and_then(|e| ask(&e, "query-status", Value::Null).ok())
            .map(|v| v["status"] == "paused")
            .unwrap_or(false)
    }

    pub fn summary(&self) -> Value {
        let model = self.model();
        let running = self.running();
        let mut v = json!({"id": self.id, "name": self.name(), "model": self.meta["model"], "model_name": model["name"],
               // (when it was made and last started: a list sorted by "last used")
               "created": self.meta["created"], "started": self.meta["started"],
               "running": running, "mods": self.meta["mods"].as_object().map(|m| m.keys().cloned().collect::<Vec<_>>()).unwrap_or_default()});
        // the boot image it starts from in place of its own system (`bootimage`)
        crate::bootimage::add_to_summary(&mut v, self, running);
        // a chip of its run that crashed and is still down (crash.rs; one small file read)
        if running {
            crate::crash::add_to_summary(&mut v, &self.run_dir());
        }
        // the chips flashed in the last minutes (flashnote.rs; one small file read), for the launcher's notifications
        crate::flashnote::add_to_summary(&mut v, &self.dir, &self.name());
        // a hardware update offered (hw::netlist::update; kept while the file and its lock stay as they are)
        if crate::hw::netlist::adopted(&self.dir) {
            let u = crate::hw::netlist::update::available(&self.dir);
            if u["available"] == true {
                v["hw_update"] =
                    json!({"changes": u["changes"], "conflicts": u["conflicts"], "plain": u["plain"], "not_now": u["not_now"]});
            }
        }
        v
    }

    /// Klipper's state_message, asked of Moonraker (`port`) at most every 3 s a printer: only
    /// while Klipper is shut down or in error, for the words of the window's banner.
    fn klipper_message(&self, port: u16) -> String {
        static ASKED: std::sync::Mutex<Vec<(String, Instant, String)>> = std::sync::Mutex::new(Vec::new());
        if let Some((_, _, m)) = ASKED
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .iter()
            .find(|(id, at, _)| *id == self.id && at.elapsed() < Duration::from_secs(3))
        {
            return m.clone();
        }
        let m = crate::moonraker::Moonraker::at(port)
            .objects(&["webhooks"])
            .ok()
            .and_then(|k| k["webhooks"]["state_message"].as_str().map(str::to_string))
            .unwrap_or_default();
        let mut asked = ASKED.lock().unwrap_or_else(|e| e.into_inner());
        asked.retain(|(id, _, _)| *id != self.id);
        asked.push((self.id.clone(), Instant::now(), m.clone()));
        m
    }

    /// The temperatures the running printer shows (`shown`): Klipper's, where it answers through
    /// Moonraker (`services` found it); else worked out from the configuration the last start read
    /// (cfg-now) and the description ("from": "configuration") - the stock K1 family, the KE and the
    /// CR-10 SE have no Moonraker, and a printer's Moonraker answers only once it is up. Klipper is
    /// asked at most once a second for a printer (once in 2 s while it does not answer; its answer
    /// can take more than a second on a busy computer); its sensors' names are learnt, and the
    /// configuration read, once a run.
    fn shown_temperatures(&self, printer: &Value, services: &Value) -> Option<Value> {
        struct Asked {
            id: String,
            started: Value,
            at: Instant,
            names: Vec<String>,
            temps: Option<serde_json::Map<String, Value>>,
            readings: Option<crate::shown::Readings>,
        }
        static ASKED: std::sync::Mutex<Vec<Asked>> = std::sync::Mutex::new(Vec::new());
        let started = self.meta["started"].clone();
        let port = services["moonraker_port"].as_u64().map(|p| p as u16);
        let (names, readings) = {
            let asked = ASKED.lock().unwrap_or_else(|e| e.into_inner());
            match asked.iter().find(|a| a.id == self.id && a.started == started) {
                Some(a) if a.temps.is_some() && port.is_some() && a.at.elapsed() < Duration::from_secs(1) => {
                    return a.temps.as_ref().map(|t| crate::shown::from_klipper(t, printer));
                }
                Some(a) if (a.temps.is_none() || port.is_none()) && a.at.elapsed() < Duration::from_secs(2) => {
                    return a.readings.as_ref().map(|r| r.shown(printer));
                }
                Some(a) => (a.names.clone(), a.readings.clone()),
                None => (Vec::new(), None),
            }
        };
        let mut names = names;
        let temps = port.and_then(|port| {
            let mk = crate::moonraker::Moonraker::at(port);
            let wait = Duration::from_secs(3);
            if names.is_empty() {
                names = mk.sensor_names(wait).unwrap_or_default();
            }
            let temps = if names.is_empty() { None } else { mk.temperatures(&names, wait).ok() };
            // (none of them there: a restart changed its configuration - the names are learnt again)
            if temps.as_ref().is_some_and(|t| t.is_empty()) {
                names.clear();
            }
            temps.filter(|t| !t.is_empty())
        });
        let readings = readings.or_else(|| {
            let now = self.dir.join("cfg-now");
            let config = match std::fs::read_to_string(now.join(AS_ON_PRINTER)) {
                Ok(t) => cfg::parse(&t, &now),
                Err(_) => cfg::read(&now.join("printer.cfg")),
            };
            (!config.is_empty()).then(|| crate::shown::Readings::of(&config, &self.desc()))
        });
        let shown = match &temps {
            Some(t) => Some(crate::shown::from_klipper(t, printer)),
            None => readings.as_ref().map(|r| r.shown(printer)),
        };
        let mut asked = ASKED.lock().unwrap_or_else(|e| e.into_inner());
        asked.retain(|a| a.id != self.id);
        asked.push(Asked { id: self.id.clone(), started, at: Instant::now(), names, temps, readings });
        shown
    }

    /// What it is and, when it runs, what the simulated machine is doing.
    pub fn status(&self) -> Value {
        let model = self.model();
        let running = self.running();
        let mut s = json!({"id": self.id, "name": self.name(), "model": self.meta["model"], "model_name": model["name"],
                           "about": model["about"], "state": model["state"], "proven": model["proven"],
                           "running": running, "mods": self.meta["mods"], "settings": self.hw_settings(),
                           "created": self.meta["created"], "started": self.meta["started"], "firmware": self.meta["firmware"],
                           "boot_loader": self.meta["boot_loader"],
                           "screen": model["screen"], "kinematics": model["kinematics"], "bed": view_bed(&self.dir, &model["bed"]),
                           "networks": model.get("networks").cloned().unwrap_or_else(|| json!(["none", "wifi"])),
                           "net_port": self.meta["net_port"], "adb_port": self.meta["adb_port"], "adb_uart_port": self.meta["adb_uart_port"],
                           "adb_paths": crate::adb::paths(self), "dir": self.dir.display().to_string(),
                           "board": self.board().map(|b| b.summary()).unwrap_or(Value::Null),
                           "disk_bytes": disk_usage(&self.image())});
        // a Raspberry Pi's Wi-Fi as set up on its card when it was made (`generic::new_printer`, as Raspberry Pi Imager does)
        if !self.meta["wifi_setup"].is_null() {
            s["wifi_setup"] = self.meta["wifi_setup"].clone();
        }
        // what was set on its card before the first start (`rpiboot::first_start_files`): the Wi-Fi network and the
        // serial console (off, with why, where a controller board has the header's UART); printers made before
        // 0.1.32 have none
        if !self.meta["card_setup"].is_null() {
            s["card_setup"] = self.meta["card_setup"].clone();
        }
        // a Raspberry Pi: the USB driver its system used at its last start (config.txt's dwc2 overlay or not)
        if let Some(d) =
            self.board().ok().filter(|b| b.image_kind() == crate::rpiboot::KIND).and_then(|_| crate::rpiboot::usb_driver(&self.dir))
        {
            s["usb_driver"] = json!(match d {
                "dwc2" => "dwc2: the mainline driver (dtoverlay=dwc2 in config.txt, as MainsailOS sets it)",
                _ => "dwc_otg: Raspberry Pi's driver (config.txt names no dwc2 overlay)",
            });
        }
        // how the screen is mounted (the setting "rotate"): as built, the panel, known mounts; while it runs, the turn now
        if let Some(mut mount) = self.board().ok().and_then(|b| b.screen_mount()) {
            if running {
                mount["now"] = self
                    .endpoints()
                    .find("pad-qmp")
                    .and_then(|e| ask(&e, "qom-get", json!({"path": "/machine", "property": "rotate"})).ok())
                    .unwrap_or(Value::Null);
            }
            s["screen_mount"] = mount;
        }
        // how its serial touch screen runs (`serial_screen`): set, and how the running panel runs (its emulator says)
        if let Ok(b) = self.board() {
            let now = if running && b.serial_screen().is_some() {
                self.endpoints()
                    .find(crate::serial_screen::QMP)
                    .and_then(|e| ask(&e, "qom-get", json!({"path": "/machine", "property": "sim"})).ok())
                    .and_then(|v| v.as_bool())
            } else {
                None
            };
            if let Some(v) = crate::serial_screen::mode_status(&b, &self.meta["settings"], &self.dir, now) {
                s["touch_screen"] = v;
            }
        }
        // the version its serial touch screen is told in place of the printer software's own (`serial_screen`)
        if let Some(v) = self.board().ok().and_then(|b| crate::serial_screen::version_status(&b, &self.meta["settings"], &self.dir)) {
            s["screen_version"] = v;
        }
        // the boot image it starts from in place of its own system, where the board can (`bootimage`)
        if let Some(b) = crate::bootimage::status(self, running) {
            s["boot_image"] = b;
        }
        // its disk image: where, how big, missing, whether a run keeps what it writes (`diskimage`)
        s["disk"] = crate::diskimage::status(self, running);
        // the controller chips, each simulated or emulated (`simchips`)
        s["chips"] = crate::simchips::status(self);
        // a printer that runs from its hardware file (`hw::netlist`): the template, the boards, the parts, the lock
        if let Some(h) = crate::hw::netlist::status(self) {
            s["hardware_file"] = h;
        }
        // the tweaks that make it less faithful than the printer, on now: for the window to show (`tweaks::active`)
        s["tweaks_on"] = crate::tweaks::active(&self.meta["settings"]);
        if self.meta["first_start"].is_object() {
            s["first_start"] = self.meta["first_start"].clone();
        }
        // USB sticks plugged in by the user (`usb`), and this computer's devices given to the printer (`usbhost`)
        if ["sticks", "pc"].iter().any(|k| self.meta["usb"][*k].as_array().is_some_and(|s| !s.is_empty())) {
            s["usb"] = crate::usb::list(self);
        }
        // adapters and units the user attached (`attach`), and the printer's own cameras (its hardware file's)
        if self.meta["attachments"].is_object() || !crate::webcam::fitted(self).is_empty() {
            s["attachments"] = crate::attach::tree(self, false);
        }
        // firmware that was not built by the printer's maker: what it says it is
        if let Some(f) = self.meta["firmware_says"].as_str() {
            s["firmware_says"] = json!(f);
        }
        // a small screen of the printer's own with a knob to turn and press (the description has one: the SV08's LCD)
        let lcd = &self.desc()["lcd"];
        let sovol = self.board().map(|b| b.image_kind() == crate::sovol::KIND).unwrap_or(false);
        if (lcd["encoder_a"].is_string() || lcd["click"].is_string()) && (!sovol || crate::sovol::knob_screen(&self.meta["settings"])) {
            s["knob"] = json!(true);
        }
        // the SV08's HDMI touch screen beside the knob LCD (screen=both): the endpoint it is shown at
        if let Some(b) = self.board().ok().filter(|_| sovol) {
            if let (Some(_), touch) = crate::runner::screen_ends(&b, &self.meta["settings"]) {
                if touch == crate::runner::TOUCH_VNC {
                    s["touch_screen"] = json!(touch);
                }
            }
        }
        // the description's strips of lights (names, colour order), in the order of the simulator's "leds"
        if let Some(l) = self.desc()["leds"].as_array().filter(|l| !l.is_empty()) {
            s["led_strips"] = json!(l.iter().map(|x| json!({"name": x["name"], "order": x["order"]})).collect::<Vec<_>>());
        }
        // fitted parts the printer's own printer.cfg does not have (nothing of this program writes them there)
        let lacks = self.fitted_not_in_config();
        if !lacks.is_empty() {
            s["config_note"] = json!(fitted_notice(&self.id, &lacks));
        }
        // the printer's own web page, by name, where it is a Klipper one (Mainsail on the SV08): at net_port
        if let Some(w) = model["web_ui"].as_str() {
            s["web_ui"] = json!(w);
        }
        // a screen that is not emulated yet (the U1's): what the window says in the picture's place
        if let Some(n) = model["screen_note"].as_str() {
            s["screen_note"] = json!(n);
        }
        // what really answers on its network while it runs (`services`), and its ports added since GUEST_PORTS
        // the plastic laid at the height its G-code asked for, the current or last print (height.rs): its summary, and in words
        let laid = crate::height::summary(self);
        if laid.is_object() {
            s["plastic_laid"] = laid.clone();
            s["plastic_laid"]["line"] = json!(crate::height::line(&laid));
        }
        // (only those it uses now: not the WebRTC page's of a browser live view switched off since)
        s["net_more"] = if self.meta["net_more"].is_object() {
            Value::Object(self.net_more().into_iter().map(|(g, p)| (g.to_string(), json!(p))).collect())
        } else {
            Value::Null
        };
        if running {
            if let Some(v) = self.services(false) {
                s["services"] = v;
            }
        }
        // with two networks at once (network=both): the one the printer's ports are forwarded to now
        if running && self.board().is_ok_and(|b| b.network_pair(self.meta["settings"]["network"].as_str().unwrap_or("none")).is_some()) {
            if let Ok(via) = std::fs::read_to_string(self.run_dir().join("net-via")) {
                s["net_via"] = json!(via.trim());
            }
        }
        // a board that was given a Wi-Fi chip by the printer's settings has that network too
        if let (Ok(b), Some(kinds)) = (self.board(), s["networks"].as_array_mut()) {
            if !kinds.iter().any(|k| k == "wifi") && b.network_with("wifi", &self.meta["settings"]).is_some() {
                kinds.push(json!("wifi"));
            }
        }
        if running {
            // what its buzzers have played since the start (`sound`)
            if let Some(v) = crate::sound::summary(&self.run_dir()) {
                s["sound"] = v;
            }
            s["paused"] = json!(self.paused());
            s["printer"] = self
                .first_chip_qmp()
                .and_then(|e| ask(&e, "qom-get", json!({"path": "/machine", "property": "status"})))
                .ok()
                .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                .unwrap_or(Value::Null);
            // beside the temperatures at the thermistors, what the printer itself shows (Klipper's)
            if let Some(shown) = s["printer"].is_object().then(|| self.shown_temperatures(&s["printer"], &s["services"])).flatten() {
                s["printer"]["shown"] = shown;
            }
            // the board's LED strip and its CAN bus, on a board that has them (the SPARKX i7):
            // the strip's colours as they were last sent, and what passed on the bus
            if let (Ok(b), Some(pad)) = (self.board(), self.endpoints().find("pad-qmp")) {
                let options: Vec<&str> = b.machine_options().split(',').collect();
                for (key, option, property) in [("leds", "ledc=on", "leds"), ("can", "can=", "can-status")] {
                    if options.iter().any(|o| if option.ends_with('=') { o.starts_with(option) } else { *o == option }) {
                        s[key] = ask(&pad, "qom-get", json!({"path": "/machine", "property": property}))
                            .ok()
                            .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                            .unwrap_or(Value::Null);
                    }
                }
            }
            // its filament boxes, which are on the board's RS-485 line (or the CFS-C kit's CAN bus)
            let settings = self.hw_settings();
            if cfs::count(&model, &settings) > 0 {
                s["cfs"] = self
                    .endpoints()
                    .find("pad-qmp")
                    .and_then(|e| ask(&e, "qom-get", json!({"path": cfs::qom_path(&model), "property": "cfs-status"})).ok())
                    .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                    .unwrap_or(Value::Null);
            }
            // boxes that run their own program (`units`): each in its box's place (the CFS boxes, the lite as box 1),
            // the mini after the boxes
            for u in crate::units::wanted(&model, &settings) {
                let st = self
                    .endpoints()
                    .find(&format!("{}-qmp", u.id))
                    .and_then(|e| ask(&e, "qom-get", json!({"path": "/machine", "property": "status"})).ok())
                    .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                    .unwrap_or(Value::Null);
                if !s["cfs"].is_object() {
                    s["cfs"] = json!({"at_toolhead": 0, "boxes": []});
                }
                let at = crate::units::box_at(&u);
                if let Some(list) = s["cfs"]["boxes"].as_array_mut() {
                    while list.len() < at {
                        list.push(Value::Null);
                    }
                    if list.len() == at {
                        list.push(Value::Null);
                    }
                    list[at] = crate::units::as_box(&st, u.board);
                }
                if st["at_toolhead"].as_i64().unwrap_or(0) > 0 {
                    s["cfs"]["at_toolhead"] = json!(st["at_toolhead"].as_i64().unwrap_or(0) + 4 * at as i64);
                }
            }
            // boxes the user attached (`attach`): after the printer's own
            crate::attach::status(self, &mut s);
            if nano::firmware(&model, &self.meta["settings"]) {
                // the unit runs its own program in an emulator of its own: the same words from there
                s["feed_unit"] = self
                    .endpoints()
                    .find("unit-qmp")
                    .and_then(|e| ask(&e, "qom-get", json!({"path": "/machine", "property": "status"})).ok())
                    .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                    .unwrap_or(Value::Null);
            } else if nano::fitted(&model, &self.meta["settings"]) {
                s["feed_unit"] = self
                    .endpoints()
                    .find("pad-qmp")
                    .and_then(|e| ask(&e, "qom-get", json!({"path": "/chardevs/rs485", "property": "nano-status"})).ok())
                    .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                    .unwrap_or(Value::Null);
            }
            // ... and the board that reads its spools' tags
            if nano::tag_board(&model, &self.meta["settings"]) {
                s["tags"] = self
                    .endpoints()
                    .find("pad-qmp")
                    .and_then(|e| ask(&e, "qom-get", json!({"path": "/chardevs/rs485", "property": "tags-status"})).ok())
                    .and_then(|v| serde_json::from_str::<Value>(v.as_str()?).ok())
                    .unwrap_or(Value::Null);
            }
            // a chip that crashed (crash.rs: the run's record, a file read), or else Klipper's shutdown of a healthy chip
            crate::crash::add_to_status(&mut s, &self.run_dir(), &self.desc(), &|port| self.klipper_message(port));
            // faults set on its parts: on, armed, waiting, and Klipper's latest reaction (`faults`)
            crate::faults::add_to_status(&mut s, &self.run_dir());
            // the chips with a debugger on them, and their ports (chipdebug.rs)
            crate::chipdebug::add_to_status(&mut s, &self.run_dir());
        }
        // OpenAMS's Cortex Bridge and its AMS units (`scribbler ams ID`): the chain and its spools also while it is off
        let ams = crate::openams::status(self);
        if !ams.is_null() {
            s["ams"] = ams;
        }
        // the newest chip flashed (flashnote.rs)
        crate::flashnote::add_to_status(&mut s, &self.dir, &self.name());
        s
    }

    /// Something done to the simulated machine by hand: "filament0=out", "fan0=blocked", "bed_tilt_x=0.3" ...
    /// ... and to its filament boxes: "cfs1a=out" (a spool taken out), "=in", "=empty", "=jam", "=ok", "cfs1=off" (`cfs`).
    pub fn control(&self, words: &str) -> Result<()> {
        // words for the boxes that run their own program (`units`): to their emulators
        let mut words = words.to_string();
        for u in crate::units::wanted(&self.model(), &self.hw_settings()) {
            let (mine, rest) = crate::units::control_words(&u, &words);
            if !mine.is_empty() {
                let own = self.endpoints().find(&format!("{}-qmp", u.id)).ok_or_else(|| anyhow!("the printer is not running"))?;
                ask(&own, "qom-set", json!({"path": "/machine", "property": "control", "value": mine}))?;
            }
            words = rest;
        }
        // ... and for the boxes the user attached (`attach`): to their bus or their emulator
        let words = crate::attach::control(self, &words)?;
        // ... and for a Cortex Bridge's AMS units (`attach ID cortex-bridge`)
        let words = crate::openams::control(self, &words)?;
        if words.trim().is_empty() {
            return Ok(());
        }
        let words = words.as_str();
        let (boxes, words) = cfs::control_words(words);
        let (unit, words) = nano::control_words(&words);
        let (tags, words) = nano::tag_control_words(&words).map_err(|e| anyhow!(e))?;
        if !tags.is_empty() {
            // the spools' tags: "tag_a=off", "=on", "tag_a=pla/FF0000/80", "tags=off"
            let pad = self.endpoints().find("pad-qmp").ok_or_else(|| anyhow!("the printer is not running"))?;
            ask(&pad, "qom-set", json!({"path": "/chardevs/rs485", "property": "tags-control", "value": tags}))?;
            if words.is_empty() && boxes.is_empty() && unit.is_empty() {
                return Ok(());
            }
        }
        if !unit.is_empty() {
            // the feed unit (CFS nano): "nano_a=out", "=in", "=empty", "=jam", "=ok", "nano=off"
            if nano::firmware(&self.model(), &self.meta["settings"]) {
                let own = self.endpoints().find("unit-qmp").ok_or_else(|| anyhow!("the printer is not running"))?;
                ask(&own, "qom-set", json!({"path": "/machine", "property": "control", "value": unit}))?;
            } else {
                let pad = self.endpoints().find("pad-qmp").ok_or_else(|| anyhow!("the printer is not running"))?;
                ask(&pad, "qom-set", json!({"path": "/chardevs/rs485", "property": "nano-control", "value": unit}))?;
            }
            if words.is_empty() && boxes.is_empty() {
                return Ok(());
            }
        }
        if !boxes.is_empty() {
            let pad = self.endpoints().find("pad-qmp").ok_or_else(|| anyhow!("the printer is not running"))?;
            ask(&pad, "qom-set", json!({"path": cfs::qom_path(&self.model()), "property": "cfs-control", "value": boxes}))?;
            if words.is_empty() {
                return Ok(());
            }
        }
        ask(&self.first_chip_qmp()?, "qom-set", json!({"path": "/machine", "property": "control", "value": words})).map(|_| ())
    }

    pub fn hardware(&self) -> Value {
        json!({"description": self.desc(), "chips": self.chip_table()})
    }

    // ---- mods

    pub fn mods(&self) -> Value {
        let (files, own) = self.read_config();
        let text = files.get("printer.cfg").cloned().unwrap_or_default();
        let chips = self.chip_table();
        let free = mods::free_pins(&text, &chips);
        let has = |need: &str| {
            chips.iter().any(|c| c["commands"].as_array().into_iter().flatten().any(|k| k.as_str().unwrap_or("").starts_with(need)))
        };
        let on_file = crate::hw::netlist::adopted(&self.dir);
        let list: Vec<Value> = mods::MODS
            .iter()
            .map(|m| {
                let missing: Vec<&str> = m.needs.iter().copied().filter(|n| !has(n)).collect();
                let why = if !m.why_not.is_empty() {
                    m.why_not.to_string()
                } else if !missing.is_empty() {
                    format!("The chips' firmware lacks: {}", missing.join(", "))
                } else {
                    String::new()
                };
                // (a printer with its own hardware file: an ordinary part there, added on the Hardware page or by `hw ID add`)
                let (why, part) = if on_file {
                    (if m.part.is_empty() { format!("This printer has its own hardware file: {}", if why.is_empty() { "not a part of the library yet".to_string() } else { why }) }
                     else { format!("This printer has its own hardware file: add it there as a part - on the Hardware page, or `scribbler hw {} add {}`", self.id, m.part) },
                     m.part)
                } else {
                    (why, m.part)
                };
                json!({"id": m.id, "name": m.name, "group": m.group, "summary": m.summary, "simulated": m.simulated,
                       "available": m.available() && missing.is_empty() && !on_file, "why_not": why, "params": (m.params)(), "part": part,
                       "installed": self.meta["mods"].get(m.id).is_some(), "values": self.meta["mods"].get(m.id).cloned().unwrap_or(json!({}))})
            })
            .collect();
        let analogue: Vec<&String> = free.iter().filter(|p| mods::analogue(p)).collect();
        let lacks = self.fitted_not_in_config();
        let note = if lacks.is_empty() { Value::Null } else { json!(fitted_notice(&self.id, &lacks)) };
        let note = if on_file {
            json!("This printer has its own hardware file: what these mods add are ordinary parts there - add them on the Hardware page (or with `scribbler hw ID add`).")
        } else {
            note
        };
        json!({"mods": list, "free_pins": free, "free_analogue_pins": analogue, "config_own": own, "in_config": mods::installed(&text),
               "not_in_config": lacks, "note": note, "hardware_file": on_file})
    }

    /// Fits a part (`values`: its parameters) or takes it off: on the simulated printer from the next
    /// start. The printer's printer.cfg is not written (`hw ID export-config` gives its lines).
    pub fn set_mod(&mut self, id: &str, install: bool, values: Value) -> Result<()> {
        let m = mods::by_id(id).filter(|m| m.available()).ok_or_else(|| anyhow!("no such mod"))?;
        if install && crate::hw::netlist::adopted(&self.dir) {
            bail!(
                "this printer has its own hardware file: {} is an ordinary part there - `scribbler hw {} add {}` (or the Hardware page)",
                m.name,
                self.id,
                m.part
            );
        }
        if !self.meta["mods"].is_object() {
            self.meta["mods"] = json!({});
        }
        if install {
            for p in (m.params)().as_array().into_iter().flatten() {
                if p["kind"] == "pin" && values[p["key"].as_str().unwrap_or("")].as_str().unwrap_or("").is_empty() {
                    bail!("{}: choose a pin", p["label"].as_str().unwrap_or("pin"));
                }
            }
            self.meta["mods"][id] = values;
        } else {
            self.meta["mods"].as_object_mut().unwrap().remove(id);
        }
        self.save()
    }

    /// Changes settings ("name", "network", "slow", "busy_slow", "probe_slow", "lag_slow", "rotate",
    /// "fast_heat", "heat_scale",
    /// "wifi": the Wi-Fi chip, one of the board's `wifi_chips`); null removes one.
    pub fn set_settings(&mut self, update: &Value) -> Result<()> {
        // (boot_image= is kernel= by the name the launcher shows: `bootimage`)
        let update = &crate::bootimage::alias(update);
        if !self.meta["settings"].is_object() {
            self.meta["settings"] = json!({});
        }
        for (k, v) in update.as_object().into_iter().flatten() {
            if k == "machine_file" {
                bail!("machine_file= switched a printer to the format 1 machine file, which is retired: every printer runs from its hardware file now (hardware.json, format 3; `scribbler hw {}` shows it)", self.id);
            }
            // what a printer's own hardware file says (the K1 CFS kit and its boxes): a change of the file
            if let Some(r) = crate::hw::netlist::kit::setting(self, k, v) {
                for l in r? {
                    eprintln!("{l}");
                }
                if let Some(o) = self.meta["settings"].as_object_mut() {
                    o.remove(k);
                }
                if k != "cfs_emulation" {
                    let _ = std::fs::remove_file(self.dir.join(cfs::STORE));
                }
                continue;
            }
            // its disk image, and whether a run keeps what it writes there (`diskimage`)
            if let Some(r) = crate::diskimage::set(self, k, v) {
                r?;
                continue;
            }
            if k == "name" {
                if let Some(n) = v.as_str().map(str::trim).filter(|n| !n.is_empty()) {
                    self.meta["name"] = json!(n.chars().take(60).collect::<String>());
                }
            } else if k == "rotate" {
                // how the screen is mounted: the picture, and the touch on it, turned so far clockwise
                // (null: as built); a running printer's window turns at once (the emulator's "rotate")
                let Some(mount) = self.board().ok().and_then(|b| b.screen_mount()) else {
                    bail!("rotate: this printer's screen cannot be turned in the emulator");
                };
                let turn = if v.is_null() {
                    None
                } else {
                    let t = v
                        .as_i64()
                        .or_else(|| v.as_str()?.trim().trim_end_matches('°').parse().ok())
                        .filter(|t| [0, 90, 180, 270].contains(t));
                    Some(t.ok_or_else(|| anyhow!("rotate: 0, 90, 180 or 270 (degrees clockwise; null: as built, {})", mount["as_built"]))?)
                };
                match turn {
                    Some(t) => self.meta["settings"][k] = json!(t),
                    None => {
                        self.meta["settings"].as_object_mut().unwrap().remove(k);
                    }
                }
                if self.running() {
                    let now = turn.unwrap_or(mount["as_built"].as_i64().unwrap_or(0));
                    if let Some(pad) = self.endpoints().find("pad-qmp") {
                        if let Err(e) = ask(&pad, "qom-set", json!({"path": "/machine", "property": "rotate", "value": now})) {
                            eprintln!("rotate: from the next start ({e})");
                        }
                    }
                }
            } else if k == "lint" {
                // the config check of a printer on its hardware file (`hw::netlist::lint`): report only, or refuse a start on problems
                match v.as_str() {
                    Some("strict") => self.meta["settings"][k] = json!("strict"),
                    Some("report") | None if v.is_null() || v.is_string() => {
                        self.meta["settings"].as_object_mut().unwrap().remove(k);
                    }
                    _ => bail!("lint: report (the config check only says what it finds: the default) or strict (a start is refused while it finds a problem that is not acknowledged; `scribbler hw ID lint`)"),
                }
            } else if k == "adb_path" && !v.is_null() {
                // which way adb takes to a printer that has two (`adb::Connection::to`)
                if !matches!(v.as_str(), Some("auto" | "serial" | "network")) {
                    bail!("adb_path: auto (the serial line, the network for large transfers when it is there), serial or network");
                }
                self.meta["settings"]["adb_path"] = v.clone();
            } else if k == "adb" {
                bail!("adb is chosen when the printer is made: it installs nocry-adbd on the printer's disk (on unless made with adb=off). Make a new printer to change it.");
            } else if matches!(k.as_str(), "shell" | "without" | "adb_via" | "adb_uart") {
                // they are services in the printer's storage, not switches of the emulator
                bail!("\"{k}\" is chosen when a printer is made (create NAME MODEL {k}=...): its storage is not changed afterwards");
            } else if let Some((dial, preset)) = crate::tweaks::dial_of(k, v) {
                // a dial of the create dialog (print=accurate|balanced|fast, hardware=emulated|mixed|simulated): its settings
                for note in crate::tweaks::set_dial(self, dial, &preset)? {
                    eprintln!("{note}");
                }
            } else if crate::flashforge::is_setting(k) && !v.is_null() {
                // a Creator 5's files changed before each start (its start-up's model name, its camera streamer): off unless chosen
                let checked = crate::flashforge::check_setting(self, k, v)?;
                self.meta["settings"][k] = checked;
            } else if k == crate::first_start::KEY {
                // the first-start pages and calibration skipped: written into the printer's storage now (`first_start`)
                let on = !v.is_null() && crate::first_start::check(v)?;
                let was = self.meta["settings"][k] == "on";
                if on || was {
                    let written = crate::first_start::apply(self, on)?;
                    // (a KE's Auto Z offset runs once for each time it is switched on: `first_start::after_start`)
                    self.meta.as_object_mut().unwrap().remove(crate::first_start::KE_Z_DONE);
                    if on {
                        self.meta["first_start"] = json!({"skipped": now(), "written": written});
                    } else {
                        self.meta.as_object_mut().unwrap().remove("first_start");
                    }
                }
                if on {
                    self.meta["settings"][k] = json!("on");
                } else {
                    self.meta["settings"].as_object_mut().unwrap().remove(k);
                }
            } else if k == "run" {
                // the Hardware dial under the name `create` takes it by (run=simulated|emulated|mixed)
                let Some((dial, preset)) = crate::tweaks::dial_of("hardware", v) else { bail!("run: simulated, emulated or mixed") };
                for note in crate::tweaks::set_dial(self, dial, &preset)? {
                    eprintln!("{note}");
                }
            } else if crate::simchips::is_setting(k) && crate::hw::netlist::adopted(&self.dir) {
                // a printer that runs from its hardware file: the file says how each chip runs, and the
                // setting is a way to change it there (`hw::netlist::run`); nothing of it is kept here
                for line in crate::hw::netlist::run::set_by_setting(self, k, v)? {
                    eprintln!("{line}");
                }
            } else if v.is_null() {
                self.meta["settings"].as_object_mut().unwrap().remove(k);
                if crate::simchips::is_setting(k) && k != "chips" {
                    // (a chip's own setting gone: its chosen dictionary with it)
                    let chip = k.trim_start_matches("chip.").trim_end_matches(".dict").to_string();
                    self.meta["settings"].as_object_mut().unwrap().remove(&crate::simchips::dict_key(&chip));
                    self.tidy_chip_dicts();
                }
            } else if crate::simchips::is_setting(k) {
                // a controller chip as our model of it, or as its firmware in emulation; from the next start
                // (a printer just made has no description yet: it is made now, as a start would)
                if !self.desc()["mcus"].is_array() {
                    let _ = self.prepare();
                }
                let mut desc = self.desc();
                crate::simchips::mark_simulated_only(&mut desc, &self.model(), &self.dir);
                let mut set = crate::simchips::check_setting(&desc, &self.meta["settings"], k, v).map_err(|e| anyhow!(e))?;
                let chip_of =
                    |name: &str| desc["mcus"].as_array().into_iter().flatten().find(|c| c["name"] == name).cloned().unwrap_or(Value::Null);
                for (key, value) in set.clone().as_object().into_iter().flatten() {
                    let Some(name) = key.strip_prefix("chip.").filter(|n| !n.ends_with(".dict")) else {
                        // chips=simulated: each chip speaks by its own program's dictionary, which must be there
                        if key == "chips" && value == crate::simchips::SIMULATED {
                            for c in desc["mcus"].as_array().into_iter().flatten() {
                                crate::simdict::own_check(&self.dir, c).map_err(|e| anyhow!(e))?;
                            }
                        }
                        continue;
                    };
                    match set[crate::simchips::dict_key(name)].as_str() {
                        // simulated with the dictionary of a chosen file: checked, and a copy kept in the printer's folder
                        Some(file) => {
                            let rel = crate::simdict::take(&self.dir, &chip_of(name), Path::new(file)).map_err(|e| anyhow!(e))?;
                            eprintln!("chip {name}: {} (a copy is kept in the printer's folder, {rel}); the printer's disk and the chip's flash are not changed", crate::simdict::said(&rel));
                            set[crate::simchips::dict_key(name)] = json!(rel);
                        }
                        // simulated by its own program's dictionary: said now if there is none
                        None if value == crate::simchips::SIMULATED => {
                            crate::simdict::own_check(&self.dir, &chip_of(name)).map_err(|e| anyhow!(e))?
                        }
                        None => {}
                    }
                }
                for (key, value) in set.as_object().into_iter().flatten() {
                    if value.is_null() {
                        self.meta["settings"].as_object_mut().unwrap().remove(key);
                    } else {
                        self.meta["settings"][key] = value.clone();
                    }
                }
                self.tidy_chip_dicts();
            } else if crate::hardware_mods::is_setting(k) {
                // a part fitted to the printer that its firmware does not know (the K1 CFS kit)
                crate::hardware_mods::check_setting(&self.base_model(), k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = v.clone();
                let _ = std::fs::remove_file(self.dir.join(cfs::STORE));
            } else if k == "cfs" || k == "cfs_slots" {
                // filament boxes: only on a printer whose firmware knows them
                cfs::check_setting(&self.model(), k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = v.clone();
                let _ = std::fs::remove_file(self.dir.join(cfs::STORE)); // other boxes, other spools: not as they were left
            } else if k == "feed_unit_tags" {
                // the tags of the feed unit's spools
                nano::check_setting(&self.model(), k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = v.clone();
                // other spools: not what the old ones' tags said was used (where the filaments are stays)
                let store = self.dir.join(cfs::STORE);
                if let Ok(text) = std::fs::read_to_string(&store) {
                    let kept: String = text.lines().filter(|l| !l.starts_with("tagused ")).map(|l| format!("{l}\n")).collect();
                    let _ = std::fs::write(&store, kept);
                }
            } else if matches!(k.as_str(), "feed_unit_emulation" | "feed_unit_hardware" | "feed_unit_program") {
                // the feed unit as its own program in an emulated chip (`nano`)
                nano::check_setting(&self.model(), k, v).map_err(|e| anyhow!(e))?;
                let was = nano::firmware(&self.model(), &self.meta["settings"]);
                self.meta["settings"][k] = v.clone();
                let now = nano::firmware(&self.model(), &self.meta["settings"]);
                if now {
                    self.unit_program(nano::hardware_of(&self.model(), &self.meta["settings"]))?;
                    // it must be there: said now, not at the start
                }
                if k != "feed_unit_emulation" {
                    let _ = std::fs::remove_file(self.dir.join(nano::UNIT_FLASH));
                // another board, another program: the chip anew
                } else if was != now {
                    // the filaments stay where they were left: their "at" lines go over to the other kind's file
                    let (from, to) = if now { (cfs::STORE, nano::UNIT_STORE) } else { (nano::UNIT_STORE, cfs::STORE) };
                    let at: String = std::fs::read_to_string(self.dir.join(from))
                        .unwrap_or_default()
                        .lines()
                        .filter(|l| l.starts_with("at "))
                        .map(|l| format!("{l}\n"))
                        .collect();
                    let rest: String = std::fs::read_to_string(self.dir.join(to))
                        .unwrap_or_default()
                        .lines()
                        .filter(|l| !l.starts_with("at "))
                        .map(|l| format!("{l}\n"))
                        .collect();
                    if !at.is_empty() {
                        let _ = std::fs::write(self.dir.join(to), rest + &at);
                    }
                }
            } else if crate::units::is_setting(k) {
                // the filament units with their own program, besides the nano (`units`): the program must be there
                crate::units::check_setting(&self.model(), k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = v.clone();
                for u in crate::units::wanted(&self.model(), &self.meta["settings"]) {
                    self.units_program(&u)?;
                }
            } else if k == "feed_unit" || k == "feed_unit_spools" {
                // the filament feed unit (CFS nano): only on a printer that has one
                nano::check_setting(&self.model(), k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = v.clone();
                if k == "feed_unit_spools" {
                    // other filaments: not where the old ones were left (taking the unit off and
                    // putting it back leaves them where they are, as the printer remembers them)
                    let _ = std::fs::remove_file(self.dir.join(cfs::STORE));
                    let _ = std::fs::remove_file(self.dir.join(nano::UNIT_STORE));
                }
            } else if k == "screen" && self.board().map(|b| b.image_kind() == crate::sovol::KIND).unwrap_or(false) {
                // what is connected to an SV08: a change to this printer's copy of the image
                crate::sovol::check_screen(v.as_str().unwrap_or(""))?;
                if self.running() {
                    bail!("screen: the printer's storage is changed for it, so only while it is off");
                }
                let image = self.image();
                self.may_write(&crate::sovol::root(&image)?).map_err(|e| {
                    anyhow!(
                        "{e} For the screen: start the printer, shut its system down (Mainsail's power menu: Shutdown; \
                             or Moonraker's POST /machine/shutdown), wait until the console says \"reboot: Power down\", \
                             switch it off, then change the setting."
                    )
                })?;
                crate::sovol::set_screen(&image, v.as_str().unwrap_or(""))?;
                self.meta["settings"][k] = v.clone();
            } else if k == "hardware" {
                // what the simulated machine is described from (`hardware_config`)
                if !matches!(v.as_str(), Some("stock" | "config")) {
                    bail!("hardware: stock (the stock configuration the printer was made with, and its mods: for another firmware that writes its own printer.cfg, such as SimpleAF) or config (the printer's own printer.cfg at each start, the default)");
                }
                self.meta["settings"][k] = v.clone();
                // (going in the next release: said once here, as at a start)
                if crate::hw::netlist::adopted(&self.dir) {
                    eprintln!(
                        "note: {}",
                        crate::mods::going(&self.meta, &self.id).filter(|_| v == "stock").unwrap_or_else(|| format!(
                            "The setting hardware= no longer does anything for this printer, which runs from its {}. It will be removed in the next release.",
                            crate::hw::FILE
                        ))
                    );
                }
            } else if k == "eth_fault" || k == "eth_trace" {
                // the Ethernet PHY of the X2000E boards (x2000_eth.c): a fault to reproduce, a trace; from the next start
                let ok = match k.as_str() {
                    "eth_fault" => matches!(v.as_str(), Some("off" | "pb28_phy_wedge")),
                    _ => matches!(v.as_str(), Some("on" | "off")),
                };
                if self.board().map(|b| b.machine() != "k1").unwrap_or(true) {
                    bail!("{k}: only on the K1 family's boards (their Ethernet PHY is modelled)");
                }
                if !ok {
                    bail!("{k}: {}", if k == "eth_fault" { "off or pb28_phy_wedge" } else { "on or off" });
                }
                self.meta["settings"][k] = v.clone();
            } else if k == "usb_hub" {
                // the hub on the board in front of its USB port (boards.json "usb": {"hub"}); from the next start
                // (the Zero 2 W: a hub a person puts in its port, or none)
                let board = self.board().ok();
                if board.as_ref().and_then(|b| b.usb_hub()).is_none() {
                    bail!("usb_hub: only on the boards whose one USB port has a hub on the board (the K1 family, the Nebula Pad) and on the Raspberry Pi Zero 2 W");
                }
                if board.is_some_and(|b| !b.usb_hub_sockets().is_empty()) {
                    if !matches!(v.as_str(), Some("usb2" | "usb1" | "none")) {
                        bail!("usb_hub: usb2 (a USB 2.0 hub in the port, high speed), usb1 (a USB 1.1 hub: everything on it at full speed, 12 Mb/s) or none (the board plugged straight in; the default)");
                    }
                } else if !matches!(v.as_str(), Some("usb2" | "usb1")) {
                    bail!("usb_hub: usb2 (a USB 2.0 hub: high speed, as on the board; the default) or usb1 (a USB 1.1 hub: everything on the socket at full speed, 12 Mb/s, as with a slow hub in between)");
                }
                self.meta["settings"][k] = v.clone();
            } else if k == "spl" {
                // the Creator 5's boot stage: played in its place (the default) or run from the eMMC (x2600.c); from the next start
                if self.board().map(|b| b.machine() != "creator5").unwrap_or(true) {
                    bail!("spl: only on the Creator 5 and Creator 5 Pro");
                }
                if !matches!(v.as_str(), Some("run" | "played")) {
                    bail!("spl: run (the boot stage on the eMMC runs and starts Linux, as on the printer) or played (its work done in its place; the default)");
                }
                self.meta["settings"][k] = v.clone();
            } else if k == crate::composite::KEY {
                // (composite: EXPERIMENTAL) camera and sticks as one bulk-only USB device, no hub; from the next start
                self.meta["settings"][k] = crate::composite::check_setting(self.board().ok().as_ref(), v)?;
                // (on the stock firmware of the K1 family and the Nebula Pad: our camera udev rule in or out, at once when off)
                crate::composite::after_set(self)?;
            } else if k == "sound" {
                // the printer's buzzer on this computer's sound card (`sound`): the launcher's window plays it, at once
                if !matches!(v.as_str(), Some("on" | "off")) {
                    bail!("sound: on or off (not set: as the launcher's Preferences say)");
                }
                self.meta["settings"][k] = v.clone();
            } else if k == "sound_volume" {
                let n = v.as_u64().or_else(|| v.as_str().and_then(|s| s.parse().ok())).filter(|n| *n <= 100);
                let Some(n) = n else { bail!("sound_volume: 0..100 (not set: as the launcher's Preferences say)") };
                self.meta["settings"][k] = json!(n);
            } else if k == N32_STAGE_TIMEOUT {
                // for tests only (see the constant): from the next start
                self.meta["settings"][k] = check_stage_timeout(v)?;
            } else if k == "fast_heat" || k == "heat_scale" {
                // the simulated heaters (heat_description): from the next start
                self.meta["settings"][k] = check_heat_setting(k, v)?;
            } else if k == "mips_big_tlb" {
                // LESS FAITHFUL, opt-in: the XBurst2's JTLB of 4096 entries (SCRIBBLER_MIPS_JTLB, runner.rs): from the next start
                if !crate::tweaks::applies_to(k, &self.model()) {
                    bail!("mips_big_tlb: only on a printer whose board has an Ingenic MIPS processor (X2000E, X2600)");
                }
                let v = crate::tweaks::check_setting(k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = if v == "off" { Value::Null } else { v };
            } else if k == OWN_KERNEL {
                // a system of the user's own, started in place of the one on the printer's disk (x2000.c -kernel): from the next start
                if self.board().map(|b| !matches!(b.machine(), "k1" | "nebula")).unwrap_or(true) {
                    bail!("kernel: only on the Ingenic X2000E boards (the K1 family, the Nebula Pad's printers)");
                }
                let kept = self.dir.join(OWN_KERNEL_FILE);
                match v.as_str() {
                    Some("off" | "") => {
                        let _ = std::fs::remove_file(&kept);
                        if let Some(o) = self.meta["settings"].as_object_mut() {
                            o.remove(k);
                        }
                    }
                    Some(file) => {
                        let image = std::fs::read(file).with_context(|| format!("kernel: cannot read {file}"))?;
                        check_own_kernel(&image).map_err(|e| anyhow!("kernel: {file} {e}"))?;
                        std::fs::write(&kept, &image)?;
                        // (the file's name only, never its path: no home folder in the settings)
                        let name = Path::new(file).file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
                        self.meta["settings"][k] = json!(name);
                    }
                    None => bail!("kernel: a uImage file, or off"),
                }
            } else if k == "outside" {
                // off: the printer reaches nothing beyond this computer (no internet, no local network); its own servers stay
                // reachable on this computer's ports (runner.rs: the user network's restrict=on): from the next start
                match v.as_str() {
                    Some("on") => {
                        if let Some(o) = self.meta["settings"].as_object_mut() {
                            o.remove(k);
                        }
                    }
                    Some("off") => self.meta["settings"][k] = json!("off"),
                    _ => bail!("outside: on (the default) or off"),
                }
            } else if k == "flash_times" {
                // the mainboard chip's flash as its debug port's host sees it (docs/swd.md): the data sheet's typical times, or
                // its longest ones, or a time per word in microseconds, for trying a programming tool (the chip's
                // flash-prog-us): from the next start
                if self.board().map(|b| b.machine() != "k1").unwrap_or(true) {
                    bail!("flash_times: only on the K1 family's boards (the mainboard chip's debug port is wired to the board there)");
                }
                let us = v.as_u64().or_else(|| v.as_str().and_then(|s| s.parse().ok()));
                match (v.as_str(), us) {
                    (Some("typical" | "off"), _) => {
                        if let Some(o) = self.meta["settings"].as_object_mut() {
                            o.remove(k);
                        }
                    }
                    (Some("max"), _) => self.meta["settings"][k] = json!("max"),
                    (_, Some(us)) if (48..=1_000_000).contains(&us) => self.meta["settings"][k] = json!(us),
                    _ => bail!("flash_times: typical (the default), max, or the microseconds a word takes (48 to 1000000)"),
                }
            } else if k == "touch_addr" {
                // the K1 family's touch chip (a Goodix GT9xx): its bus address from power-on until a system resets it (x2000.c touch-addr)
                if self.board().map(|b| b.machine() != "k1").unwrap_or(true) {
                    bail!("touch_addr: only on the K1 family's boards (their touch chip takes its address at a reset)");
                }
                match v.as_str().map(str::to_ascii_lowercase).as_deref() {
                    Some("0x5d") => {
                        if let Some(o) = self.meta["settings"].as_object_mut() {
                            o.remove(k);
                        }
                    }
                    Some("0x14") => self.meta["settings"][k] = json!("0x14"),
                    _ => bail!("touch_addr: 0x5d (the default) or 0x14"),
                }
            } else if k == "ports" {
                // more of the printer's TCP ports on this computer, beside the usual ones (`allocate_ports`): from the next start
                let list = check_ports(v).map_err(|e| anyhow!(e))?;
                // (the WebRTC page's port stays while the browser live view wants it)
                let live = (self.meta["settings"][crate::liveview::KEY] == "on").then(|| crate::liveview::GUEST_PORT.to_string());
                if let Some(o) = self.meta["net_more"].as_object_mut() {
                    o.retain(|g, _| {
                        MORE_GUEST_PORTS.iter().any(|m| m.to_string() == *g)
                            || list.iter().any(|p| p.to_string() == *g)
                            || live.as_ref() == Some(g)
                    });
                }
                if list.is_empty() {
                    if let Some(o) = self.meta["settings"].as_object_mut() {
                        o.remove(k);
                    }
                } else {
                    self.meta["settings"][k] = json!(list);
                }
            } else if k == crate::height::KEY {
                // the height check's tolerance (mm) or off (`height`): at once
                match crate::height::check_setting(v).map_err(|e| anyhow!(e))? {
                    Some(t) if (t - crate::height::TOLERANCE_MM).abs() < 1e-9 => {
                        self.meta["settings"].as_object_mut().map(|o| o.remove(k));
                    }
                    Some(t) => self.meta["settings"][k] = json!(t),
                    None => self.meta["settings"][k] = json!("off"),
                }
            } else if k == crate::liveview::KEY {
                // LESS FAITHFUL, opt-in: the T113 boards' WebRTC page shown in a browser here, its calls' addresses changed
                // (`liveview`): from the next start
                if !crate::tweaks::applies_to(k, &self.model()) {
                    bail!("{k}: only on the printers whose camera page is WebRTC (the Hi, the Ender-3 V4, the K2 and K3 families, the SPARKX i7 and i8)");
                }
                let v = crate::tweaks::check_setting(k, v).map_err(|e| anyhow!(e))?;
                if v == "off" {
                    // (its port of this computer goes with it, unless the setting `ports` wants the printer's 8000 too)
                    let page = crate::liveview::GUEST_PORT;
                    let kept = MORE_GUEST_PORTS.contains(&page)
                        || self.meta["settings"]["ports"].as_array().into_iter().flatten().any(|p| p.as_u64() == Some(page as u64));
                    if !kept {
                        if let Some(o) = self.meta["net_more"].as_object_mut() {
                            o.remove(&page.to_string());
                        }
                    }
                }
                self.meta["settings"][k] = if v == "off" { Value::Null } else { v };
            } else if k == "fast_restart" {
                // LESS FAITHFUL, opt-in: Creality's loader in the chips skips its 16 s after a reset the chip's own program
                // asked for (the chips' boot-fast=on, runner.rs chip_args_with): from the next start
                if !crate::tweaks::applies_to(k, &self.model()) {
                    bail!("fast_restart: only on a printer whose controller chips start in Creality's boot loader (the K1 family, the Nebula Pad's printers, the Hi, the K2 and K3 families)");
                }
                let v = crate::tweaks::check_setting(k, v).map_err(|e| anyhow!(e))?;
                self.meta["settings"][k] = if v == "off" { Value::Null } else { v };
            } else if k == "accel_ideal" || k == "accel_exact" || k == "resonance" {
                // the accelerometers (resonance::describe): from the next start; "model" is the model's own profile again
                let checked = crate::tweaks::check_setting(k, v).map_err(|e| anyhow!(e))?;
                if k == "resonance" {
                    // the file a profile came from, its name only (never a path: no home folder in the settings): the window says it
                    match crate::resonance::file_name(v) {
                        Some(name) if !checked.is_string() => self.meta["settings"]["resonance_file"] = json!(name),
                        _ => {
                            if let Some(o) = self.meta["settings"].as_object_mut() {
                                o.remove("resonance_file");
                            }
                        }
                    }
                }
                self.meta["settings"][k] = if checked == "model" || checked == "off" { Value::Null } else { checked };
            } else if k == "resonance_file" {
                bail!("resonance_file: set through resonance=FILE (the file's name), not directly");
            } else if k == crate::serial_screen::MODE_KEY && self.board().map(|b| b.serial_screen().is_some()).unwrap_or(false) {
                // how the touch screen with a processor of its own runs (`serial_screen`): from the next start; the
                // panel's flash file stays, so the screen program and its EEPROM go over to the other mode
                match crate::serial_screen::check_mode(self.board().ok().as_ref(), v)? {
                    Some(x) => self.meta["settings"][k] = x,
                    None => {
                        self.meta["settings"].as_object_mut().map(|o| o.remove(k));
                    }
                }
            } else if k == crate::serial_screen::VERSION_KEY {
                // the version number the touch screen is told in place of the printer software's own (`serial_screen`):
                // from the next start; not set - the screen program's own
                match crate::serial_screen::check_version(self.board().ok().as_ref(), v)? {
                    Some(x) => self.meta["settings"][k] = x,
                    None => {
                        self.meta["settings"].as_object_mut().map(|o| o.remove(k));
                    }
                }
            } else if k == "plastic_keep" {
                // how many recordings of the simulated plastic are kept (plastic.rs prune); 0: all
                let n = v.as_u64().or_else(|| v.as_str().and_then(|s| s.trim().parse().ok())).filter(|n| *n <= crate::plastic::KEEP_MAX);
                let Some(n) = n else {
                    bail!("plastic_keep: how many recordings of the simulated plastic to keep, 0..1000 (0: all; not set: 5)")
                };
                self.meta["settings"][k] = json!(n);
            } else if crate::tweaks::is_setting(k) {
                // a live tweak (heat_soak): saved here, applied by `tweaks`
                self.meta["settings"][k] = crate::tweaks::check_setting(k, v).map_err(|e| anyhow!(e))?;
            } else if k == "network" && v.as_str() == Some("both") {
                // Ethernet and Wi-Fi at once: only where the model has both (the K1 Max)
                let model = self.model();
                let offered = model["networks"].as_array().is_some_and(|n| n.iter().any(|k| k == "both"));
                if !offered || self.board().map(|b| b.network_pair("both").is_none()).unwrap_or(true) {
                    bail!("network: \"both\" (Ethernet and Wi-Fi at once) only on a printer that has both (the K1 Max)");
                }
                self.meta["settings"][k] = v.clone();
            } else if k == "wifi" {
                let chips = self.board().map(|b| b.wifi_chips()).unwrap_or_default();
                if !chips.iter().any(|c| Some(c.as_str()) == v.as_str()) {
                    bail!(
                        "wifi: this printer's board can have {}",
                        if chips.is_empty() { "no other Wi-Fi chip than its own".to_string() } else { chips.join(", ") }
                    );
                }
                self.meta["settings"][k] = v.clone();
            } else {
                self.meta["settings"][k] = v.clone();
            }
        }
        self.save()
    }

    /// The copies of chosen dictionaries (`simdict`) that no chip is set to speak by any more go.
    pub fn tidy_chip_dicts(&self) {
        let settings = crate::hw::netlist::run::settings(self);
        let keep: Vec<String> =
            crate::simchips::names(&self.desc()).into_iter().filter(|n| crate::simchips::dict_of(&settings, n).is_some()).collect();
        crate::simdict::tidy(&self.dir, &keep);
    }

    pub fn delete(self) -> Result<()> {
        if self.running() {
            bail!("power it off first");
        }
        let run = self.run_dir();
        if !run.starts_with(&self.dir) {
            let _ = std::fs::remove_dir_all(run);
        }
        std::fs::remove_dir_all(&self.dir)?;
        Ok(())
    }

    // ---- looking in

    /// The logs there are: [{"id", "name"}].
    pub fn logs(&self) -> Value {
        let mut out =
            vec![json!({"id": "klippy", "name": "Klipper (klippy.log)"}), json!({"id": "console", "name": "Board's serial console"})];
        for c in self.chip_names() {
            out.push(json!({"id": format!("wire-{c}"), "name": format!("Klipper and the chip \"{c}\", decoded")}));
        }
        for c in self.chip_names() {
            out.push(json!({"id": c, "name": format!("Emulator of the chip \"{c}\"")}));
        }
        if nano::firmware(&self.model(), &self.meta["settings"]) {
            out.push(json!({"id": "unit-console", "name": "Feed unit's own program: its log"}));
            out.push(json!({"id": "unit", "name": "Emulator of the feed unit"}));
        }
        out.push(json!({"id": "pad", "name": "Emulator of the board"}));
        out.push(json!({"id": "launch", "name": "Start"}));
        Value::Array(out)
    }

    pub fn log(&self, which: &str, lines: usize) -> String {
        // (the last lines to read along come from the file's end; a caller that asks for thousands - a search
        // through the log - is given up to 8 MB of it)
        let whole = lines > 2000;
        let run = self.run_dir();
        let chips = self.chip_names();
        let path = match which {
            "console" => run.join("console.log"),
            "launch" => self.dir.join("launch.log"),
            "pad" => run.join("pad.err"),
            "unit" => run.join("unit.err"),
            "unit-console" => {
                // as the program writes it for a terminal: without the colours
                let text = String::from_utf8_lossy(&tail(&run.join(nano::UNIT_CONSOLE), if whole { 8_000_000 } else { 400_000 }))
                    .replace('\r', "");
                let mut plain = String::new();
                let mut chars = text.chars();
                while let Some(c) = chars.next() {
                    if c == '\u{1b}' {
                        for d in chars.by_ref() {
                            if d.is_ascii_alphabetic() {
                                break;
                            }
                        }
                    } else {
                        plain.push(c);
                    }
                }
                return last_lines(&plain, lines);
            }
            "klippy" => {
                // read from the image: while the printer runs, what it has not yet written out is missing
                let image = self.data_image();
                let Some(fs) = self.data_fs(&image) else { return String::new() };
                // (the Snapmaker U1: printer_data/logs is a link into another partition, and klippy.log there one
                // back to klippylogs; OpenCreator from Scratch: its own folder - KLIPPER_LOGS_STORED)
                let data = KLIPPER_LOGS_STORED
                    .iter()
                    .map(|p| fs.read(&format!("{}/{p}", self.data_dir())))
                    .find(|d| !d.is_empty())
                    .unwrap_or_default();
                let text = String::from_utf8_lossy(&data[data.len().saturating_sub(if whole { 8_000_000 } else { 400_000 })..]).to_string();
                let keep: Vec<&str> = text
                    .lines()
                    .filter(|l| {
                        !l.starts_with("Stats ")
                            && !l.starts_with("Receive: ")
                            && !l.starts_with("Sent ")
                            && !l.get(..90).unwrap_or(l).contains("Stats ")
                            && !l.contains("Resetting prediction variance")
                    })
                    .collect();
                return keep[keep.len().saturating_sub(lines)..].join("\n");
            }
            w if w.starts_with("wire-") && chips.iter().any(|c| c == &w[5..]) => return self.wire(&w[5..], lines),
            w if chips.iter().any(|c| c == w) => run.join(format!("{w}.err")),
            _ => return String::new(),
        };
        last_lines(&String::from_utf8_lossy(&tail(&path, if whole { 8_000_000 } else { 200_000 })).replace('\r', ""), lines)
    }

    /// The last messages between Klipper and a chip, decoded.
    fn wire(&self, chip: &str, lines: usize) -> String {
        let desc = self.desc();
        let fw = desc["mcus"]
            .as_array()
            .into_iter()
            .flatten()
            .find(|c| c["name"] == chip)
            .and_then(|c| c["firmware"].as_str().map(str::to_string));
        let Some(d) = fw.and_then(|f| firmware::dictionary(&self.dir.join("fw").join(f))) else {
            return "no dictionary for this chip's firmware".into();
        };
        let dic = proto::Dictionary::new(&d);
        let raw = String::from_utf8_lossy(&tail(&self.run_dir().join(format!("tap-{chip}.log")), 60_000)).to_string();
        let (mut to, mut from) = (Vec::new(), Vec::new());
        let mut out = Vec::new();
        for line in raw.lines().skip(1) {
            let p: Vec<&str> = line.split_whitespace().collect();
            if p.len() != 3 {
                continue;
            }
            let Some(bytes) = proto::unhex(p[2]) else { continue };
            let buf = if p[1] == ">" { &mut to } else { &mut from };
            buf.extend(bytes);
            for payload in proto::split_blocks(buf) {
                for m in dic.decode(&payload) {
                    out.push(format!(
                        "{:>10.3}  {}  {m}",
                        p[0].parse::<f64>().unwrap_or(0.0),
                        if p[1] == ">" { "Klipper ->" } else { "<- chip   " }
                    ));
                }
            }
        }
        out[out.len().saturating_sub(lines)..].join("\n")
    }

    /// The ports of this computer that lead to the running printer's servers (`services::Ports`),
    /// when it has a network.
    fn service_ports(&self) -> Option<crate::services::Ports> {
        let network = self.meta["settings"]["network"].as_str().unwrap_or("none");
        let p = self.meta["net_port"].as_u64().filter(|_| network != "none")? as u16;
        let mut web = vec![(p, 80)];
        web.extend(
            self.net_more().into_iter().filter(|(g, _)| *g != SSH_GUEST_PORT && *g != CAMERA_GUEST_PORT).map(|(g, h)| (h as u16, g)),
        );
        web.push((p + 2, 4408));
        Some(crate::services::Ports { web, moonraker: p + 3, creality: p + 1 })
    }

    /// Which services the running printer has (`services::detect`: "job", "web", "web_port",
    /// "pages", ...), with "at" (when asked). None without a network. Asked again when `fresh`,
    /// after a start (the run directory is new), and every so often: every 15 s while all
    /// answer, every 4 s while something does not (a printer coming up; SimpleAF installed
    /// over Creality's services restarts them).
    pub fn services(&self, fresh: bool) -> Option<Value> {
        let ports = self.service_ports()?;
        let file = self.run_dir().join("services.json");
        if !fresh {
            if let Some(v) = std::fs::read(&file).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok()) {
                let age = now() - v["at"].as_f64().unwrap_or(0.0);
                let whole = !v["job"].is_null() && !v["web"].is_null() && v["klippy"] != "startup";
                if (0.0..if whole { 15.0 } else { 4.0 }).contains(&age) {
                    let mut v = v;
                    crate::services::choose(&mut v); // by the preference now (Mainsail or Fluidd first)
                    return Some(v);
                }
            }
        }
        let mut v = crate::services::detect(&ports);
        v["at"] = json!(now());
        if file.parent().is_some_and(Path::is_dir) {
            let tmp = file.with_extension(format!("tmp{}", std::process::id()));
            if std::fs::write(&tmp, v.to_string()).is_ok() {
                let _ = std::fs::rename(&tmp, &file);
            }
        }
        Some(v)
    }

    /// Something asked of the running printer over its network, as Mainsail or Creality Print
    /// would: through Moonraker where it has it, else through Creality's LAN service
    /// (`services`). "status"; "files" (the G-code files on it: "files"); "send" (arg: a G-code
    /// file of this computer; it is put on the printer and printed); "upload" (the same without
    /// printing); "print" (arg: a file on the printer); "pause", "resume", "stop"; "gcode" (arg:
    /// a command); "nozzle", "bed" (arg: degrees, 0: off). Always answers with the job's state
    /// after it ("job") and which service it went through ("via": "moonraker" | "creality");
    /// through Creality's, what was changed has "ack": whether the printer reported it done
    /// (`lan::Printer::set_within`). $SCRIBBLER_LAN_VIA (creality | moonraker) asks that service
    /// whatever else the printer has: the Hi, the K2 family and the K3 have both.
    pub fn lan(&self, action: &str, arg: &str) -> Result<Value> {
        self.lan_via(action, arg, &std::env::var("SCRIBBLER_LAN_VIA").unwrap_or_default())
    }

    /// `lan` through the service `via` ("creality" | "moonraker"), or the one chosen as ever ("").
    pub fn lan_via(&self, action: &str, arg: &str, via: &str) -> Result<Value> {
        let network = self.meta["settings"]["network"].as_str().unwrap_or("none");
        let Some(port) = self.meta["net_port"].as_u64().filter(|_| network != "none") else {
            bail!("This printer has no network (Settings), so nothing can be sent to it while it runs.");
        };
        let via = via.trim().to_lowercase();
        if !["", "creality", "moonraker"].contains(&via.as_str()) {
            bail!("no service \"{via}\" to ask (creality, moonraker)");
        }
        let mut found = self.services(false).unwrap_or(Value::Null);
        if found["job"].is_null() && action != "status" {
            found = self.services(true).unwrap_or(Value::Null);
        }
        if via == "moonraker" || (via.is_empty() && found["job"] == "moonraker") {
            let r = self.moonraker_lan(port as u16 + 3, action, arg);
            if r.is_err() && action == "status" {
                // gone since it was found (a restart, SimpleAF taken off): asked again next time
                let _ = std::fs::remove_file(self.run_dir().join("services.json"));
            }
            return r;
        }
        if via.is_empty() && found["job"].is_null() {
            bail!("Neither Moonraker (the printer's port 7125, here {}) nor Creality's service (its 9999, here {}) answers on the printer's network yet.", port + 3, port + 1);
        }
        let mut p = crate::lan::Printer::connect(port as u16 + 1, port as u16)?;
        let mut out = json!({"via": "creality"});
        let degrees = || arg.trim().parse::<f64>().map(|v| v.max(0.0).round() as i64).unwrap_or(0);
        match action {
            "status" => {}
            "files" => out["files"] = json!(p.files()?),
            "send" | "upload" => {
                let name = p.upload(Path::new(arg))?;
                if action == "send" {
                    out["ack"] = p.print(&name)?;
                }
                out["name"] = json!(name);
            }
            "print" => out["ack"] = p.print(arg)?,
            // as through Moonraker: until the printer says it has (it parks the head, heats again;
            // 44 s for a pause while a K1C was heating), 2 minutes at most
            "pause" => out["ack"] = p.set_within(json!({"pause": 1}), Duration::from_secs(120))?,
            "resume" => out["ack"] = p.set_within(json!({"pause": 0}), Duration::from_secs(120))?,
            "stop" => out["ack"] = p.set_within(json!({"stop": 1}), Duration::from_secs(120))?,
            "gcode" => {
                out["ack"] = p.set(json!({"gcodeCmd": arg}))?;
                out["answers"] = out["ack"]["answers"].clone();
            }
            "nozzle" => out["ack"] = p.set(json!({"nozzleTempControl": degrees()}))?,
            "bed" => out["ack"] = p.set(json!({"bedTempControl": {"num": 0, "val": degrees()}}))?,
            _ => bail!("unknown request: {action}"),
        }
        out["job"] = p.summary();
        Ok(out)
    }

    /// `lan` through Moonraker, at `port` of this computer.
    fn moonraker_lan(&self, port: u16, action: &str, arg: &str) -> Result<Value> {
        let m = crate::moonraker::Moonraker::at(port);
        let mut out = json!({"via": "moonraker"});
        let degrees = || arg.trim().parse::<f64>().map(|v| v.max(0.0)).unwrap_or(0.0);
        match action {
            "status" => {}
            "files" => out["files"] = m.files()?,
            "send" | "upload" => out["name"] = json!(m.upload(Path::new(arg), action == "send")?),
            "print" => m.start(arg)?,
            "pause" => m.pause()?,
            "resume" => m.resume()?,
            "stop" => m.cancel()?,
            "gcode" => {
                m.gcode(arg, Duration::from_secs(900))?;
                out["answers"] = json!(["ok"]);
            }
            "nozzle" => m.gcode(&format!("M104 S{}", degrees()), Duration::from_secs(30))?,
            "bed" => m.gcode(&format!("M140 S{}", degrees()), Duration::from_secs(30))?,
            _ => bail!("unknown request: {action}"),
        }
        out["job"] = m.job()?;
        // (the Snapmaker U1: a calibration step that waits for a hand, for the window to point at its control)
        if action == "status" && self.board().map(|b| b.image_kind() == crate::snapmaker::KIND).unwrap_or(false) {
            if let Some(asks) = m.asks() {
                out["asks"] = asks;
            }
        }
        // (the Creator 5: its holder calibration waiting for the carriage pushed by hand)
        if action == "status" && self.board().map(|b| b.image_kind() == crate::flashforge::KIND).unwrap_or(false) {
            if let Some(asks) = m.c5_asks() {
                out["asks"] = asks;
            }
        }
        Ok(out)
    }

    /// A G-code command given to the running printer's Klipper, and what Klipper said to it.
    /// Through Moonraker where the printer has it (the Allwinner printers, SimpleAF: its answer
    /// is Klipper's own, an error with its message), else as Creality Print would send it.
    /// Both go over the printer's network: it must have one and have joined it.
    pub fn gcode(&self, script: &str) -> Result<Value> {
        // FIRMWARE_RESTART by the first way that takes it, the adb link to Klipper's socket last (klippy_socket.rs)
        if script.trim().eq_ignore_ascii_case("FIRMWARE_RESTART") {
            return crate::klippy_socket::firmware_restart(self);
        }
        let network = self.meta["settings"]["network"].as_str().unwrap_or("none");
        let Some(port) = self.meta["net_port"].as_u64().filter(|_| network != "none") else {
            if crate::adb::has(self) {
                return crate::klippy_socket::gcode(self, script, Duration::from_secs(900));
            }
            bail!("This printer has no network (Settings), so nothing can be sent to it while it runs.");
        };
        // the fourth of the forwarded ports is Moonraker's (GUEST_PORTS)
        let m = crate::moonraker::Moonraker::at(port as u16 + 3);
        if m.info(crate::services::WAIT).is_ok() {
            m.gcode(script, Duration::from_secs(900))?;
            return Ok(json!({"via": "moonraker", "answer": "ok"}));
        }
        let r = match self.lan("gcode", script) {
            Ok(r) => r,
            // (not on the network: Klipper's socket through the adb link, where the printer has one)
            Err(e) => match crate::adb::has(self).then(|| crate::klippy_socket::gcode(self, script, Duration::from_secs(900))) {
                Some(Ok(v)) => return Ok(v),
                _ => return Err(e.context("The printer does not answer on its network. Has it joined it? (Its Wi-Fi page: \"scribbler-open\", or \"scribbler\" with the password scribbler.)")),
            },
        };
        Ok(json!({"via": "lan", "answer": r["answers"]}))
    }

    /// What Klipper said and was told after `since` (Moonraker's time, s; 0 for all it keeps), as
    /// Mainsail's console shows it: Moonraker's gcode_store, the last 200 at most, oldest first -
    /// {"messages": [{"time", "type" ("command" | "response"), "message", "error" (bool:
    /// `message_is_error`)}], "via": "moonraker"}; the next call takes the last one's time. A printer without Moonraker
    /// (Creality's own LAN protocol only) has no such store: an error says so.
    pub fn gcode_messages(&self, since: f64) -> Result<Value> {
        let network = self.meta["settings"]["network"].as_str().unwrap_or("none");
        let Some(port) = self.meta["net_port"].as_u64().filter(|_| network != "none") else {
            bail!("This printer has no network (Settings): Klipper's messages come over it.");
        };
        let url = format!("http://127.0.0.1:{}/server/gcode_store?count=200", port + 3);
        let r = ureq::get(&url).timeout(std::time::Duration::from_secs(5)).call().map_err(|_| {
            anyhow!("Klipper's messages: no Moonraker answers on this printer's network (not up yet, or a printer without it)")
        })?;
        let v: Value = serde_json::from_str(&r.into_string()?)?;
        let all = v["result"]["gcode_store"].as_array().cloned().unwrap_or_default();
        let messages: Vec<Value> = all
            .into_iter()
            .filter(|m| m["time"].as_f64().unwrap_or(0.0) > since)
            .map(|mut m| {
                m["error"] = json!(m["type"] != "command" && message_is_error(m["message"].as_str().unwrap_or("")));
                m
            })
            .collect();
        Ok(json!({"via": "moonraker", "messages": messages}))
    }

    /// The G-code files on the printer.
    pub fn files(&self) -> Value {
        let image = self.data_image();
        let Some((fs, dir)) = self.data_place(&image, "gcodes") else { return json!([]) };
        fs.list(&dir)
            .into_iter()
            .filter(|e| !e.dir && (e.name.to_lowercase().ends_with(".gcode") || e.name.to_lowercase().ends_with(".g")))
            .map(|e| json!({"name": e.name, "bytes": e.bytes}))
            .collect()
    }

    /// Puts a G-code file on the printer, as from a USB stick. Only while it is off.
    pub fn upload(&self, file: &Path) -> Result<String> {
        if self.running() {
            bail!("Files can be put on the printer only while it is off.");
        }
        let name: String = file
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .chars()
            .map(|c| if c.is_ascii_alphanumeric() || "._-".contains(c) { c } else { '_' })
            .collect();
        let image = self.data_image();
        let fs = self.data_fs(&image).ok_or_else(|| anyhow!("the printer's storage has no data partition"))?;
        if fs.list(&format!("{}/printer_data", self.data_dir())).is_empty() {
            bail!("This printer has not been started yet: its storage is still empty. Start it once first.");
        }
        // (the Snapmaker U1's gcodes is a link to another partition: written there)
        let (fs, dir) = self.data_place(&image, "gcodes").ok_or_else(|| anyhow!("the printer's storage has no data partition"))?;
        self.may_write(&fs)?;
        fs.mkdirs(&dir)?;
        fs.write(&format!("{dir}/{name}"), file)?;
        Ok(name)
    }
}

/// A line of Klipper's console that reports an error: Klipper's own "!! ...", and Creality's
/// error codes ("{\"code\":\"key849\", ...}"; key61 is its "unknown command").
pub fn message_is_error(m: &str) -> bool {
    let m = m.trim_start();
    m.starts_with("!!") || m.starts_with("Error") || m.contains("\"code\":\"key")
}

/// The bed the views draw (status "bed": [x, y, z] mm): as the printer's own hardware file has it - its bed's
/// size and how far Z travels - so a generic printer, a drafted or imported configuration and a file edited by
/// hand show the bed the printer really has; the model's figure where the file says nothing (no file, no bed
/// size; for the height, no Z range), and null where neither does (the window then draws 220 x 220 x 250).
fn view_bed(dir: &Path, model_bed: &Value) -> Value {
    view_bed_from(crate::hw::netlist::bed(dir), model_bed)
}

fn view_bed_from(file: Option<(f64, f64, Option<f64>)>, model_bed: &Value) -> Value {
    match file {
        Some((x, y, z)) => match z.or_else(|| model_bed[2].as_f64()) {
            Some(z) => json!([x, y, z]),
            None => json!([x, y, 250.0]),
        },
        None => model_bed.clone(),
    }
}

/// Bytes a file takes on the disk (an image is mostly holes).
fn disk_usage(path: &Path) -> u64 {
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        std::fs::metadata(path).map(|m| m.blocks() * 512).unwrap_or(0)
    }
    #[cfg(not(unix))]
    {
        std::fs::metadata(path).map(|m| m.len()).unwrap_or(0)
    }
}

/// Copies an image, leaving holes where it is all zeroes.
pub(crate) fn copy_sparse(from: &Path, to: &Path, say: &dyn Fn(&str)) -> Result<()> {
    let mut src = std::fs::File::open(from)?;
    let len = src.metadata()?.len();
    let mut dst = std::fs::File::create(to)?;
    disk::make_sparse(&dst);
    dst.set_len(len)?;
    let mut buf = vec![0u8; 1 << 20];
    let (mut at, mut said) = (0u64, 0u64);
    while at < len {
        let n = src.read(&mut buf)?;
        if n == 0 {
            break;
        }
        if buf[..n].iter().any(|&b| b != 0) {
            dst.seek(SeekFrom::Start(at))?;
            dst.write_all(&buf[..n])?;
        }
        at += n as u64;
        if at - said >= 1 << 30 {
            said = at;
            say(&format!("copied {} of {} GiB", at >> 30, len >> 30));
        }
    }
    Ok(())
}

fn copy_dir(from: &Path, to: &Path) -> Result<()> {
    std::fs::create_dir_all(to)?;
    for e in std::fs::read_dir(from)? {
        let e = e?;
        if e.file_type()?.is_dir() {
            copy_dir(&e.path(), &to.join(e.file_name()))?;
        } else {
            std::fs::copy(e.path(), to.join(e.file_name()))?;
        }
    }
    Ok(())
}

/// The first of a printer's possible run directories whose socket paths are short enough
/// (the longest socket name has 26 characters with its separator; a socket's path may have
/// 103 on macOS, 107 on Linux): the printer's own "run"; the temporary directory; /tmp, as
/// macOS's own temporary directory is some 50 characters deep; and there under a short
/// name made from the id, for a printer with a long one.
fn run_dir_among(own: PathBuf, temp: &Path, user: &str, id: &str) -> PathBuf {
    let fits = |p: &Path| p.as_os_str().len() + 26 < 100;
    if fits(&own) {
        return own;
    }
    let named = format!("scribbler-{user}");
    // (FNV-1a: the same for every build of this program, which the launcher and a printer's run both ask)
    let short = format!("{:016x}", id.bytes().fold(0xcbf29ce484222325u64, |h, b| (h ^ b as u64).wrapping_mul(0x100000001b3)));
    let tmp = Path::new("/tmp");
    [temp.join(&named).join(id), tmp.join(&named).join(id), tmp.join(&named).join(&short)]
        .into_iter()
        .find(|p| fits(p))
        .unwrap_or_else(|| tmp.join(&named).join(&short))
}

#[cfg(test)]
mod run_dir_tests {
    use super::*;

    #[test]
    fn the_bed_drawn_is_the_hardware_files() {
        // a generic printer (no bed in models.json) drafted from a 300 x 300 configuration with Z to 250
        let file = json!({"format": 3, "mechanics": {"bodies": {"bed": {"size": [300, 300]}},
                          "joints": {"z": {"moves": "bed", "range": [-2, 250]}}}});
        let bed = crate::hw::netlist::bed_of(&file);
        assert_eq!(bed, Some((300.0, 300.0, Some(250.0))));
        assert_eq!(view_bed_from(bed, &Value::Null), json!([300.0, 300.0, 250.0]));
        // the file wins over the model's figure; without a Z range the model's height stays
        assert_eq!(view_bed_from(bed, &json!([220, 220, 240])), json!([300.0, 300.0, 250.0]));
        assert_eq!(view_bed_from(Some((235.0, 235.0, None)), &json!([220, 220, 240])), json!([235.0, 235.0, 240.0]));
        assert_eq!(view_bed_from(Some((235.0, 235.0, None)), &Value::Null), json!([235.0, 235.0, 250.0]));
        // no file, or none with a bed size: the model's (or null)
        assert_eq!(crate::hw::netlist::bed_of(&json!({"mechanics": {"bodies": {"bed": {}}}})), None);
        assert_eq!(view_bed_from(None, &json!([220, 220, 250])), json!([220, 220, 250]));
        assert_eq!(view_bed_from(None, &Value::Null), Value::Null);
        // the shipped K1C's file: 220 x 220 as its model says
        let k1c = crate::hw::netlist::jsonc::parse(include_str!("../parts/printers/creality/k1c.json")).unwrap().value;
        let (x, y, _) = crate::hw::netlist::bed_of(&k1c["machine"]).unwrap();
        assert_eq!((x, y), (220.0, 220.0));
    }

    #[test]
    fn socket_paths_stay_short() {
        let deep = PathBuf::from("/Users/someone/Library/Application Support/scribbler/machines/my-k1c-cfs-c-firmware/run");
        let mac = Path::new("/var/folders/nw/3bw24bx56lb7ql_6s1j4z2vr0000gn/T");
        // a short place of its own: used
        assert_eq!(run_dir_among(PathBuf::from("/w/machines/k1/run"), mac, "someone", "k1"), PathBuf::from("/w/machines/k1/run"));
        // Linux's temporary directory is short
        assert_eq!(
            run_dir_among(deep.clone(), Path::new("/tmp"), "someone", "my-k1c-cfs-c-firmware"),
            PathBuf::from("/tmp/scribbler-someone/my-k1c-cfs-c-firmware")
        );
        // macOS's is not: a short id still fits there, a longer one goes to /tmp
        assert_eq!(run_dir_among(deep.clone(), mac, "someone", "k1"), mac.join("scribbler-someone/k1"));
        assert_eq!(
            run_dir_among(deep.clone(), mac, "someone", "my-k1c-cfs-c-firmware"),
            PathBuf::from("/tmp/scribbler-someone/my-k1c-cfs-c-firmware")
        );
        // a name of 60 characters: under a short name of its own, the same each time
        let long = "a".repeat(60);
        let d = run_dir_among(deep.clone(), mac, "someone", &long);
        assert!(d.starts_with("/tmp/scribbler-someone") && d.as_os_str().len() + 26 < 100, "{}", d.display());
        assert_eq!(d, run_dir_among(deep, mac, "someone", &long));
    }
}

/// The programs of a model's chips that its firmware does not carry (models.json "chip_program":
/// {"mcu": {"files": patterns, "as": its name in fw/, "at", "what", "where"}} - the Ender-3 V3 SE,
/// whose Nebula Pad firmware has no mainboard program: pellcorp's Kalico, e3v3se.bin). Each from
/// `given` (chips=FOLDER with the file, or chips=FILE) or else the firmware folders, copied into the
/// printer's `fw` under its name there; what was taken is said and returned for the printer's record.
pub fn chip_programs(model: &Value, given: Option<&Path>, fw: &Path, say: &dyn Fn(&str)) -> Result<Value> {
    let mut record = serde_json::Map::new();
    for (chip, p) in model["chip_program"].as_object().into_iter().flatten() {
        let files: Vec<String> = p["files"].as_array().into_iter().flatten().filter_map(|f| f.as_str().map(str::to_string)).collect();
        let name = p["as"].as_str().or_else(|| files.first().map(String::as_str)).unwrap_or("").to_string();
        if name.is_empty() || name.contains(['/', '\\']) {
            bail!("models.json: chip_program.{chip} names no file");
        }
        let found = match given {
            Some(f) if f.is_file() => Some(f.to_path_buf()),
            Some(d) if d.is_dir() => {
                files.iter().filter_map(|pat| pat.rsplit('/').next()).find_map(|pat| crate::cfg::matching(d, pat).pop())
            }
            Some(other) => bail!("chips={}: no such file or folder", other.display()),
            None => firmware::find(&files),
        };
        let Some(found) = found else {
            let whence = match given {
                Some(d) => {
                    format!("{} has no {}", d.display(), files.iter().filter_map(|f| f.rsplit('/').next()).collect::<Vec<_>>().join(" or "))
                }
                None => format!("put {name} into {}", paths::firmware_dirs()[0].display()),
            };
            bail!(
                "the {}'s firmware has no program for its chip \"{chip}\" ({}): {whence}. {}",
                model["name"].as_str().unwrap_or("printer"),
                p["what"].as_str().unwrap_or("its firmware"),
                p["where"].as_str().unwrap_or("")
            );
        };
        std::fs::create_dir_all(fw)?;
        std::fs::copy(&found, fw.join(&name)).with_context(|| format!("copying {}", found.display()))?;
        let sha = firmware::file_sha256(&found)?;
        let bytes = std::fs::metadata(&found)?.len();
        say(&format!(
            "chip {chip}: the firmware carries no program for it - {} from {} ({bytes} bytes, SHA-256 {sha}){}",
            p["what"].as_str().unwrap_or(&name),
            found.display(),
            p["at"]
                .as_str()
                .map(|a| format!(", at {a}, started as the board's boot loader starts it (that loader is not emulated)"))
                .unwrap_or_default()
        ));
        record.insert(chip.clone(), json!({"file": name, "from": found.file_name().unwrap_or_default().to_string_lossy(), "bytes": bytes, "sha256": sha, "at": p["at"]}));
    }
    Ok(Value::Object(record))
}

/// Makes a printer: an image (new from the firmware, or a copy of an existing image), its
/// configuration and chip firmware. Returns its id. `say` gets lines about the progress.
pub fn create(name: &str, model_id: &str, source: Option<&Path>, say: &dyn Fn(&str)) -> Result<String> {
    create_with(name, model_id, source, &Value::Null, say)
}

fn chosen(v: &Value) -> bool {
    matches!(v, Value::Bool(true)) || matches!(v.as_str(), Some("on" | "true" | "yes" | "1")) || v.as_i64() == Some(1)
}

/// The same, with what can only be chosen now (`options`), for development on boards that
/// have it: "shell" (on: a shell on the board's spare UART), "adb" (the adb daemon to put on
/// the printer: "on" - the one that comes with this program, `developer` - or a file of this computer), "without" (start-up links of the firmware to switch
/// off: "S99app,S55klipper"). And for all: "boot" (the boot loader of a new image, one of
/// `firmware::boot_loaders`: "factory", "nocryboot").
pub fn create_with(name: &str, model_id: &str, source: Option<&Path>, options: &Value, say: &dyn Fn(&str)) -> Result<String> {
    let name = name.trim();
    // os=ID: the operating system chosen (`os_choice`); another firmware line's or variant's makes the printer that model
    let os_chosen = match options["os"].as_str().filter(|o| !o.is_empty()) {
        Some(wanted) => {
            let p = crate::os_choice::pick(model_id, wanted)?;
            say(&format!("operating system: {}", p.choice["name"].as_str().unwrap_or(wanted)));
            Some(p)
        }
        None => None,
    };
    let model_id = os_chosen.as_ref().map_or(model_id, |p| p.model.as_str());
    let os_file = os_chosen.as_ref().and_then(|p| p.file.clone());
    let m = model(model_id).ok_or_else(|| anyhow!("unknown model"))?;
    if name.is_empty() {
        bail!("the printer needs a name");
    }
    if m["state"] == "not yet" || !m["pad"].is_string() {
        bail!(
            "the {} cannot be emulated yet: {}",
            m["name"].as_str().unwrap_or("model"),
            m["why"].as_str().unwrap_or("its board is not emulated")
        );
    }
    let board = Board::of_model(&m).ok_or_else(|| anyhow!("the model's board is unknown"))?;
    let allwinner = board.image_kind() == "creality-allwinner";
    // Creality's Ingenic boards: the services go into rootfs_data of the image nocry-core writes (`ingenic`)
    let ingenic = board.image_kind() == "creality-ingenic";
    let nand = board.nand();
    // a maker's whole disk image, used as it is (`sovol`): nothing unpacked, nothing built
    let whole = board.image_kind() == crate::sovol::KIND;
    // Snapmaker's update file, unpacked into an eMMC image, the kernel and the chips' firmware (`snapmaker`)
    let snapmaker = board.image_kind() == crate::snapmaker::KIND;
    // FlashForge's Creator 5: an owner's eMMC (a folder of dumps or an image), the chips' firmware from a folder (`flashforge`)
    let flashforge = board.image_kind() == crate::flashforge::KIND;
    // a maker's whole disk image started by its extlinux.conf, used as it is (`extlinux`: the QIDI Plus 4)
    let extlinux = board.image_kind() == crate::extlinux::KIND;
    // a generic Klipper printer (F5): the user's card image, printer.cfg and chip firmware (`generic`)
    let generic = crate::generic::is_generic(&m);
    // ... or, with no FlashForge firmware at all, from an OpenCreator from Scratch package onto an erased eMMC, its chips
    // erased (`ocfs`): a variant in models.json; the printer made is its base model
    let ocfs = crate::ocfs::is_variant(&m);
    let model_id = if ocfs { m["variant_of"].as_str().unwrap_or(model_id) } else { model_id };
    if let (Some(p), Some(_)) = (&os_chosen, source) {
        // (the Creator 5's own system comes with the owner's eMMC: IMAGE is how it is given)
        if p.choice["where"] != "yours" {
            bail!(
                "os={}: give the operating system or the image (IMAGE), not both; a copy of an image keeps the system that is on it",
                p.choice["id"].as_str().unwrap_or("")
            );
        }
    }
    // the chosen file is what the model is otherwise made from: a generic printer's card image, an OCFS package,
    // a U1's update; for the others the firmware `create` would take (below, where `firmware::for_model` is asked)
    let source = match (&os_file, generic || ocfs || snapmaker) {
        (Some(f), true) => Some(f.as_path()),
        _ => source,
    };
    if ocfs && options["chips"].is_string() {
        bail!("chips=DIR: the chips of a printer made from an OCFS package start erased, and OCFS's first start flashes them; there is no firmware to give");
    }
    if flashforge && !ocfs && source.is_none() {
        bail!("the {} is made from a printer's eMMC: give a folder of its dumps (with {}) or an eMMC image, and chips=DIR with the chips' firmware \
               unless the image has FlashForge's", m["name"].as_str().unwrap_or("model"), crate::flashforge::DUMP_HEAD);
    }
    // a model whose firmware carries no program for a chip (the Ender-3 V3 SE's mainboard): taken from a file (`chip_programs`)
    let programs = m["chip_program"].as_object().is_some_and(|o| !o.is_empty());
    if !flashforge && !programs && options["chips"].is_string() {
        bail!("chips=DIR is for printers made from an eMMC (the Creator 5) and for models whose firmware has no program for their chips (the Ender-3 V3 SE)");
    }
    // an update file given in the image's place (Snapmaker's own of another version, or one built
    // from it by someone else): the printer is made from it as from the model's own firmware
    let (update, source) = match source {
        Some(file) if snapmaker && crate::snapmaker::is_update(file) => (Some(file), None),
        other => (None, other),
    };
    let without: Vec<String> = match &options["without"] {
        Value::String(s) => s.split(',').map(str::trim).filter(|s| !s.is_empty()).map(str::to_string).collect(),
        Value::Array(a) => a.iter().filter_map(|s| s.as_str().map(str::to_string)).collect(),
        _ => Vec::new(),
    };
    let mut dev = allwinner::Options {
        model: m["identity"]["model"].as_str().unwrap_or("").to_string(),
        board: m["identity"]["board"].as_str().unwrap_or("").to_string(),
        shell: chosen(&options["shell"]),
        // (on unless adb=off: a new printer has adb by default, and only its making chooses)
        adb: match crate::developer::adb_option(&options["adb"], &m, &board)? {
            // (a printer from an OCFS package: its usershare has no file system yet, so the daemon goes on before its second start)
            None if options["adb"].is_null() && ocfs => crate::developer::daemon(board.adb_arch().unwrap_or("mips")),
            // (a generic printer is always made from the user's card image: adb goes onto its copy)
            None if options["adb"].is_null() && generic => {
                let d = crate::developer::daemon(board.adb_arch().unwrap_or("aarch64"));
                if d.is_none() {
                    say("adb: not put on this printer: no adb daemon for its processor was found (adb=FILE names one)");
                }
                d
            }
            None if options["adb"].is_null() => crate::developer::adb_default(&m, source.is_some(), say),
            given => given,
        },
        adb_uart: None,
        adb_keep: false,
        adb_uart_node: None,
        without,
    };
    // adb on the board's spare UART besides (`adblink`), with a daemon that serves a serial line
    // (nocry-adbd since 0.2.0); an older one is started for the network alone, as it was
    if let (Some(adbd), Some((board_uart, _))) = (&dev.adb, board.adb_uart()) {
        // a model whose own chips use the board's spare UART takes another (models.json "adb_uart")
        let uart = m["adb_uart"].as_u64().map_or(board_uart, |u| u as u32);
        if uart != board_uart {
            say(&format!("adb: ttyS{board_uart} is one of this printer's chip lines: adb on ttyS{uart}"));
        }
        if let (Some(node), true) = (board.adb_uart_node(), source.is_some()) {
            let _ = node;
            say("adb: a copy of an existing image keeps its kernel and device tree: adb over the network only");
        } else if crate::ingenic::adbd_serves_tty(adbd) {
            dev.adb_uart = Some(uart);
            dev.adb_uart_node = board.adb_uart_node().map(str::to_string);
            // its service holds the line open across the daemon's restarts, where the daemon lets it
            dev.adb_keep = crate::ingenic::adbd_keeps_line(adbd);
            if !dev.adb_keep {
                say("adb: this daemon refuses a serial line its service holds open (nocry-adbd before nocry 9ecca0f): the line closes whenever the daemon is restarted");
            }
        } else if board.adb().is_none() {
            bail!("{}: this adb daemon serves no serial line (--tty), and that is this printer's only way to it; build nocry-adbd 0.2.0 or newer (tools/hi/build-adbd.sh)", adbd.display());
        } else {
            say("adb: this daemon serves no serial line (nocry-adbd before 0.2.0): adb over the network only");
        }
    }
    if dev.shell && dev.adb_uart.is_some() && dev.adb_uart == board.shell().map(|s| s.0) {
        dev.shell = false;
        say("shell: adb has the spare serial port the shell would use: the shell is adb's (scribbler adb ID, the adb tab)");
    }
    for k in options.as_object().into_iter().flatten().map(|(k, _)| k) {
        if !(matches!(k.as_str(), "shell" | "adb" | "without" | "adb_via" | "boot" | "chips" | "os" | crate::first_start::KEY)
            || (flashforge && crate::flashforge::is_setting(k))
            || (generic && crate::generic::is_option(k))
            || ((k == crate::serial_screen::VERSION_KEY || k == crate::serial_screen::MODE_KEY) && board.serial_screen().is_some()))
        {
            bail!("unknown option \"{k}\" (os=ID, shell=on, adb=on|FILE, without=LINK,LINK..., adb_via=overlay|stick, boot=factory|nocryboot, chips=DIR, skip_setup=on; a Creator 5: keep_machine=on, camera_conf=on; a QIDI Plus 4: screen=emulated|simulated|off, screen_version=NUMBER|program|off)");
        }
    }
    // the version number its serial touch screen is told (`serial_screen`): checked now, kept as a setting
    let screen_version = match &options[crate::serial_screen::VERSION_KEY] {
        Value::Null => None,
        v => crate::serial_screen::check_version(Some(&board), v)?,
    };
    // how its serial touch screen runs (`serial_screen`): checked now, kept as a setting
    // (a new printer's panel is simulated unless told otherwise; printers made before keep theirs: no setting is emulated)
    let screen_mode = crate::serial_screen::new_printer_mode(&board, &options[crate::serial_screen::MODE_KEY])?;
    // the first-start pages and calibration skipped (`first_start`): said now, before minutes of making an image
    let skip_setup = !options[crate::first_start::KEY].is_null() && crate::first_start::check(&options[crate::first_start::KEY])?;
    if skip_setup && !crate::first_start::supported(&m) {
        bail!("skip_setup: not worked out for the {} yet", m["name"].as_str().unwrap_or("model"));
    }
    // the boot loader: chosen for a new image of a board that has a choice
    let loaders = firmware::boot_loaders(&m);
    let boot_loader = match options["boot"].as_str().filter(|b| !b.is_empty()) {
        Some(_) if source.is_some() => bail!("a copy of an existing image keeps the boot loader that is in it"),
        Some(_) if loaders.is_empty() => {
            bail!("the {}'s boot loader comes with its firmware; there is none to choose", m["name"].as_str().unwrap_or("model"))
        }
        Some(b) if !loaders.contains(&b) => bail!("unknown boot loader \"{b}\" ({})", loaders.join(" or ")),
        Some(b) => Some(b.to_string()),
        None => loaders.first().map(|b| b.to_string()),
    };
    // NAND printers: how the development services reach them (`nand::ADB_VIA`)
    let adb_via = options["adb_via"].as_str().unwrap_or(crate::nand::ADB_VIA[0]).to_string();
    if !crate::nand::ADB_VIA.contains(&adb_via.as_str()) || (options["adb_via"].is_string() && !nand) {
        bail!("adb_via: {} on a printer that starts from NAND", crate::nand::ADB_VIA.join(" or "));
    }
    if dev.shell || dev.adb.is_some() || !dev.without.is_empty() {
        if m["development"] == "initramfs" && !dev.without.is_empty() {
            // the K1 family's CFS-C line (`ingenic::initramfs_development`)
            bail!(
                "without=: the {}'s start-up scripts are in its read-only squashfs; none can be switched off",
                m["name"].as_str().unwrap_or("model")
            );
        }
        if !(allwinner || nand || whole || ingenic || snapmaker || flashforge || generic || extlinux)
            || (dev.shell && board.shell().is_none())
            || (dev.adb.is_some() && !board.has_adb())
            || ((whole || snapmaker || flashforge || extlinux) && !dev.without.is_empty())
        {
            bail!("the {} has no such development services", m["name"].as_str().unwrap_or("model"));
        }
        if source.is_some() && !nand && !whole && !flashforge && !generic && !extlinux {
            bail!("development services go into a new image only, not into a copy of an existing one");
        }
        if let (Some(adbd), Some(arch)) = (&dev.adb, board.adb_arch()) {
            // (said now, before minutes of making an image it would not run on)
            crate::ingenic::check_adbd(adbd, arch)?;
        }
    }
    std::fs::create_dir_all(paths::machines())?;
    let id = slug(name);
    let dir = paths::machines().join(&id);
    std::fs::create_dir_all(&dir)?;
    let made = (|| -> Result<()> {
        if generic {
            return crate::generic::new_printer(
                crate::generic::NewPrinter { dir: &dir, id: &id, name, model_id },
                &m,
                source,
                options,
                dev.adb.as_deref(),
                say,
            );
        }
        if ocfs {
            // an erased eMMC with the package on it, erased chips, no configuration: the machine is the model's template (`ocfs`)
            let package = match source {
                Some(file) => file.to_path_buf(),
                None => crate::ocfs::package_for(&m, say)?,
            };
            let made = crate::ocfs::new_printer(&m, &package, &dir, say)?;
            let network = m["network"].as_str().unwrap_or("none");
            let mut meta = json!({"name": name, "model": model_id, "created": now(), "firmware": made.firmware, "ocfs": made.record,
                                  "mods": {}, "settings": {"network": network}});
            if network == "ethernet" {
                say("network: a USB Ethernet adapter plugged into the printer's USB port (an accessory; the printer's own network is Wi-Fi, which an erased printer \
                     has no stored network for). `set ID network=wifi` takes the adapter out");
            }
            if dev.adb.is_some() {
                meta["settings"]["adb"] = json!(true);
                say("adb: on from the printer's second start - its first start formats the partition the daemon goes on (nocry-adbd, put there while the printer is off); adb=off: never");
            }
            crate::flashforge::new_record(&mut meta, options)?;
            if let Some(cam) = crate::webcam::builtin(model_id) {
                meta["attachments"] = json!({"cameras": [cam]});
                say("a camera: the printer's own, plugged in at each start (`detach ID cam` takes it out)");
            }
            let mut mach = Machine { id: id.clone(), dir: dir.clone(), meta };
            mach.save()?;
            crate::hw::netlist::adopt::from_template(&mut mach, say)?;
            if let Some(note) = mach.prepare()? {
                say(&note);
            }
            say("ready");
            return Ok(());
        }
        if let (true, Some(src)) = (flashforge, source) {
            // the Creator 5: the owner's eMMC, the chips' firmware, the configuration out of it (`flashforge`)
            let chips = options["chips"].as_str().filter(|c| !c.is_empty()).map(Path::new);
            // (its start-up's MACHINE= line is changed only with keep_machine=on: off unless chosen)
            let keep_machine = !options[crate::flashforge::KEEP_MACHINE].is_null()
                && crate::tweaks::check_setting(crate::flashforge::KEEP_MACHINE, &options[crate::flashforge::KEEP_MACHINE])
                    .map_err(|e| anyhow!(e))?
                    == "on";
            let made = crate::flashforge::new_printer(&m, src, chips, &dir, keep_machine, say)?;
            if let Some(adbd) = &dev.adb {
                crate::flashforge::add_adb(&dir.join("disk.img"), adbd, say)?;
            }
            if m["network"] == "wifi" {
                // its Wi-Fi module joins the open network by itself (adb comes over it; nothing secret written)
                crate::flashforge::join_wifi(&dir.join("disk.img"), say)?;
            }
            let mut meta = json!({"name": name, "model": model_id, "created": now(), "firmware": made,
                                  "mods": {}, "settings": {"network": m["network"].as_str().unwrap_or("none")}});
            if dev.adb.is_some() {
                meta["settings"]["adb"] = json!(true);
            }
            // what may change files on its disk before a start: settings, on only as given now (`flashforge`)
            crate::flashforge::new_record(&mut meta, options)?;
            // its built-in camera, plugged in as the printer has it (`webcam::builtin`; `detach ID cam` takes it out)
            if let Some(cam) = crate::webcam::builtin(model_id) {
                meta["attachments"] = json!({"cameras": [cam]});
                say("a camera: the printer's own, plugged in at each start (`detach ID cam` takes it out)");
            }
            let mach = Machine { id: id.clone(), dir: dir.clone(), meta };
            mach.save()?;
            if let Some(note) = mach.prepare_new()? {
                say(&note);
            }
            say("ready");
            return Ok(());
        }
        let os = match (update, &os_file) {
            (Some(file), _) => file.to_path_buf(),
            (None, Some(file)) => file.clone(),
            (None, None) => firmware::for_model(&m, say)?,
        };
        say(&format!("firmware: {}", os.file_name().unwrap_or_default().to_string_lossy()));
        // the chips' programs taken from files, not from the firmware (`chip_programs`): what and whence, kept in the record
        let mut program_record = Value::Null;
        let image = dir.join("disk.img");
        // the U1: the kernel, its device tree, the chips' firmware and the configuration come out of
        // the update whatever the eMMC is made from
        let snapmaker_made = if snapmaker { Some(crate::snapmaker::new_printer(&os, &dir, say)?) } else { None };
        match source {
            Some(src) => {
                say(&format!("copying {}", src.file_name().unwrap_or_default().to_string_lossy()));
                copy_sparse(src, &image, say)?;
            }
            None if allwinner => {
                allwinner::new_image(&image, &os, &dev, say)?;
            }
            None if nand => {
                crate::nand::new_image(&image, &os, &dev, &board.nand_layout(), say)?;
            }
            None if whole || extlinux => {
                say("copying the image");
                copy_sparse(&os, &image, say)?;
            }
            None if snapmaker => {
                if m["network"] == "wifi" {
                    // where the printer's screen keeps the networks it has joined: joined by itself from the first start
                    crate::snapmaker::join_wifi(&image, &dir, dev.adb.is_some())?;
                    say(&format!(
                        "Wi-Fi: the network \"{}\" stored as the printer's screen stores one it has joined",
                        crate::snapmaker::WIFI_SSID
                    ));
                }
                if let Some(adbd) = &dev.adb {
                    // only a printer made with adb: Snapmaker's debug switch, the daemon and its script in the kept overlay
                    crate::snapmaker::add_adb(&image, &dir, adbd, dev.adb_uart, dev.adb_keep)?;
                    say(&format!(
                        "adb: Snapmaker's debug switch is on (/oem/.debug: what is written to the root file system now stays); \
                                  nocry-adbd on port 5555 of the printer's network{}",
                        allwinner::said_tty(dev.adb_uart)
                    ));
                }
            }
            None => {
                let opt = |flag: &str| -> Option<String> {
                    let args = m["restore"].as_array()?;
                    let at = args.iter().position(|a| a == flag)?;
                    args.get(at + 1)?.as_str().map(str::to_string)
                };
                let boot = firmware::boot_area(&m, boot_loader.as_deref().unwrap_or("factory"), &os, say)?;
                firmware::new_image(&image, &os, boot, opt("--model").as_deref(), opt("--board").as_deref(), say)?;
                if ingenic && (dev.shell || dev.adb.is_some() || !dev.without.is_empty()) {
                    if m["development"] == "initramfs" {
                        // the K1 family's CFS-C line: its system is the kernel's initramfs
                        crate::ingenic::initramfs_development(&image, &dev, &board, say)?;
                    } else {
                        crate::ingenic::development(&image, &dev, &board, say)?;
                    }
                }
            }
        }
        if let Some(card) = board.card() {
            let blank = board.nand_layout().blank_card;
            crate::nand::new_card(&dir.join(card), blank)?;
            say(&format!(
                "an SD card of {} GiB, {}",
                crate::nand::CARD_BYTES >> 30,
                if blank { "blank (the printer partitions and formats it)" } else { "formatted" }
            ));
            if dev.shell || dev.adb.is_some() || !dev.without.is_empty() {
                // the overlay is UBIFS here: the services go into it, or come on a USB stick
                let stick = board.adb_stick().map(|s| dir.join(s));
                crate::nand::development(&image, stick.as_deref(), &adb_via, &dev, say)?;
            }
        }
        if extlinux {
            // the size of the board's eMMC module; adb as a unit of ours on the image's copy (as on the SV08's)
            crate::extlinux::fit_module(&image)?;
            crate::extlinux::boot_files(&image, &dir, &board.kernel_absent())?;
            if let Some(adbd) = &dev.adb {
                crate::sovol::add_adb(&image, &dir, adbd, dev.adb_uart, dev.adb_keep)?;
                say("adb: a unit on the printer runs nocry-adbd on port 5555 of its network");
            }
        } else if whole {
            // the size of the board's eMMC module; the screen that is connected; the stick with its network
            crate::sovol::fit_module(&image, crate::sovol::MODULE_BYTES)?;
            crate::sovol::set_screen(&image, crate::sovol::SCREENS[0])?;
            let one_port = dev.adb_uart.is_some() && dev.adb_uart == board.shell().map(|s| s.0);
            if dev.shell && one_port {
                say("shell: this board has one spare serial port, and adb has it: the shell is adb's (scribbler adb ID, the adb tab)");
            } else if dev.shell {
                crate::sovol::add_shell(&image, &dir)?;
                say("a development shell on the board's spare serial port");
            }
            if let Some(adbd) = &dev.adb {
                crate::sovol::add_adb(&image, &dir, adbd, dev.adb_uart, dev.adb_keep)?;
                say(&format!(
                    "adb: a unit on the printer runs nocry-adbd on port 5555 of its network{}",
                    allwinner::said_tty(dev.adb_uart)
                ));
            }
            if let Some(stick) = board.network_stick("wifi") {
                crate::sovol::wifi_stick(&dir.join(stick))?;
            }
        } else if snapmaker {
            // (cfg and fw are there: `snapmaker::new_printer`)
        } else {
            let root = firmware::unpacked(&os, say)?;
            // where the firmware keeps them, where it is not usr/share/klipper (the K1 family's CFS-C line: under apps/)
            let cfg = root.join(m["config_dir"].as_str().unwrap_or("usr/share/klipper/config")).join(m["config"].as_str().unwrap_or(""));
            let fw = root.join(m["fw_dir"].as_str().unwrap_or("usr/share/klipper/fw")).join(m["fwdir"].as_str().unwrap_or(""));
            if programs && m["fwdir"].is_null() {
                // the chips' programs are not in the firmware: from files of this computer
                if !cfg.is_dir() {
                    bail!("this firmware has no configuration \"{}\"", m["config"].as_str().unwrap_or(""));
                }
                copy_dir(&cfg, &dir.join("cfg"))?;
                program_record =
                    chip_programs(&m, options["chips"].as_str().filter(|c| !c.is_empty()).map(Path::new), &dir.join("fw"), say)?;
            } else {
                if !cfg.is_dir() || !fw.is_dir() {
                    bail!(
                        "this firmware has no configuration \"{}\" or chip firmware \"{}\"",
                        m["config"].as_str().unwrap_or(""),
                        m["fwdir"].as_str().unwrap_or("")
                    );
                }
                copy_dir(&cfg, &dir.join("cfg"))?;
                copy_dir(&fw, &dir.join("fw"))?;
                // files of the firmware's other chip folders the model takes as well (models.json "fw_also": the
                // Ender-5 Max's leveling board, which its own folder has nothing for, speaks by the K1 bed board's dictionary)
                for also in firmware::strings(&m["fw_also"]) {
                    let from = root.join(m["fw_dir"].as_str().unwrap_or("usr/share/klipper/fw")).join(&also);
                    let to = dir.join("fw").join(Path::new(&also).file_name().unwrap_or_default());
                    std::fs::copy(&from, &to).with_context(|| format!("this firmware has no {also}"))?;
                }
            }
            for units in nano::PACKAGE_DIRS.iter().map(|d| root.join("usr/share/klipper/fw").join(d)).filter(|d| d.is_dir()) {
                if nano::supported(&m) {
                    // the feed unit's own programs, for feed_unit_emulation=firmware
                    copy_dir(&units, &dir.join(nano::UNIT_PROGRAMS))?;
                }
            }
        }
        if let Some(bios) = board.bios() {
            // what the emulator loads in boot0's place: the update's boot package
            std::fs::write(dir.join(bios), allwinner::member(&os, bios)?)?;
        }
        let mut meta = json!({"name": name, "model": model_id, "created": now(), "firmware": os.file_name().unwrap_or_default().to_string_lossy(),
                              "mods": {}, "settings": {"network": m["network"].as_str().unwrap_or("none")}});
        if whole {
            meta["settings"]["screen"] = json!(crate::sovol::SCREENS[0]);
        }
        if let Some(v) = &screen_version {
            meta["settings"][crate::serial_screen::VERSION_KEY] = v.clone();
        }
        if let Some(v) = &screen_mode {
            meta["settings"][crate::serial_screen::MODE_KEY] = v.clone();
        }
        // a chip with no program of its own to run (models.json "simulated_only"): simulated from the start
        for name in cfg::Hints::of_model(&m).simulated_only {
            meta["settings"][format!("chip.{}", crate::simchips::short_name(&name))] = json!(crate::simchips::SIMULATED);
        }
        if !program_record.is_null() {
            meta["chip_programs"] = program_record;
        }
        if let Some(made) = &snapmaker_made {
            meta["firmware_version"] = json!(made.version);
            meta["chip_firmware_version"] = json!(made.chip_version);
            if !made.origin.makers() {
                // (a file that is not the maker's own build: what it says it is, for status and the window)
                meta["firmware_says"] = json!(made.origin.says);
            }
        }
        if let (Some(b), None) = (&boot_loader, source) {
            // (what the image was made with: nothing reads it back from the image)
            meta["boot_loader"] = json!(b);
        }
        if dev.shell && !(dev.adb_uart.is_some() && dev.adb_uart == board.shell().map(|s| s.0)) {
            meta["settings"]["shell"] = json!(true);
        }
        if dev.adb.is_some() {
            meta["settings"]["adb"] = json!(true);
        }
        if let Some(uart) = dev.adb_uart {
            // (the UART its daemon was told to serve: what the runner gives the adb line)
            meta["settings"]["adb_uart"] = json!(uart);
        }
        if nand && (dev.adb.is_some() || !dev.without.is_empty()) {
            meta["settings"]["adb_via"] = json!(adb_via);
        }
        if !dev.without.is_empty() {
            meta["settings"]["without"] = json!(dev.without.join(","));
        }
        let mut mach = Machine { id: id.clone(), dir: dir.clone(), meta };
        mach.save()?;
        let note = if m["hardware"] == "template" {
            // a model whose machine is its template alone (the QIDI Plus 4): the printer's own hardware file at once
            crate::hw::netlist::adopt::from_template_as(&mut mach, false, say)?;
            mach.prepare()?
        } else {
            mach.prepare_new()?
        };
        if let Some(note) = note {
            say(&note);
        }
        if skip_setup {
            mach.set_settings(&json!({crate::first_start::KEY: "on"}))?;
            say("skip_setup (a tweak, less faithful than the printer): its first start is written as done");
            for l in mach.meta["first_start"]["written"].as_array().into_iter().flatten().filter_map(Value::as_str) {
                say(&format!("  {l}"));
            }
        }
        say("ready");
        Ok(())
    })();
    if let Err(e) = made {
        let _ = std::fs::remove_dir_all(&dir);
        return Err(e);
    }
    if let Some(p) = &os_chosen {
        // (what it was made with, as chosen: id, name)
        let mut mach = Machine::open(&id)?;
        mach.meta["os"] = json!({"id": p.choice["id"], "name": p.choice["name"]});
        mach.save()?;
    }
    Ok(id)
}

/// Before the board's emulator starts (the printer's run, runner.rs): a printer that updated
/// itself starts from the slot its boot control record names (`snapmaker::switch_slot`), with
/// its record saying what the firmware is now. Our adb (on a printer made with it) and the
/// Wi-Fi network are put back as `install_update` puts them. True when it switched; a printer
/// whose record names no slot, or the slot it has, is left exactly as it is.
pub fn follow_slot(m: &mut Machine, say: &dyn Fn(&str)) -> Result<bool> {
    let Ok(board) = m.board() else { return Ok(false) };
    if board.image_kind() != crate::snapmaker::KIND {
        return Ok(false);
    }
    let Some(slot) = crate::snapmaker::ab_slot(&m.image()) else { return Ok(false) };
    if slot == crate::snapmaker::current_slot(&m.dir) {
        return Ok(false);
    }
    let s = crate::snapmaker::switch_slot(&m.dir, slot, say)?;
    if m.meta["settings"]["adb"] == true {
        if let Some(adb) = &s.adb {
            crate::snapmaker::put_adb_back(&m.dir, adb)?;
            say("adb: the debug switch, the daemon and its script put back (the update had removed them)");
        }
        if m.meta["settings"]["network"] == "wifi" {
            crate::snapmaker::join_wifi(&m.image(), &m.dir, true)?;
        }
    }
    m.meta["firmware_version"] = json!(s.version.split('_').next().unwrap_or(&s.version));
    m.meta["boot_slot"] = json!(slot.to_string());
    if s.origin.makers() {
        if let Some(o) = m.meta.as_object_mut() {
            o.remove("firmware_says");
        }
    } else {
        m.meta["firmware_says"] = json!(s.origin.says);
    }
    m.save()?;
    Ok(true)
}

/// Installs a firmware update file on a printer that exists and is switched off, keeping the
/// printer's own data (its settings, calibrations, files), as an update on the printer does:
/// for printers made from an update file (the Snapmaker U1: `snapmaker::install_update`) - an
/// update of another version, or one built from the maker's by someone else.
pub fn install_update(m: &mut Machine, update: &Path, say: &dyn Fn(&str)) -> Result<()> {
    let model = model(m.meta["model"].as_str().unwrap_or("")).ok_or_else(|| anyhow!("unknown model"))?;
    let board = Board::of_model(&model).ok_or_else(|| anyhow!("the model's board is unknown"))?;
    if board.image_kind() != crate::snapmaker::KIND {
        bail!(
            "the {} is not made from an update file that could be installed this way; it updates itself as the real printer does",
            model["name"].as_str().unwrap_or("printer")
        );
    }
    if !crate::snapmaker::is_update(update) {
        bail!("{} is not a Snapmaker update file", update.display());
    }
    if m.running() {
        bail!("Switch the printer off first (scribbler stop {}).", m.id);
    }
    if !crate::runner::wait_gone(&m.dir, std::time::Duration::from_secs(10)) {
        bail!("The printer's run has not ended yet; try again in a moment.");
    }
    say(&format!("firmware: {}", update.file_name().unwrap_or_default().to_string_lossy()));
    // the chips' histories keep the programs of the package files about to be replaced (flashhist.rs; the history folder stays below)
    crate::flashhist::keep_factory(&m.dir);
    let made = crate::snapmaker::install_update(update, &m.dir, say)?;
    // the chips run the update's files now, not what their loader took before (as the printer re-flashes them at its next start)
    if let Ok(d) = std::fs::read_dir(m.dir.join(crate::runner::CHIP_FLASH)) {
        for e in d.flatten() {
            let _ = std::fs::remove_file(e.path());
        }
    }
    let adb = m.meta["settings"]["adb"] == true;
    if adb && m.meta["settings"]["network"] == "wifi" {
        // (with the debug switch the screen keeps its networks in the overlay, which is new)
        crate::snapmaker::join_wifi(&m.image(), &m.dir, true)?;
        say(&format!("Wi-Fi: the network \"{}\" stored again", crate::snapmaker::WIFI_SSID));
    }
    m.meta["firmware"] = json!(update.file_name().unwrap_or_default().to_string_lossy());
    m.meta["firmware_version"] = json!(made.version);
    m.meta["chip_firmware_version"] = json!(made.chip_version);
    // (what a file that is not the maker's own build says it is; gone with the maker's own)
    if made.origin.makers() {
        if let Some(o) = m.meta.as_object_mut() {
            o.remove("firmware_says");
        }
    } else {
        m.meta["firmware_says"] = json!(made.origin.says);
    }
    m.save()?;
    // (a printer still without its hardware file is described at its next start, which gives it one)
    if crate::hw::netlist::adopted(&m.dir) || m.model()["controllers"] == "absent" {
        m.prepare()?;
    }
    say("installed");
    Ok(())
}

/// What a firmware update file given for a model is, before anything is done with it - for a
/// dialog that takes such a file (`create ... FILE`, `install-update`): {"update": whether the
/// model is made from update files and this is one, "maker", "says" (what the firmware calls
/// itself), "base", "variant", "maker_built", "signs" (what in it is not as the maker's builds
/// have it), "warning": the line `create` and `install-update` say for a file that is not the
/// maker's own build (absent for the maker's)}. Recognition by what the file says, not a proof:
/// `snapmaker::Origin`.
pub fn update_file_info(model_id: &str, file: &Path) -> Result<Value> {
    let model = model(model_id).ok_or_else(|| anyhow!("unknown model {model_id}"))?;
    let board = Board::of_model(&model).ok_or_else(|| anyhow!("the model's board is unknown"))?;
    if board.image_kind() != crate::snapmaker::KIND || !crate::snapmaker::is_update(file) {
        return Ok(json!({"update": false}));
    }
    let o = crate::snapmaker::origin(file)?;
    let mut v = json!({"update": true, "maker": crate::snapmaker::MAKER, "says": o.says, "base": o.base, "variant": o.profile,
                       "maker_built": o.makers(), "signs": o.signs});
    if let Some(w) = o.warning() {
        v["warning"] = json!(w);
    }
    Ok(v)
}

/// Whole eMMC images in the work directory's "images", to make printers from.
pub fn images() -> Vec<PathBuf> {
    cfg::matching(&paths::images(), "*.img")
}

#[cfg(test)]
mod update_file_tests {
    use super::*;

    #[test]
    fn a_file_that_is_no_update() {
        let f = std::env::temp_dir().join(format!("scribbler-no-update-{}", std::process::id()));
        std::fs::write(&f, b"not an update at all").unwrap();
        // a model that is made from update files, a file that is none; a model that is not
        assert_eq!(update_file_info("snapmaker-u1", &f).unwrap(), json!({"update": false}));
        assert_eq!(update_file_info("k1c", &f).unwrap(), json!({"update": false}));
        assert!(update_file_info("no-such-model", &f).is_err());
        let _ = std::fs::remove_file(f);
    }
}

#[cfg(test)]
mod heat_tests {
    use super::*;

    #[test]
    fn the_test_setting_for_the_nations_boot_stage() {
        assert_eq!(check_stage_timeout(&json!("10")).unwrap(), json!(10));
        assert_eq!(check_stage_timeout(&json!(0)).unwrap(), json!(0));
        let why = check_stage_timeout(&json!("soon")).unwrap_err().to_string();
        assert!(why.contains("for tests only") && why.contains("not known to do this"), "{why}");
        assert!(check_stage_timeout(&json!(4000)).is_err());
    }

    #[test]
    fn fast_heat_settings() {
        assert_eq!(check_heat_setting("fast_heat", &json!("on")).unwrap(), json!("on"));
        assert_eq!(check_heat_setting("fast_heat", &json!(1)).unwrap(), json!("off"));
        assert_eq!(check_heat_setting("fast_heat", &json!(30)).unwrap(), json!(30.0));
        assert!(check_heat_setting("fast_heat", &json!("fast")).is_err() && check_heat_setting("fast_heat", &json!(500)).is_err());
        assert!(check_heat_setting("heat_scale", &json!(0.5)).is_err() && check_heat_setting("heat_scale", &json!(11)).is_err());
        assert_eq!(heat_description(&json!({})), None);
        assert_eq!(heat_description(&json!({"fast_heat": "off", "heat_scale": 1})), None);
        assert_eq!(heat_description(&json!({"fast_heat": "on"})), Some(json!({"fast": FAST_HEAT, "scale": 1.0})));
        assert_eq!(heat_description(&json!({"heat_scale": 10})), Some(json!({"fast": 1.0, "scale": 10.0})));
    }
}

#[cfg(test)]
mod own_kernel_tests {
    use super::*;

    fn uimage(compression: u8, data: usize, stated: u32) -> Vec<u8> {
        let mut b = vec![0u8; 64 + data];
        b[..4].copy_from_slice(&[0x27, 0x05, 0x19, 0x56]);
        b[12..16].copy_from_slice(&stated.to_be_bytes());
        b[31] = compression;
        b
    }

    #[test]
    fn a_kernel_of_ones_own_is_a_whole_uimage_that_unpacks_itself() {
        assert!(check_own_kernel(&uimage(0, 4096, 4096)).is_ok());
        assert!(check_own_kernel(&uimage(0, 4096, 100)).is_ok(), "what follows the image is ignored");
        assert!(check_own_kernel(&uimage(1, 4096, 4096)).unwrap_err().contains("unpack"));
        assert!(check_own_kernel(&uimage(0, 4096, 4097)).unwrap_err().contains("cut short"));
        assert!(check_own_kernel(&[0u8; 4096]).unwrap_err().contains("not a uImage"));
        assert!(check_own_kernel(&[0x27, 0x05, 0x19, 0x56]).is_err());
    }

    #[test]
    fn more_ports_are_a_short_list_of_ports_not_forwarded_already() {
        assert_eq!(check_ports(&json!("5560, 8000")).unwrap(), vec![5560, 8000]);
        assert_eq!(check_ports(&json!(5560)).unwrap(), vec![5560]);
        assert_eq!(check_ports(&json!([5560, "8000", 5560])).unwrap(), vec![5560, 8000]);
        assert!(check_ports(&json!("off")).unwrap().is_empty());
        assert!(check_ports(&json!("80")).unwrap_err().contains("already"), "port 80 is one of the usual ones");
        assert!(check_ports(&json!("0")).is_err());
        assert!(check_ports(&json!("70000")).is_err());
        assert!(check_ports(&json!("ssh")).is_err());
        assert!(check_ports(&json!("1,2,3,4,5,6,7,8,9")).unwrap_err().contains("eight"));
    }
}
