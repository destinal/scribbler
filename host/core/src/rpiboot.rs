//! A Raspberry Pi's SD card, started as its VideoCore firmware would start it (boards.json image kind
//! "rpi-card": the Raspberry Pi 3 Model B and the Zero 2 W, qemu/hw/arm/raspi3b_scribbler.c).
//!
//! The firmware (bootcode.bin, start.elf) is not run: QEMU has no VideoCore. What it does before Linux
//! starts is done here and in the machine, at every start, from the card as the printer left it - so a
//! system that changed its config.txt or cmdline.txt (Raspberry Pi OS's first start gives the card a
//! new disk ID and rewrites cmdline.txt; an `apt` upgrade brings a new kernel) starts as it would on
//! the board:
//!
//! - config.txt is read with its sections ([all], [pi3] and the other board filters: those of the board
//!   apply - a Pi 3 Model B's, or a Zero 2 W's ([pi0], [pi0w], [pi02]) - the others do not; `include` files): kernel, arm_64bit, initramfs / auto_initramfs,
//!   device_tree, os_prefix, overlay_prefix, cmdline, dtoverlay (with its parameters, and the dtparam
//!   lines that follow it - a parameter the overlay has not is the base tree's: the machine does that),
//!   dtparam, gpu_mem / gpu_mem_1024, enable_uart;
//! - the kernel, its RAM disk, the board's device tree and the overlays named are copied out of the
//!   card's boot partition into the printer's folder (`boot/`), with the plan the machine follows for
//!   the device tree (`boot/firmware.txt`: overlays and parameters merged with libfdt, the serial
//!   number, the Ethernet chip's MAC address, the revision, the RAM the VideoCore keeps);
//! - the kernel's command line: the firmware's own beginning (coherent_pool, 8250.nr_uarts,
//!   smsc95xx.macaddr, vc_mem...) and cmdline.txt (`boot/append.txt`); console=serial0 is named by the
//!   machine, which knows where the alias leads after the overlays.
//!
//! The board's serial number is the printer's own (from its id: the same at every start, another for
//! a copy), its MAC address B8:27:EB and the serial's low 24 bits, as the Raspberry Pi Foundation's.
//! Not done: 32-bit systems (arm_64bit=0), overlay_map.dtb's renames, [gpioN=..] / [EDID=..] / [0x..]
//! filters (taken as not matching), the HAT EEPROM, camera and display probing.

use anyhow::{anyhow, bail, Context, Result};
use std::path::Path;

/// The image kind of boards.json.
pub const KIND: &str = "rpi-card";

/// The files in the printer's directory (boards.json "kernel" and "options" name them).
pub const KERNEL: &str = "boot/kernel.img";
pub const INITRD: &str = "boot/initrd.img";
pub const DTB: &str = "boot/board.dtb";
pub const PLAN: &str = "boot/firmware.txt";
pub const APPEND: &str = "boot/append.txt";

/// A Raspberry Pi, as the firmware knows it.
pub struct Pi {
    /// the board's machine (boards.json "machine")
    pub machine: &'static str,
    /// config.txt's board filters that are this board's
    pub filters: &'static [&'static str],
    pub device_tree: &'static str,
    pub revision: u32,
    pub model: &'static str,
    pub ram_mib: u32,
    pub gpu_mem_default: u32,
    /// the board has the LAN9514 (its MAC address goes on the kernel's command line)
    pub ethernet: bool,
}

pub const PI3B: Pi = Pi {
    machine: "raspi3b-scribbler",
    filters: &["all", "pi3", "board-type=0x8", "board-type=8"],
    device_tree: "bcm2710-rpi-3-b.dtb",
    revision: 0xa02082,
    model: "Raspberry Pi 3 Model B Rev 1.2",
    ram_mib: 1024,
    gpu_mem_default: 64,
    ethernet: true,
};

/// The Raspberry Pi Zero 2 W: config.txt's [pi0], [pi0w] and [pi02] sections are its (Raspberry Pi's
/// documentation, "Model filters"; not [pi3]); its board type 0x12 (18).
pub const PI02W: Pi = Pi {
    machine: "raspi02w-scribbler",
    filters: &["all", "pi0", "pi0w", "pi02", "board-type=0x12", "board-type=18"],
    device_tree: "bcm2710-rpi-zero-2-w.dtb",
    revision: 0x902120,
    model: "Raspberry Pi Zero 2 W Rev 1.0",
    ram_mib: 512,
    gpu_mem_default: 64,
    ethernet: false,
};

/// The Pi a board's machine is (the Pi 3 Model B if it is none of these).
pub fn pi_of(machine: &str) -> &'static Pi {
    [&PI02W].into_iter().find(|p| p.machine == machine).unwrap_or(&PI3B)
}

/// An overlay as config.txt asks for it: its name and its parameters (name, value) in order.
#[derive(Debug, PartialEq, Clone)]
pub struct Overlay {
    pub name: String,
    pub params: Vec<(String, String)>,
}

/// What config.txt says, for this board.
#[derive(Debug, PartialEq, Default)]
pub struct Config {
    pub kernel: Option<String>,
    pub arm_64bit: Option<bool>,
    /// (file, given by `initramfs`)
    pub initramfs: Option<String>,
    pub auto_initramfs: bool,
    pub device_tree: Option<String>,
    pub os_prefix: String,
    pub overlay_prefix: Option<String>,
    pub cmdline: Option<String>,
    pub overlays: Vec<Overlay>,
    /// the base tree's parameters (dtparam= before any dtoverlay=, or after an empty dtoverlay=)
    pub params: Vec<(String, String)>,
    pub gpu_mem: Option<u32>,
    pub gpu_mem_1024: Option<u32>,
    pub enable_uart: Option<bool>,
}

fn yes(v: &str) -> bool {
    matches!(v.trim().to_ascii_lowercase().as_str(), "1" | "on" | "true" | "yes" | "y")
}

/// "a=b,c,d=e" as dtoverlay/dtparam give them: (name, value), a name alone having the value "".
fn params_of(text: &str) -> Vec<(String, String)> {
    text.split(',')
        .map(str::trim)
        .filter(|p| !p.is_empty())
        .map(|p| match p.split_once('=') {
            Some((n, v)) => (n.trim().to_string(), v.trim().to_string()),
            None => (p.to_string(), String::new()),
        })
        .collect()
}

/// Whether a section's filter is this board's: "[all]" and the board's own; any other is not.
fn matches(pi: &Pi, filter: &str) -> bool {
    pi.filters.iter().any(|f| f.eq_ignore_ascii_case(filter.trim()))
}

/// Reads config.txt for `pi`; `include` reads another file of the boot partition (`include NAME`).
pub fn parse(pi: &Pi, text: &str, include: &mut dyn FnMut(&str) -> Option<String>) -> Config {
    let mut c = Config::default();
    let mut active = true;
    // dtparam lines after a dtoverlay go to that overlay
    let mut in_overlay = false;
    parse_into(pi, text, include, &mut c, &mut active, &mut in_overlay, 0);
    c
}

fn parse_into(
    pi: &Pi,
    text: &str,
    include: &mut dyn FnMut(&str) -> Option<String>,
    c: &mut Config,
    active: &mut bool,
    in_overlay: &mut bool,
    depth: usize,
) {
    for raw in text.lines() {
        let line = raw.split('#').next().unwrap_or("").trim();
        if line.is_empty() {
            continue;
        }
        if let Some(f) = line.strip_prefix('[').and_then(|l| l.strip_suffix(']')) {
            *active = f.eq_ignore_ascii_case("all") || matches(pi, f);
            continue;
        }
        if !*active {
            continue;
        }
        if let Some(name) = line.strip_prefix("include ").map(str::trim) {
            if depth < 4 {
                if let Some(t) = include(name) {
                    parse_into(pi, &t, include, c, active, in_overlay, depth + 1);
                }
            }
            continue;
        }
        // "initramfs FILE [followkernel|ADDRESS]" is written with a space, not "="
        if let Some(rest) = line.strip_prefix("initramfs ") {
            c.initramfs = rest.split_whitespace().next().map(str::to_string);
            continue;
        }
        let Some((key, value)) = line.split_once('=') else { continue };
        let (key, value) = (key.trim().to_ascii_lowercase(), value.trim());
        match key.as_str() {
            "kernel" => c.kernel = Some(value.to_string()),
            "arm_64bit" => c.arm_64bit = Some(yes(value)),
            "auto_initramfs" => c.auto_initramfs = yes(value),
            "device_tree" => c.device_tree = Some(value.to_string()),
            "os_prefix" => c.os_prefix = value.to_string(),
            "overlay_prefix" => c.overlay_prefix = Some(value.to_string()),
            "cmdline" => c.cmdline = Some(value.to_string()),
            "gpu_mem" => c.gpu_mem = value.parse().ok(),
            "gpu_mem_1024" => c.gpu_mem_1024 = value.parse().ok(),
            "enable_uart" => c.enable_uart = Some(yes(value)),
            "dtoverlay" => {
                let mut parts = params_of(value);
                if parts.is_empty() {
                    // "dtoverlay=" alone: the dtparam lines after it are the base tree's again
                    *in_overlay = false;
                    continue;
                }
                let (name, _) = parts.remove(0);
                c.overlays.push(Overlay { name, params: parts });
                *in_overlay = true;
            }
            "dtparam" => {
                let ps = params_of(value);
                match c.overlays.last_mut().filter(|_| *in_overlay) {
                    Some(o) => o.params.extend(ps),
                    None => c.params.extend(ps),
                }
            }
            _ => {}
        }
    }
}

impl Config {
    /// The kernel the firmware loads (os_prefix in front): kernel=, else kernel8.img for a 64-bit start.
    pub fn kernel_file(&self) -> Result<String> {
        let k = match (&self.kernel, self.arm_64bit) {
            (Some(k), _) => k.clone(),
            (None, Some(true)) => "kernel8.img".to_string(),
            (None, _) => bail!("config.txt starts a 32-bit system (no arm_64bit=1): only 64-bit systems are supported on the Pi 3 for now"),
        };
        Ok(format!("{}{k}", self.os_prefix))
    }

    /// The RAM disk: initramfs's file, else auto_initramfs's ("kernel8.img" -> "initramfs8"), if it is on the card.
    pub fn initramfs_file(&self) -> Option<String> {
        if let Some(f) = &self.initramfs {
            return Some(format!("{}{f}", self.os_prefix));
        }
        if !self.auto_initramfs {
            return None;
        }
        let k = self.kernel_file().ok()?;
        let name = k.rsplit('/').next().unwrap_or(&k);
        let stem = name.strip_prefix("kernel")?.strip_suffix(".img")?;
        let dir = &k[..k.len() - name.len()];
        Some(format!("{dir}initramfs{stem}"))
    }

    pub fn device_tree_file(&self, pi: &Pi) -> String {
        format!("{}{}", self.os_prefix, self.device_tree.as_deref().unwrap_or(pi.device_tree))
    }

    pub fn overlay_file(&self, name: &str) -> String {
        format!("{}{}{name}.dtbo", self.os_prefix, self.overlay_prefix.as_deref().unwrap_or("overlays/"))
    }

    pub fn cmdline_file(&self) -> String {
        format!("{}{}", self.os_prefix, self.cmdline.as_deref().unwrap_or("cmdline.txt"))
    }

    /// The MiB the VideoCore keeps (gpu_mem_1024 on a 1 GB board, else gpu_mem, else the default).
    pub fn gpu_mem(&self, pi: &Pi) -> u32 {
        let v = if pi.ram_mib == 1024 { self.gpu_mem_1024.or(self.gpu_mem) } else { self.gpu_mem };
        v.unwrap_or(pi.gpu_mem_default).clamp(16, pi.ram_mib - 80)
    }
}

/// The board's serial number for a printer (from its id: FNV-1a, 32 bits, as a Pi 3's serial has).
pub fn serial_of(id: &str) -> u64 {
    let mut h: u32 = 0x811c_9dc5;
    for b in id.bytes() {
        h ^= b as u32;
        h = h.wrapping_mul(0x0100_0193);
    }
    h as u64
}

/// The Ethernet chip's address: the Raspberry Pi Foundation's B8:27:EB and the serial's low 24 bits.
pub fn mac_of(serial: u64) -> [u8; 6] {
    [0xb8, 0x27, 0xeb, (serial >> 16) as u8, (serial >> 8) as u8, serial as u8]
}

fn mac_text(mac: &[u8; 6], upper: bool) -> String {
    let t: Vec<String> = mac.iter().map(|b| if upper { format!("{b:02X}") } else { format!("{b:02x}") }).collect();
    t.join(":")
}

/// The firmware's own beginning of the kernel's command line (with the KMS display driver; the Ethernet
/// chip's address where the board has one).
pub fn cmdline_prefix(pi: &Pi, c: &Config, mac: &[u8; 6]) -> String {
    let arm_end = (pi.ram_mib - c.gpu_mem(pi)) as u64 * 1024 * 1024;
    let eth = if pi.ethernet { format!("smsc95xx.macaddr={} ", mac_text(mac, true)) } else { String::new() };
    format!(
        "coherent_pool=1M 8250.nr_uarts={} snd_bcm2835.enable_headphones=0 snd_bcm2835.enable_hdmi=1 snd_bcm2835.enable_compat_alsa=0 \
         bcm2708_fb.fbwidth=0 bcm2708_fb.fbheight=0 bcm2708_fb.fbswap=1 {eth}vc_mem.mem_base={arm_end:#x} vc_mem.mem_size={:#x} ",
        u8::from(c.enable_uart == Some(true)),
        (pi.ram_mib as u64) * 1024 * 1024
    )
}

/// The plan the machine follows (`boot-plan=FILE`, raspi3b_scribbler.c): `overlays` are the files as
/// copied (relative to the plan's folder), with their parameters; the base tree is "board.dtb" beside it.
pub fn plan_text(pi: &Pi, c: &Config, overlays: &[(String, Vec<(String, String)>)], serial: u64, missing: &[String]) -> String {
    let mut out =
        String::from("# written by scribbler at each start from the card's config.txt (host/core/src/rpiboot.rs)\nbase board.dtb\n");
    for (n, v) in &c.params {
        out += &format!("param {n}={v}\n");
    }
    for (file, params) in overlays {
        out += &format!("overlay {file}\n");
        for (n, v) in params {
            out += &format!("oparam {n}={v}\n");
        }
    }
    for m in missing {
        out += &format!("# overlay {m}: not on the card, left out (as the firmware does)\n");
    }
    out += &format!(
        "serial {serial:#018x}\nmac {}\nrevision {:#x}\nmodel {}\ngpu_mem {}\n",
        mac_text(&mac_of(serial), false),
        pi.revision,
        pi.model,
        c.gpu_mem(pi)
    );
    out
}

/// Whether a file is a Raspberry Pi card's image: an MBR disk whose FAT boot partition has the
/// firmware's files (bootcode.bin, start.elf) and config.txt.
pub fn is_image(image: &Path) -> bool {
    let Ok(mut boot) = crate::extlinux::Boot::open(image) else { return false };
    ["bootcode.bin", "start.elf", "config.txt"].iter().all(|f| boot.read_file(f).is_ok())
}

/// The firmware's part, before a start: kernel, RAM disk, device tree and overlays out of the card into
/// `dir`/boot, with the plan and the command line. `id`: the printer's (its serial number); `pi`: the board.
pub fn boot_files(image: &Path, dir: &Path, id: &str, pi: &Pi) -> Result<()> {
    let mut boot = crate::extlinux::Boot::open(image).with_context(|| format!("{}: the card's boot partition", image.display()))?;
    let text = boot.read_file("config.txt").map_err(|_| anyhow!("the card has no config.txt on its boot partition"))?;
    let c = {
        let mut include = |name: &str| boot.read_file(name).ok().map(|b| String::from_utf8_lossy(&b).into_owned());
        parse(pi, &String::from_utf8_lossy(&text), &mut include)
    };
    let out = dir.join("boot");
    std::fs::create_dir_all(out.join("overlays"))?;
    let w = crate::extlinux::write_if_changed;
    let kernel = c.kernel_file()?;
    w(&dir.join(KERNEL), &boot.read_file(&kernel).map_err(|_| anyhow!("the card has no {kernel} (config.txt's kernel)"))?)?;
    match c.initramfs_file().and_then(|f| boot.read_file(&f).ok()) {
        Some(data) => w(&dir.join(INITRD), &data)?,
        None => {
            let _ = std::fs::remove_file(dir.join(INITRD));
        }
    }
    let dtb = c.device_tree_file(pi);
    w(&dir.join(DTB), &boot.read_file(&dtb).map_err(|_| anyhow!("the card has no {dtb} (the board's device tree)"))?)?;
    let mut overlays = Vec::new();
    let mut missing = Vec::new();
    for (i, o) in c.overlays.iter().enumerate() {
        let Ok(data) = boot.read_file(&c.overlay_file(&o.name)) else {
            missing.push(o.name.clone());
            continue;
        };
        let file = format!("overlays/{i:02}-{}.dtbo", o.name.replace(['/', '\\'], "_"));
        w(&out.join(&file), &data)?;
        overlays.push((file, o.params.clone()));
    }
    let serial = serial_of(id);
    w(&dir.join(PLAN), plan_text(pi, &c, &overlays, serial, &missing).as_bytes())?;
    let cmdline = boot.read_file(&c.cmdline_file()).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
    let first = cmdline.lines().next().unwrap_or("").trim().to_string();
    w(&dir.join(APPEND), format!("{}{first}", cmdline_prefix(pi, &c, &mac_of(serial))).as_bytes())
}

/// The Wi-Fi networks a printer can be set up to join: scribbler's own (the emulators' access points).
pub const WIFI_NETWORKS: [(&str, Option<&str>); 2] = [("scribbler", Some("scribbler")), ("scribbler-open", None)];

/// The file of the card's boot partition cloud-init takes its network from at the first start.
pub const NETWORK_CONFIG: &str = "network-config";

/// cloud-init's network-config for a Wi-Fi network, as Raspberry Pi Imager's "OS customisation" writes
/// it onto a card for Raspberry Pi OS trixie and the images made from it (netplan, NetworkManager).
pub fn network_config(ssid: &str, password: Option<&str>, country: &str) -> String {
    let ap = match password {
        Some(p) => format!("        \"{ssid}\":\n          password: \"{p}\"\n"),
        None => format!("        \"{ssid}\": {{}}\n"),
    };
    format!(
        "# written by scribbler when the printer was made, as Raspberry Pi Imager writes it\n\
         network:\n  version: 2\n  wifis:\n    renderer: NetworkManager\n    wlan0:\n      dhcp4: true\n\
         \x20     regulatory-domain: \"{country}\"\n      access-points:\n{ap}      optional: true\n"
    )
}

/// Sets up the card's Wi-Fi as Raspberry Pi Imager would, on the printer's own copy of the card:
/// network-config on the boot partition, read by cloud-init at the system's first start. The file is
/// written over in place (the images carry one, all comments): the rest of it is blank lines.
pub fn imager_wifi(card: &Path, ssid: &str) -> Result<()> {
    let password = WIFI_NETWORKS.iter().find(|(n, _)| *n == ssid).ok_or_else(|| anyhow!("no Wi-Fi network \"{ssid}\""))?.1;
    let mut text = network_config(ssid, password, "US").into_bytes();
    let mut boot = crate::extlinux::Boot::open(card).with_context(|| format!("{}: the card's boot partition", card.display()))?;
    let old = boot.read_file(NETWORK_CONFIG).map_err(|_| {
        anyhow!("the card's boot partition has no {NETWORK_CONFIG} (cloud-init's): set up its Wi-Fi the way its system says")
    })?;
    if text.len() > old.len() {
        bail!("the card's {NETWORK_CONFIG} is too short ({} bytes) to be written over in place", old.len());
    }
    text.resize(old.len(), b'\n');
    match boot {
        crate::extlinux::Boot::Fat32(mut vol, _) => vol.overwrite(card, NETWORK_CONFIG, &text),
        crate::extlinux::Boot::Fat16(_) => bail!("the card's boot partition is FAT16: only FAT32 can be written here"),
    }
}

/// The kernel's command line `boot_files` left in the printer's directory.
pub fn append(dir: &Path) -> String {
    std::fs::read_to_string(dir.join(APPEND)).map(|s| s.trim().to_string()).unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;

    // MainsailOS 3.0.2's config.txt (Raspberry Pi OS Trixie's, with MainsailOS's lines), comments left out
    const MAINSAILOS: &str = "dtparam=audio=on\ncamera_auto_detect=1\ndisplay_auto_detect=1\nauto_initramfs=1\n\
        dtoverlay=vc4-kms-v3d\nmax_framebuffers=2\ndisable_fw_kms_setup=1\narm_64bit=1\ndisable_overscan=1\narm_boost=1\n\
        [cm4]\notg_mode=1\n[cm5]\ndtoverlay=dwc2,dr_mode=host\n[pi5]\ndtoverlay=nospi10\n[all]\n[pi0]\ngpu_mem=128\n\
        [pi02]\ndtoverlay=dwc2,dr_mode=host\n[pi2]\ngpu_mem=256\n[pi3]\ngpu_mem=128\ndtoverlay=dwc2,dr_mode=host\n[pi4]\ngpu_mem=256\n\
        [all]\ndtparam=spi=on\nenable_uart=1\ndtoverlay=disable-bt\ndtparam=i2c_arm=on\n[all]\n";

    fn parsed(text: &str) -> Config {
        parse(&PI3B, text, &mut |_| None)
    }

    #[test]
    fn wifi_as_imager_writes_it() {
        let t = network_config("scribbler", Some("scribbler"), "US");
        assert_eq!(
            t,
            "# written by scribbler when the printer was made, as Raspberry Pi Imager writes it\nnetwork:\n  version: 2\n  wifis:\n\
             \x20   renderer: NetworkManager\n    wlan0:\n      dhcp4: true\n      regulatory-domain: \"US\"\n      access-points:\n\
             \x20       \"scribbler\":\n          password: \"scribbler\"\n      optional: true\n"
        );
        assert!(network_config("scribbler-open", None, "US").contains("        \"scribbler-open\": {}\n      optional: true\n"));
    }

    #[test]
    fn mainsailos_on_a_zero_2_w() {
        let c = parse(&PI02W, MAINSAILOS, &mut |_| None);
        assert_eq!(c.device_tree_file(&PI02W), "bcm2710-rpi-zero-2-w.dtb");
        assert_eq!(c.gpu_mem(&PI02W), 128, "[pi0]'s gpu_mem, not [pi3]'s");
        let names: Vec<&str> = c.overlays.iter().map(|o| o.name.as_str()).collect();
        assert_eq!(names, ["vc4-kms-v3d", "dwc2", "disable-bt"], "[pi02]'s dwc2, not [pi3]'s");
        assert_eq!((pi_of("raspi02w-scribbler").revision, pi_of("raspi3b-scribbler").revision), (0x902120, 0xa02082));
        let p = cmdline_prefix(&PI02W, &c, &[0xb8, 0x27, 0xeb, 1, 2, 3]);
        assert!(!p.contains("smsc95xx") && p.contains("vc_mem.mem_size=0x20000000 "), "{p}");
    }

    #[test]
    fn mainsailos_on_a_pi_3() {
        let c = parsed(MAINSAILOS);
        assert_eq!(c.kernel_file().unwrap(), "kernel8.img");
        assert_eq!(c.initramfs_file().as_deref(), Some("initramfs8"));
        assert_eq!(c.device_tree_file(&PI3B), "bcm2710-rpi-3-b.dtb");
        assert_eq!(c.gpu_mem(&PI3B), 128);
        assert_eq!(c.enable_uart, Some(true));
        let names: Vec<&str> = c.overlays.iter().map(|o| o.name.as_str()).collect();
        assert_eq!(names, ["vc4-kms-v3d", "dwc2", "disable-bt"], "[cm5]/[pi5]/[pi02] are not the Pi 3's");
        // a dtparam after a dtoverlay goes to that overlay (the firmware's rule; a section line does not end it): spi to
        // dwc2, i2c_arm to disable-bt - neither has them, so the machine gives them to the base tree (raspi3b_scribbler.c)
        assert_eq!(c.params, [("audio".to_string(), "on".to_string())]);
        assert_eq!(c.overlays[1].params, [("dr_mode".to_string(), "host".to_string()), ("spi".to_string(), "on".to_string())]);
        assert_eq!(c.overlays[2].params, [("i2c_arm".to_string(), "on".to_string())]);
        assert_eq!(c.overlay_file("dwc2"), "overlays/dwc2.dtbo");
    }

    #[test]
    fn overlay_context_ends_and_includes() {
        let mut inc = |n: &str| (n == "extra.txt").then(|| "dtparam=spi=on\n".to_string());
        let c = parse(&PI3B, "dtoverlay=a,x\ndtparam=y=2\ndtoverlay=\ndtparam=z=3,w\ninclude extra.txt\n[none]\ndtparam=no=1\n", &mut inc);
        assert_eq!(c.overlays, [Overlay { name: "a".into(), params: vec![("x".into(), "".into()), ("y".into(), "2".into())] }]);
        assert_eq!(c.params, [("z".into(), "3".into()), ("w".into(), "".into()), ("spi".into(), "on".into())]);
        let c = parsed("initramfs initrd.img followkernel\nkernel=vmlinuz\nos_prefix=next/\ngpu_mem=16\ngpu_mem_1024=200\n");
        assert_eq!(c.kernel_file().unwrap(), "next/vmlinuz");
        assert_eq!(c.initramfs_file().as_deref(), Some("next/initrd.img"));
        assert_eq!(c.cmdline_file(), "next/cmdline.txt");
        assert_eq!(c.gpu_mem(&PI3B), 200, "gpu_mem_1024 on a 1 GB board");
        assert!(parsed("dtparam=audio=on\n").kernel_file().is_err(), "32-bit: said, not started");
        assert_eq!(parsed("arm_64bit=1\n").initramfs_file(), None, "no auto_initramfs: none");
    }

    #[test]
    fn serial_mac_prefix_and_plan() {
        let s = serial_of("pi-one");
        assert_eq!(s, serial_of("pi-one"));
        assert_ne!(s, serial_of("pi-two"));
        assert!(s <= u32::MAX as u64);
        let mac = mac_of(0x1234_5678);
        assert_eq!(mac, [0xb8, 0x27, 0xeb, 0x34, 0x56, 0x78]);
        let c = parsed(MAINSAILOS);
        let p = cmdline_prefix(&PI3B, &c, &mac);
        assert!(p.starts_with("coherent_pool=1M 8250.nr_uarts=1 "), "{p}");
        assert!(p.contains(" smsc95xx.macaddr=B8:27:EB:34:56:78 vc_mem.mem_base=0x38000000 vc_mem.mem_size=0x40000000 "), "{p}");
        let plan = plan_text(
            &PI3B,
            &c,
            &[("overlays/01-dwc2.dtbo".into(), vec![("dr_mode".into(), "host".into())])],
            0x1234_5678,
            &["gone".into()],
        );
        assert!(plan.contains("base board.dtb\nparam audio=on\noverlay overlays/01-dwc2.dtbo\noparam dr_mode=host\n"), "{plan}");
        assert!(
            plan.contains(
                "serial 0x0000000012345678\nmac b8:27:eb:34:56:78\nrevision 0xa02082\nmodel Raspberry Pi 3 Model B Rev 1.2\ngpu_mem 128\n"
            ),
            "{plan}"
        );
        assert!(plan.contains("# overlay gone: not on the card"), "{plan}");
    }
}
