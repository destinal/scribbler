//! The board families: for each board a printer's Linux runs on (a model of models.json names
//! one as its "pad"), what the launcher must know to start its emulator and to make and read
//! its storage. Nothing else in the launcher knows one SoC from another.
//!
//! boards.json, by the name of the board:
//! - "name", "soc": for people.
//! - "family": "ingenic-x2000", "allwinner-t113", "allwinner-h616", "rockchip-rk3562",
//!   "rockchip-rk3328" or "broadcom-bcm2837".
//! - "emulator": the program; "machine": its -M; "machine_options": what follows it, as the
//!   emulator takes it ("screen=480x800,panel=dsi").
//! - "variants": what differs between the printers one board entry serves, by a name that a
//!   model gives as its "variant" beside "pad": each a set of the keys of this list, taken
//!   in the place of the board's own (the T113 mainboards: one machine in the emulator, the
//!   Hi's and the K2's panels and RS-485 boards as variants).
//! - "behind": for a chip, by its name in the printer's configuration, a data file describing
//!   RS-485 boards on that chip's second serial port; it goes into the printer's description
//!   as the chip's "behind".
//! - "fitted": parts a printer on this board may or may not have, by the name of the
//!   printer's setting that says it has ("belt_modules"): the data_options that then take
//!   the place of the board's.
//! - "data_options": machine options naming a file of data that comes with this program and
//!   is written into the printer's directory at each start (`data_file`).
//! - "uarts": how many of the SoC's UARTs get a -serial each, ttyS0 upwards; "console": which
//!   of them is the Linux console. The emulator takes the console first and then the others in
//!   their order, except where the console is ttyS0 anyway. A UART beyond "uarts" is left to
//!   the machine itself (the Hi's ttyS5: its RS-485 line, with the boards on it modelled in
//!   the emulator).
//! - "memory": MiB of memory, where it is not the emulated machine's own default (the
//!   SPARKX i7's T113-S4 has 256 in its package).
//! - "rotate": how far the screen is turned when the printer's settings do not say (null:
//!   the machine's own default); "tb_size": MiB of translation cache (null: the emulator's).
//!   "mounts": names for other turns the board's screen is known to be mounted at, by the turn
//!   ("0": the Nebula Pad in a landscape holder, as SimpleAF's GrumpyScreen wants it).
//! - "image": how a firmware becomes an eMMC image, "creality-ingenic" (nocry's way) or
//!   "creality-allwinner" (`allwinner`), or the contents of a SPI-NAND flash chip,
//!   "creality-allwinner-nand" (`nand`: the image is then given to the emulator as the flash
//!   chip's, not as an eMMC's); "bios": the file in the printer's directory given as
//!   -bios (the update's boot package), where the machine wants one.
//!   "snapmaker-update" (`snapmaker`): Snapmaker's update file unpacked into a GPT eMMC image.
//! - "kernel": {"image", "dtb", "append"} - the emulator is given the kernel, its device tree
//!   (files in the printer's directory, taken out of the update when the printer is made) and
//!   the command line, where the board's own boot chain is not run (the U1's RK3562). With
//!   "initrd" a RAM disk goes with them. On an "extlinux-disk" image (`extlinux`: a maker's whole
//!   disk image started as its U-Boot would, by extlinux.conf - the Plus 4's RK3328) the three
//!   files and the command line are taken out of the image's boot partition at each start;
//!   "absent" lists device tree nodes taken out of the copy given to the kernel (parts not modelled).
//!   On an "rpi-card" image (`rpiboot`: a Raspberry Pi's SD card, started as its VideoCore firmware
//!   would) the kernel, RAM disk, device tree, overlays and the machine's plan ("options":
//!   {"boot-plan": ...}) come from config.txt and cmdline.txt on the card's boot partition at each start.
//! - "card": the file in the printer's directory that is its SD card, on a board that has one
//!   beside its flash chip.
//! - "nand": on a NAND board, what is its own (`nand::Layout`): "rest", the volume that takes
//!   what is left of the chip (UDISK); "env", values of U-Boot's environment (the console);
//!   "card": "blank" for an SD card the firmware partitions itself.
//! - "data": "partition" with printer_data on it, "overlay" with what was changed over the
//!   system. Or "dir" and "mbr_partition": printer_data is in that directory of the system itself,
//!   the partition of that number of an MBR disk (the "sovol-disk" image, `sovol`).
//! - "networks": for each kind the board can have, the -nic it is ("nic") and a machine
//!   option it needs ("option"); "stick": a USB stick's image in the printer's directory that
//!   is plugged in while the printer has that network (`sovol`). A kind that is two networks
//!   at once (the K1 Max's "both": Ethernet and Wi-Fi) names them in "links", its first -nic
//!   being "nic", the second "second"; the printer's port forwards follow the one in use (`runner`).
//!   "device": the network is that device on the board's USB (-netdev with -device, not -nic:
//!   the Creator 5's USB Ethernet adapter, "usb-net", which its Linux takes as usb0, cdc_ether).
//! - "wifi": the Wi-Fi chips the emulator can put on this board, for a printer whose setting
//!   "wifi" names one in the place of the board's own ("chips"; "none": no chip): given to the
//!   machine as "option"=chip. "networks": the kinds of network a printer then has, where the
//!   board's own "networks" has none of that kind (the K3, whose chip is left out unless asked for).
//! - "chips": "bootloader" - the microcontrollers start in Creality's boot loader, which the
//!   printer talks to before Klipper does (the K1 family, and the Nebula Pad's printers: the KE's
//!   chip on /dev/ttyS1). It runs at every reset of the chip and starts the program 16 s after
//!   it, unless the printer's handshake keeps it (docs/gd32-bootloader.md); "reconnect_ms" - the
//!   board takes up a chip's serial line again by itself (a chip's emulator can then be started
//!   anew under a running board).
//!   "line_rate" - bytes reach a chip no faster than the baud rate carries them (Klipper
//!   reckons its clocks by that; without it a busy line bends them). "writable" - the boot
//!   loader takes a new program (Creality's mcu_util -u; SimpleAF's S13mcu_update flashes its
//!   Kalico builds so), kept in the printer's directory (`runner::CHIP_FLASH`) and run from then on.
//!   "dfu" - the chips on USB have their ROM's DFU loader, which the board's emulator plays when
//!   the board holds a chip's BOOT0 high at power-up (the U1's updater; usb_chip_link.c): what
//!   it takes is kept and run from then on, as "writable"'s.
//!   "loader" - the chips have a loader of their own that the printer's system writes a new
//!   program through, played in the chips' emulators (the Creator 5: the GD32H737's ROM loader on
//!   its USART, FlashForge's boot stage in the three Nations boards): what it takes is kept and
//!   run from then on, as "writable"'s.
//!   "supply": {"pin", "chips", "by"} - the board's computer switches the supply of these chips
//!   with that pin (the K1 family's PB28), "by" what (mcu_reset.sh, check_fw.py); "reset": {"pin", "chips"} - and
//!   drives their reset line (NRST) with that one (PA07: the mainboard chip's). The board's
//!   emulator has the pins itself (x2000.c, the "k1" machine); the chips named here are told to
//!   follow them (`runner::chip_args`: supply-net=on, reset-line=on; gd32f303.c); the Chips view
//!   says so (`chipsview`).
//! - "options": machine options naming a file in the printer's directory.
//! - "usb": {"stick": {"bus"}} - the host controller's bus a user's USB stick is plugged into
//!   (`usb`: the printer's socket for one); "option": the machine option that makes the
//!   board's USB controller, where it is not there without; "hub": the hub on the board in
//!   front of the controller's one port (usb2 high speed; the setting usb_hub=usb1 chooses QEMU's
//!   full-speed hub instead); "composite" (EXPERIMENTAL): the functions of one bulk-only device
//!   that replaces hub, camera and sticks there when the setting usb_composite is on (composite.rs);
//!   "otg": {"bus"}: the chip's OTG port switched to host, where a camera can be plugged (the
//!   T113's EHCI0: the K2's and K3's chamber camera; webcam.rs port=otg).
//! - "shell", "adb": what the development services need of the emulator (settings of a
//!   printer, off unless chosen when it is made).
//!   "adb" with a "stick": the daemon is not put into the printer's storage but onto a USB
//!   stick of that file name, plugged in at each start (`nand::development`).
//!   "shell" with an empty "option": the UART is one the printer's device tree has switched
//!   on and nothing uses (the SPARKX i7's ttyS2), so the machine needs no telling.
//!   "shell" with "bare_lf": the shell's service on the printer sets its serial line raw (the
//!   Creality boards': `allwinner::SHELL_SERVICE`), so a terminal on it has to treat a line
//!   feed as the start of a new line.
//!   "adb" with "network": true instead of a "device": the daemon is reached over the
//!   printer's own network, its port forwarded on that -nic (the Ingenic boards, which have
//!   no USB port in the emulator): no adb while the printer has no network, and on Wi-Fi
//!   only once it has joined. "arch": what the daemon given at `create` must be built for
//!   ("arm", "mips": checked in its ELF header, and for MIPS its NaN-2008 flag).
//!   "adb" with a "uart": the daemon also serves that UART (nocry-adbd's --tty), which the
//!   runner holds and serves to every adb client (`adblink`): adb with or without a network.
//!   It is a UART the printer's device tree has on and nothing uses; "uart_option": the machine
//!   option that switches it on where the tree has it off. Where it is the shell's UART too
//!   (a board with one spare: the Hi, the SPARKX i7, the SV08), adb has it and its shell is
//!   the shell. "adb" with a "uart" alone (the SV08): the line is its only way.
//!   "uart_node": the UART is off in the tree inside the kernel's boot image (the K3, the SPARKX
//!   i8's own board): that node is switched on in the printer's own copy of the kernel when
//!   the printer is made.
//!   (The K3 has no "shell": its U-Boot hands the kernel the device tree that is inside the
//!   kernel's boot image, in the flash chip, not the boot package's that the emulator's
//!   debug-uart switches the second UART on in. Its way in is adb.)

use serde_json::Value;

#[derive(Clone, Debug)]
pub struct Board {
    pub id: String,
    v: Value,
}

fn all() -> Value {
    serde_json::from_str(include_str!("boards.json")).expect("boards.json")
}

impl Board {
    pub fn by_id(id: &str) -> Option<Board> {
        // the Hi's board had an entry of its own once, under this name
        if id == "creality-hi" {
            return Board::of("t113", Some("hi"));
        }
        Board::of(id, None)
    }

    /// The board of that name, as the printer of that variant has it.
    pub fn of(id: &str, variant: Option<&str>) -> Option<Board> {
        let mut v = all().get(id)?.clone();
        if let Some(name) = variant.filter(|n| !n.is_empty()) {
            let differs = v["variants"].get(name)?.as_object()?.clone();
            for (k, d) in differs {
                v[k] = d;
            }
        }
        Some(Board { id: id.to_string(), v })
    }

    /// The board a model of models.json runs on.
    pub fn of_model(model: &Value) -> Option<Board> {
        Board::of(model["pad"].as_str()?, model["variant"].as_str())
    }

    fn text(&self, key: &str) -> &str {
        self.v[key].as_str().unwrap_or("")
    }

    pub fn name(&self) -> &str {
        self.text("name")
    }

    pub fn soc(&self) -> &str {
        self.text("soc")
    }

    pub fn family(&self) -> &str {
        self.text("family")
    }

    pub fn emulator(&self) -> &str {
        self.text("emulator")
    }

    pub fn machine(&self) -> &str {
        self.text("machine")
    }

    /// What follows the machine's name in -M, as the emulator takes it; may be empty.
    pub fn machine_options(&self) -> &str {
        self.text("machine_options")
    }

    /// Machine options that name a data file of this program's: (option, file name, contents).
    /// `settings`: the printer's; a part that is fitted there ("belt_modules": true) can put
    /// another file in an option's place (the board's "fitted").
    pub fn data_options(&self, settings: &Value) -> Vec<(String, String, &'static str)> {
        let mut files: Vec<(String, String)> = self.v["data_options"]
            .as_object()
            .into_iter()
            .flatten()
            .filter_map(|(k, v)| Some((k.clone(), v.as_str()?.to_string())))
            .collect();
        for (part, instead) in self.v["fitted"].as_object().into_iter().flatten() {
            let on = matches!(&settings[part], Value::Bool(true)) || matches!(settings[part].as_str(), Some("on" | "true" | "yes" | "1"));
            for (option, file) in instead.as_object().into_iter().flatten().filter(|_| on) {
                files.retain(|(k, _)| k != option);
                files.push((option.clone(), file.as_str().unwrap_or("").to_string()));
            }
        }
        files
            .into_iter()
            .filter_map(|(k, name)| {
                let text = data_file(&name)?;
                Some((k, name, text))
            })
            .collect()
    }

    /// The parts a printer on this board can be fitted with besides (settings of a printer: "belt_modules=on").
    pub fn fittable(&self) -> Vec<String> {
        self.v["fitted"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default()
    }

    /// RS-485 boards that hang behind one of the printer's chips instead of on the board's own
    /// line (the K2's extruder drive, on the tool head's chip): (the chip's name in the
    /// printer's configuration, the description of the boards).
    pub fn behind(&self) -> Vec<(String, &'static str)> {
        self.v["behind"].as_object().into_iter().flatten().filter_map(|(k, v)| Some((k.clone(), data_file(v.as_str()?)?))).collect()
    }

    /// The same by file: (the chip's name, the name of the boards' description file).
    pub fn behind_files(&self) -> Vec<(String, String)> {
        self.v["behind"].as_object().into_iter().flatten().filter_map(|(k, v)| Some((k.clone(), v.as_str()?.to_string()))).collect()
    }

    /// How a firmware becomes an image: "creality-ingenic" or "creality-allwinner".
    pub fn image_kind(&self) -> &str {
        self.text("image")
    }

    /// The printer's storage is a NAND flash chip (the image is its contents), not an eMMC.
    pub fn nand(&self) -> bool {
        self.image_kind().ends_with("-nand")
    }

    /// The file in the printer's directory that is its SD card, where the board has one.
    pub fn card(&self) -> Option<&str> {
        self.v["card"].as_str()
    }

    /// A NAND board's own volumes and environment (`nand::Layout`; "nand" in boards.json).
    pub fn nand_layout(&self) -> crate::nand::Layout {
        crate::nand::Layout::of(&self.v["nand"])
    }

    pub fn uarts(&self) -> u32 {
        self.v["uarts"].as_u64().unwrap_or(0) as u32
    }

    pub fn console(&self) -> u32 {
        self.v["console"].as_u64().unwrap_or(0) as u32
    }

    /// The UART the console moves to when a chip is wired to the console's (a Raspberry Pi's mini UART,
    /// when a controller board is on the PL011 of its 40-pin header). None: the console's UART is never a chip's.
    pub fn console_spare(&self) -> Option<u32> {
        self.v["console_spare"].as_u64().map(|u| u as u32)
    }

    pub fn rotate(&self) -> Option<i64> {
        self.v["rotate"].as_i64()
    }

    /// How the screen is mounted, for the setting "rotate"; `None` where the emulated machine
    /// cannot turn its picture (the SV08's, the U1's). "as_built": the turn when the settings do
    /// not say (the board's "rotate", else the emulator's own default for the machine); "panel":
    /// the panel's own width and height, before the turn; "names": words for the turns a printer
    /// of this board is known to be mounted at besides ("mounts": the Nebula Pad's landscape holder).
    pub fn screen_mount(&self) -> Option<Value> {
        // (the emulator's own defaults and panels: x2000.c's machine classes, x2600.c, t113.c's instance inits)
        let (own, panel) = match self.machine() {
            "nebula" => (0, [480, 272]),
            "k1" => (270, [480, 800]),
            "creator5" => (90, [480, 800]),
            "creality-hi" => (270, [240, 320]),
            "creality-t113" => (0, [480, 800]),
            _ => return None,
        };
        // (a panel the machine is told the size of: "screen=480x640")
        let told = self
            .machine_options()
            .split(',')
            .find_map(|o| o.strip_prefix("screen=")?.split_once('x'))
            .and_then(|(w, h)| Some([w.parse::<u32>().ok()?, h.parse::<u32>().ok()?]));
        Some(serde_json::json!({"as_built": self.rotate().unwrap_or(own), "panel": told.unwrap_or(panel), "names": self.v["mounts"]}))
    }

    pub fn tb_size(&self) -> Option<u64> {
        self.v["tb_size"].as_u64()
    }

    /// MiB of memory, where the board has not the machine's own default.
    pub fn memory(&self) -> Option<u64> {
        self.v["memory"].as_u64()
    }

    pub fn bios(&self) -> Option<&str> {
        self.v["bios"].as_str()
    }

    /// Where the emulator is started with the kernel itself, in the place of the board's boot
    /// chain (the Snapmaker U1): the kernel and its device tree, files in the printer's
    /// directory, and the kernel's command line - (image, dtb, append).
    pub fn kernel(&self) -> Option<(&str, &str, &str)> {
        let k = &self.v["kernel"];
        Some((k["image"].as_str()?, k["dtb"].as_str()?, k["append"].as_str().unwrap_or("")))
    }

    /// The RAM disk given with the kernel, where the board's "kernel" names one ("initrd": the
    /// Plus 4's Armbian image has one): a file in the printer's directory.
    pub fn kernel_initrd(&self) -> Option<&str> {
        self.v["kernel"]["initrd"].as_str()
    }

    /// The device tree nodes the kernel is told are not there ("kernel" "absent": parts the
    /// emulator does not model, whose drivers would fail; `extlinux::boot_files`).
    pub fn kernel_absent(&self) -> Vec<&str> {
        self.v["kernel"]["absent"].as_array().into_iter().flatten().filter_map(|n| n.as_str()).collect()
    }

    /// The directory on the SD card that holds printer_data, on a board that keeps it there.
    pub fn data_card_dir(&self) -> Option<&str> {
        self.v["data"]["card_dir"].as_str()
    }

    /// The directory that holds printer_data, on a board that keeps it in its system's file
    /// system, which is then the partition of that number of an MBR table (the SV08:
    /// "/home/sovol", 2).
    pub fn data_home(&self) -> Option<(&str, usize)> {
        Some((self.v["data"]["dir"].as_str()?, self.v["data"]["mbr_partition"].as_u64()? as usize))
    }

    /// A USB stick plugged in at each start while the printer has that kind of network: the
    /// file in the printer's directory (the SV08: the stick that tells it its Wi-Fi network).
    pub fn network_stick(&self, kind: &str) -> Option<&str> {
        self.v["networks"].get(kind)?["stick"].as_str()
    }

    pub fn data_partition(&self) -> &str {
        self.v["data"]["partition"].as_str().unwrap_or("userdata")
    }

    pub fn overlay_partition(&self) -> &str {
        self.v["data"]["overlay"].as_str().unwrap_or("rootfs_data")
    }

    /// On a NAND board, whose writable volumes are UBIFS: the volume and the directory in it
    /// that hold Klipper's configuration (the K3: UDISK's /printer_data/config, which the
    /// firmware binds over the SD card's), where it is not with the rest of printer_data.
    pub fn config_volume(&self) -> Option<(&str, &str)> {
        Some((self.v["data"]["config_volume"].as_str()?, self.v["data"]["config_dir"].as_str()?))
    }

    /// On a NAND board: the UBIFS volume laid over the system (rootfs_data).
    pub fn overlay_volume(&self) -> Option<&str> {
        self.v["data"]["overlay_volume"].as_str()
    }

    /// The kinds of network this board can have, besides none.
    pub fn networks(&self) -> Vec<String> {
        self.v["networks"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default()
    }

    /// (the -nic of a kind of network, the machine option it needs)
    pub fn network(&self, kind: &str) -> Option<(&str, Option<&str>)> {
        let n = self.v["networks"].get(kind)?;
        Some((n["nic"].as_str().unwrap_or("user"), n["option"].as_str()))
    }

    /// The device a kind of network is on the board's USB ("usb-net"), where it is not the board's own -nic.
    pub fn network_device(&self, kind: &str) -> Option<&str> {
        self.v["networks"].get(kind)?["device"].as_str()
    }

    /// A kind of network that is two at once ("both"): (the first's name, the second's name, the
    /// second's -nic). The names are the board's machine property "net-links" keys and the netdevs' ids.
    pub fn network_pair(&self, kind: &str) -> Option<(&str, &str, &str)> {
        let n = self.v["networks"].get(kind)?;
        let links = n["links"].as_array()?;
        Some((links.first()?.as_str()?, links.get(1)?.as_str()?, n["second"].as_str()?))
    }

    /// The Wi-Fi chips a printer's setting "wifi" can choose between on this board.
    pub fn wifi_chips(&self) -> Vec<String> {
        self.v["wifi"]["chips"].as_array().into_iter().flatten().filter_map(|c| c.as_str().map(str::to_string)).collect()
    }

    /// The Wi-Fi chip the printer's settings choose in the place of the board's own:
    /// (the machine's option, the chip). None: the setting is not there, or names no chip of this board.
    pub fn wifi_chip<'a>(&'a self, settings: &'a Value) -> Option<(&'a str, &'a str)> {
        let chip = settings["wifi"].as_str()?;
        let known = self.v["wifi"]["chips"].as_array()?.iter().any(|c| c.as_str() == Some(chip));
        Some((self.v["wifi"]["option"].as_str()?, chip)).filter(|_| known)
    }

    /// `network` for a printer with these settings: a board without a Wi-Fi chip of its own
    /// has the Wi-Fi network once the settings give it one.
    pub fn network_with(&self, kind: &str, settings: &Value) -> Option<(&str, Option<&str>)> {
        self.network(kind).or_else(|| {
            let n =
                self.v["wifi"]["networks"].get(kind).filter(|_| matches!(self.wifi_chip(settings), Some((_, chip)) if chip != "none"))?;
            Some((n["nic"].as_str().unwrap_or("user"), n["option"].as_str()))
        })
    }

    pub fn chips_bootloader(&self) -> bool {
        self.v["chips"]["bootloader"] == true
    }

    pub fn chips_writable(&self) -> bool {
        self.chips_bootloader() && self.v["chips"]["writable"] == true
    }

    pub fn chips_dfu(&self) -> bool {
        self.v["chips"]["dfu"] == true
    }

    pub fn chips_loader(&self) -> bool {
        self.v["chips"]["loader"] == true
    }

    pub fn chips_line_rate(&self) -> bool {
        self.v["chips"]["line_rate"] == true
    }

    /// The pin of the board's computer that switches this chip's supply, where it does ("chips": {"supply": {"pin", "chips"}}).
    pub fn chip_supply_pin(&self, chip: &str) -> Option<&str> {
        self.chip_line("supply", chip)
    }

    /// The pin of the board's computer that is this chip's reset line, where it is ("chips": {"reset": {"pin", "chips"}}).
    pub fn chip_reset_pin(&self, chip: &str) -> Option<&str> {
        self.chip_line("reset", chip)
    }

    /// Whether this chip's debug port (SWD) is wired to two pins of the board's computer ("chips": {"swd": {"clk", "io",
    /// "chips"}}: the K1 family's mainboard chip, on PA06 and PA10), so a system on the board can read and write the
    /// chip's flash through it (docs/swd.md).
    pub fn chip_swd(&self, chip: &str) -> bool {
        self.v["chips"]["swd"]["chips"].as_array().is_some_and(|a| a.iter().any(|c| c.as_str() == Some(chip)))
    }

    /// The chips on the board's switched supply ("chips": {"supply": {"chips"}}), and what switches it ("by").
    pub fn supply_chips(&self) -> (Vec<&str>, Option<&str>) {
        let s = &self.v["chips"]["supply"];
        (s["chips"].as_array().into_iter().flatten().filter_map(Value::as_str).collect(), s["by"].as_str())
    }

    fn chip_line(&self, line: &str, chip: &str) -> Option<&str> {
        let l = &self.v["chips"][line];
        l["chips"].as_array()?.iter().any(|c| c.as_str() == Some(chip)).then(|| l["pin"].as_str()).flatten()
    }

    pub fn chips_reconnect_ms(&self) -> Option<u64> {
        self.v["chips"]["reconnect_ms"].as_u64()
    }

    /// A serial touch screen with a processor of its own on one of the board's UARTs, run in an emulator of its own
    /// (`serial_screen`): its UART, its emulator's machine, the names its program may have in the firmware folders
    /// ("serial_screen": {"uart", "machine", "programs"}).
    pub fn serial_screen(&self) -> Option<(u32, &str, Vec<String>)> {
        let s = &self.v["serial_screen"];
        let programs = s["programs"].as_array()?.iter().filter_map(|p| p.as_str().map(str::to_string)).collect();
        Some((s["uart"].as_u64()? as u32, s["machine"].as_str()?, programs))
    }

    /// The chip that draws the printer's screen itself, where the board has none ("chips": {"screen": NAME}).
    pub fn screen_chip(&self) -> Option<&str> {
        self.v["chips"]["screen"].as_str()
    }

    /// Chips on USB: the host controller's bus they are plugged into, and their names in the
    /// order of its ports ("chips": {"usb": {"bus": ..., "order": [...]}}).
    /// The full-speed bus a USB-CAN adapter for the printer's chips on CAN goes on ("chips": {"can": {"bus"}}:
    /// F5's generic printers, `generic::board_can_args`).
    /// With the port of its socket ("chips": {"can": {"bus", "port"}}; no port: 1).
    pub fn can_bus(&self) -> Option<(&str, &str)> {
        Some((self.v["chips"]["can"]["bus"].as_str()?, self.v["chips"]["can"]["port"].as_str().unwrap_or("1")))
    }

    pub fn usb_chips(&self) -> Option<(&str, Vec<&str>)> {
        let u = self.v["chips"].get("usb")?;
        Some((u["bus"].as_str()?, u["order"].as_array().into_iter().flatten().filter_map(|n| n.as_str()).collect()))
    }

    /// The port a chip on USB is plugged into, where the board names it ("chips": {"usb": {"ports":
    /// {"e0": "1.3"}}}: the Snapmaker U1's tool heads behind its hub, by whose ports Klipper finds
    /// them); else the chips take the ports from 1 in `usb_chips`' order.
    pub fn usb_port(&self, chip: &str) -> Option<&str> {
        self.v["chips"]["usb"]["ports"][chip].as_str()
    }

    /// The board's free USB sockets in order, where they are not its controller's own ports ("chips":
    /// {"usb": {"sockets": ["1.2", ...]}}: the Raspberry Pi 3's four USB-A sockets behind the LAN9514's
    /// hub): the chips on USB take them in `usb_chips`' order, where `usb_port` names none.
    pub fn usb_sockets(&self) -> Vec<&str> {
        self.v["chips"]["usb"]["sockets"].as_array().into_iter().flatten().filter_map(|p| p.as_str()).collect()
    }

    /// The free USB sockets as the printer's settings have them: those of a hub a person put in the
    /// board's port (`usb_hub_sockets`, where the setting usb_hub fits one), else the board's own.
    pub fn usb_sockets_with(&self, settings: &Value) -> Vec<&str> {
        let hub = self.usb_hub_sockets();
        if !hub.is_empty() && matches!(settings["usb_hub"].as_str(), Some("usb2" | "usb1")) {
            return hub;
        }
        self.usb_sockets()
    }

    /// The sockets of a hub a person can put in the board's one USB port, where the board has none
    /// of its own ("usb": {"hub": "none", "hub_sockets": ["1.1", ...]}: the Raspberry Pi Zero 2 W);
    /// the setting usb_hub=usb2|usb1 fits it.
    pub fn usb_hub_sockets(&self) -> Vec<&str> {
        self.v["usb"]["hub_sockets"].as_array().into_iter().flatten().filter_map(|p| p.as_str()).collect()
    }

    /// Chips whose line to Klipper is a UART and that have their USB port plugged into the board
    /// as well ("chips": {"usb_also": {"mcu": {"bus": ..., "port": ...}}}: the U1's main chip, whose
    /// USB port says which firmware it has): (chip, bus, port).
    pub fn usb_also(&self) -> Vec<(&str, &str, &str)> {
        self.v["chips"]["usb_also"]
            .as_object()
            .into_iter()
            .flatten()
            .filter_map(|(chip, u)| Some((chip.as_str(), u["bus"].as_str()?, u["port"].as_str()?)))
            .collect()
    }

    /// The bus of the socket a user's USB stick goes into ("usb": {"stick": {"bus": ...}}); the
    /// chips on USB and the development stick name their own places (`usb`).
    pub fn usb_stick(&self) -> Option<&str> {
        self.v["usb"]["stick"]["bus"].as_str()
    }

    /// The bus of the OTG port switched to host, where the board has one in the emulator
    /// ("usb": {"otg": {"bus": ...}}): the K2's and K3's chamber camera.
    pub fn usb_otg(&self) -> Option<&str> {
        self.v["usb"]["otg"]["bus"].as_str()
    }

    /// The machine option without which the board has no USB controller at all ("usb":
    /// {"option": "usb=on"}: the X2000E boards, whose controller the firmware lines before the
    /// CFS kit never used).
    pub fn usb_option(&self) -> Option<&str> {
        self.v["usb"]["option"].as_str()
    }

    /// The hub on the board in front of its one USB port ("usb": {"hub": "usb2"}: the X2000E
    /// boards - Creality's udev rules name their devices 1-1.N): the kind the emulator puts there
    /// unless the printer's setting usb_hub says otherwise. usb2: a USB 2.0 high-speed hub
    /// (scribbler-usb2-hub), as the board has; usb1: QEMU's USB 1.1 full-speed one; none: no hub on
    /// the board, one can be put in its port (`usb_hub_sockets`).
    pub fn usb_hub(&self) -> Option<&str> {
        self.v["usb"]["hub"].as_str()
    }

    /// EXPERIMENTAL ("usb": {"composite": ["camera", "storage"]}): the functions the emulator's
    /// scribbler-composite may put into one device on the stick bus's root port in place of the
    /// hub, the camera and the sticks, when the printer's setting usb_composite is on (composite.rs).
    pub fn usb_composite(&self) -> Option<Vec<String>> {
        self.v["usb"]["composite"].as_array().map(|a| a.iter().filter_map(|f| f.as_str().map(str::to_string)).collect())
    }

    /// EXPERIMENTAL ("usb": {"composite_gap_ms": 0}): how long that device is out of its port when
    /// it is re-plugged for a stick (None: composite.rs' default). 0 on boards whose kernel loses a
    /// device plugged into an empty root port (the X2000E's 4.4: composite.rs' `replug`).
    pub fn usb_composite_gap_ms(&self) -> Option<u64> {
        self.v["usb"]["composite_gap_ms"].as_u64()
    }

    /// EXPERIMENTAL ("usb": {"composite_stock_camera": "udev-rule"}): the stock firmware's camera
    /// service wants a camera behind the board's hub, so that device brings a udev rule of ours
    /// into the printer's system (composite.rs' `sync_udev`). None: nothing needed.
    pub fn usb_composite_stock_camera(&self) -> Option<&str> {
        self.v["usb"]["composite_stock_camera"].as_str()
    }

    /// Machine options that name a file in the printer's directory: (option, file).
    pub fn file_options(&self) -> Vec<(String, String)> {
        self.v["options"].as_object().into_iter().flatten().filter_map(|(k, v)| Some((k.clone(), v.as_str()?.to_string()))).collect()
    }

    /// The development shell: (the UART it is on, the machine option that switches the UART on).
    pub fn shell(&self) -> Option<(u32, &str)> {
        let s = self.v.get("shell")?;
        Some((s["uart"].as_u64()? as u32, s["option"].as_str().unwrap_or("")))
    }

    /// The development shell's service leaves its serial line raw: a new line comes as a line
    /// feed alone, and a terminal on it must go back to the first column itself (`term`).
    pub fn shell_bare_lf(&self) -> bool {
        self.v["shell"]["bare_lf"] == true
    }

    /// The development adb: (the network adapter plugged in for it, the port it listens on in the printer).
    /// The adapter is "" where adb goes over the printer's own network (`adb_on_network`).
    pub fn adb(&self) -> Option<(&str, u16)> {
        let a = self.v.get("adb")?;
        let device = match a["device"].as_str() {
            Some(d) => d,
            None if a["network"] == true => "",
            None => return None,
        };
        Some((device, a["guest_port"].as_u64()? as u16))
    }

    /// The UART the adb daemon serves besides (`adblink`): (the UART, the machine option that
    /// switches it on, "" where the printer's device tree has it on).
    pub fn adb_uart(&self) -> Option<(u32, &str)> {
        let a = self.v.get("adb")?;
        Some((a["uart"].as_u64()? as u32, a["uart_option"].as_str().unwrap_or("")))
    }

    /// The device tree node of `adb_uart`, where the printer's tree has that UART off and the
    /// tree is the one inside the kernel's boot image: it is switched on there when the
    /// printer is made (`nand::new_image`, `fdt`).
    pub fn adb_uart_node(&self) -> Option<&str> {
        self.v.get("adb")?["uart_node"].as_str()
    }

    /// The board can have the adb daemon, by a network adapter or port forward (`adb`) or by a UART (`adb_uart`).
    pub fn has_adb(&self) -> bool {
        self.adb().is_some() || self.adb_uart().is_some()
    }

    /// The development adb is reached over the printer's own network: the port is forwarded on
    /// its -nic, and there is no adapter of its own (the Ingenic boards).
    pub fn adb_on_network(&self) -> bool {
        self.v["adb"]["network"] == true
    }

    /// What the adb daemon for this board must be built for: "arm", "mips" or "aarch64" (None: not said).
    pub fn adb_arch(&self) -> Option<&str> {
        self.v["adb"]["arch"].as_str()
    }

    /// The development services come on a USB stick that the firmware runs a script from: the
    /// stick's image in the printer's directory (boards whose settings partition cannot be written).
    pub fn adb_stick(&self) -> Option<&str> {
        self.v.get("adb")?["stick"].as_str()
    }

    /// What the window and `status` show of it.
    pub fn summary(&self) -> Value {
        serde_json::json!({"id": self.id, "name": self.name(), "soc": self.soc(), "family": self.family(),
                           "shell": self.shell().is_some(), "adb": self.has_adb()})
    }
}

/// The data files that come with this program, by name: what hangs on a printer's RS-485 line,
/// as the emulator's rs485-boards wants it (qemu/hw/arm/t113_rs485.c has the format).
pub fn data_file(name: &str) -> Option<&'static str> {
    match name {
        "rs485-k2.txt" => Some(include_str!("rs485-k2.txt")),
        "rs485-k2-belts.txt" => Some(include_str!("rs485-k2-belts.txt")),
        "rs485-k2-extruder.txt" => Some(include_str!("rs485-k2-extruder.txt")),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The K1 family's switched chip supply (PB28) and the mainboard chip's reset line (PA07); no other board has them.
    #[test]
    fn k1_chip_supply_and_reset_lines() {
        let k1 = Board::by_id("k1").unwrap();
        assert_eq!(
            (k1.chip_supply_pin("mcu"), k1.chip_supply_pin("nozzle"), k1.chip_supply_pin("bed"), k1.chip_supply_pin("eddy")),
            (Some("PB28"), Some("PB28"), Some("PB28"), None)
        );
        assert_eq!((k1.chip_reset_pin("mcu"), k1.chip_reset_pin("nozzle")), (Some("PA07"), None));
        assert!(k1.chip_swd("mcu") && !k1.chip_swd("nozzle") && !k1.chip_swd("bed"));
        assert_eq!(k1.supply_chips().0, ["mcu", "nozzle", "bed"]);
        assert!(k1.supply_chips().1.is_some_and(|by| by.contains("mcu_reset.sh")));
        for id in ["nebula", "t113", "h616", "rk3562", "creator5"] {
            let b = Board::by_id(id).unwrap();
            assert!(b.chip_supply_pin("mcu").is_none() && b.chip_reset_pin("mcu").is_none() && !b.chip_swd("mcu"), "{id}");
        }
    }

    #[test]
    fn screen_mounts() {
        let at = |pad: &str, variant: Option<&str>| Board::of(pad, variant).unwrap().screen_mount();
        // the Nebula Pad: portrait as built (its 480 x 272 panel a quarter turn), a landscape holder known
        let n = at("nebula", None).unwrap();
        assert_eq!(
            (n["as_built"].as_i64(), n["panel"].clone(), n["names"]["0"].as_str()),
            (Some(90), serde_json::json!([480, 272]), Some("Landscape holder"))
        );
        // a board that leaves it to the machine: the emulator's own default
        assert_eq!(at("k1", None).unwrap()["as_built"], 270);
        assert_eq!(at("t113", Some("hi")).unwrap()["panel"], serde_json::json!([240, 320]));
        assert_eq!(at("t113", Some("v4")).unwrap()["as_built"], 90);
        assert_eq!(at("t113", Some("i7")).unwrap()["panel"], serde_json::json!([480, 640]));
        assert_eq!(at("creator5", None).unwrap()["as_built"], 90);
        // machines that cannot turn their picture
        assert!(at("h616", None).is_none() && at("rk3562", None).is_none());
    }

    /// The Zero 2 W's one USB port: the board plugged straight in, or a hub put there (usb_hub) with four sockets;
    /// the Pi 3B's sockets are its LAN9514's whatever the setting says.
    #[test]
    fn a_hub_in_the_zero_2_ws_port() {
        let zero = Board::of("rpi3", Some("zero2w")).unwrap();
        let hub = |kind: &str| serde_json::json!({"usb_hub": kind});
        assert_eq!(zero.usb_hub(), Some("none"));
        assert_eq!(zero.usb_sockets_with(&serde_json::json!({})), ["1"]);
        assert_eq!(zero.usb_sockets_with(&hub("none")), ["1"]);
        assert_eq!(zero.usb_sockets_with(&hub("usb2")), ["1.1", "1.2", "1.3", "1.4"]);
        assert_eq!(zero.usb_sockets_with(&hub("usb1")).len(), 4);
        let pi3 = Board::of("rpi3", None).unwrap();
        assert!(pi3.usb_hub().is_none() && pi3.usb_hub_sockets().is_empty());
        assert_eq!(pi3.usb_sockets_with(&hub("usb2")), ["1.2", "1.3", "1.4", "1.5"]);
        assert_eq!(Board::by_id("k1").unwrap().usb_sockets_with(&hub("usb1")), Board::by_id("k1").unwrap().usb_sockets());
    }
}
