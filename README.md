# scribbler

An emulator for Klipper / Linux based 3D printers, for trying a printer's firmware without the
printer. It runs the makers' own software unmodified - Creality's (the Ender-3 V3 KE and its
relations, the K1 family, the Hi, the K2 and K3, the SPARKX), Snapmaker's for the U1, Sovol's
for the SV08 - and the community firmware made for them: SimpleAF, OpenCreator and OpenCreator
from Scratch on FlashForge's Creator 5, AFC, the U1's Extended Firmware, nocryboot. It runs on
Linux, Windows and macOS.

(Named after Tom Stanton's description of how a 3D printer works: it scribbles one layer, moves
up, and scribbles the next)

A printer is more than its Linux board, and both halves are modelled:

- **The Linux board** is a QEMU machine that runs the maker's system image as it is shipped:
  its kernel, Klipper, Moonraker, the screen program and the maker's own services.
- **Every controller chip** on the printer runs the maker's own firmware binary in an emulated
  processor. Where that has been proven against the emulated chip, a chip can instead be
  **simulated**: our engine speaks Klipper's protocol with the dictionary of that same firmware
  file, at about a quarter of the cost (docs/fidelity.md says what each level is faithful to).
- **The machine around them** is simulated at the level of the chips' pins: motors, end
  switches, heaters, fans, probes, accelerometers, filament units, tool changers. So the
  firmware's Klipper has a printer to drive: it homes, levels the bed, runs its self-check and
  prints.

The boards, each a QEMU machine:

- **Ingenic X2000E** (MIPS): the Nebula Pad and the K1 mainboards - Ender-3 V3 KE, CR-10 SE,
  Ender-5 Max, Ender-3 V3 SE (Creality's Nebula Smart Kit, with SimpleAF), K1, K1 Max, K1C, K1 SE, also on
  Creality's newer CFS-C firmware line.
- **Ingenic X2600** (MIPS): FlashForge's Creator 5 and Creator 5 Pro, with a GigaDevice
  GD32H737 mainboard chip and three Nations chips (N32G455, N32G430).
- **Allwinner T113** (ARM): the Creality Hi, the Ender-3 V4, the K2, the K2 Pro, the K3 with
  its nozzle changer, the SPARKX i7 and the SPARKX i8 (on the i7's board, and on its own board,
  whose main controller is the T113's own RISC-V core).
- **Allwinner H616** (64-bit ARM): the Sovol SV08.
- **Rockchip RK3562** (64-bit ARM): the Snapmaker U1 - its Linux board with its screen, and its
  five controller chips (an Artery AT32F403A and an AT32F415 in each of the four tool heads).

The controller chips modelled: GigaDevice GD32F303, GD32E230 and GD32H737, ST STM32F103, Artery
AT32F403A and AT32F415, Nations N32G455 and N32G430, the RP2040 of a BTT Eddy probe, and the
T113's RISC-V core.

Where the boot loaders are available, the boards start the way the hardware does: the factory loader
from the eMMC on the X2000E boards, U-Boot and OP-TEE from Creality's update on the T113 ones,
the image's own TF-A and U-Boot on the SV08. On the Creator 5's X2600 scribbler does the first
loader's (SPL's) work by default, and runs the SPL on the eMMC with `spl=run`; the U1 is started
with its update's own kernel and device tree (its loader and U-Boot are not run yet). Nothing in
the firmware is replaced or patched. What scribbler puts on a printer's disk - its adb daemon,
on unless a printer is created with `adb=off` - is listed with the printer under "Tweaks on".

**Status: early, and changing fast** - see "Printers" (the table there is current as of
2026-12-06) and "Not tested" below it. Releases are pre-releases.

## Printers

What has been tested, and when (as of 2026-12-06). "Simulated chips" means the printer was
also proven with its controller chips simulated, not only emulated: at least homing, a bed mesh
and a print.

| Printer | Board | Status | Seen |
| --- | --- | --- | --- |
| Ender-3 V3 KE (F005) | Ingenic X2000E, Nebula Pad | **works** (re-tested 2026-12-01; simulated chips) | the first-start self-check, a print to "Print complete", G-code over Creality's LAN protocol, Wi-Fi joined from the screen; its golden printer by the recipe ke-stock (2026-12-04): first-start pages, Wi-Fi with its password, the whole self-check |
| CR-10 SE (F003) | Ingenic X2000E, Nebula Pad | **works** (2026-12-04; simulated chips) | Wi-Fi, Klipper ready, heating over the LAN protocol; the whole first-start self-check from the screen (Z offset, 7 x 7 mesh, input shaping) by the recipe cr10se-stock, with nothing slowed by hand; then a mesh and a two-layer square printed to its end |
| Ender-5 Max (F004) | Ingenic X2000E, Nebula Pad | **works** (2026-12-08) | Wi-Fi, Klipper ready with its three chips, the whole first-start self-check from the screen (bed tilt calibration by the four load cells under the bed, 8 x 8 mesh, input shaping on X and Y) by the recipe e5max-stock, a two-layer square to "Print complete"; the same with its mainboard and tool head emulated, with the same results. New printers start with those two chips emulated (since 0.1.25): with them simulated, the bed mesh came out 1.8 to 3.2 mm too high in one of three self-checks. Creality publishes no program for its leveling board, so with Creality's firmware that chip is always simulated. With **SimpleAF** (recipe e5max-simpleaf, 2026-12-09, from the stock printer with its mainboard and tool head emulated): SimpleAF's updater flashes Kalico into all three chips, the leveling board then runs emulated too, load cells calibrated with a weight on the bed, G28 and PROBE |
| Ender-3 V3 SE (Nebula Smart Kit, C13 mainboard) with **SimpleAF** | Ingenic X2000E, Nebula Pad | **works** (2026-12-08; simulated chip) | the recipe e3v3se-simpleaf from a new printer (39 min): touch calibration and Wi-Fi on the pad's screen, SimpleAF cloned and installed by the printer, pellcorp's Kalico in the mainboard chip (a file you supply), G28, a 12 x 12 mesh on the CR-Touch, a short print to complete; the same with its chip emulated. With SimpleAF's load cell Z offset (`installer.sh --loadcells-zoffset`): LOAD_CELL_CALIBRATE with a weight on the bed, and a print with the load cell wipe and Z tap, on either kind of chip. Creality's stock firmware for it is not offered |
| K1 | Ingenic X2000E | **works** (re-tested 2026-12-01; simulated chips) | Wi-Fi joined from the screen, G28 and heating over the LAN protocol, the whole first-start self-check, Creality's 7-minute test print to its end; input shaping to its recommendation, with time slowing down automatically and nothing set by hand |
| K1 Max | Ingenic X2000E | **works** (2026-12-01; simulated chips) | G28 and heating over the LAN protocol on Ethernet, the whole first-start self-check, Creality's sample Benchy (16 min) started from the screen to "Print complete"; Ethernet and Wi-Fi at once (`network=both`) |
| K1C | Ingenic X2000E | **works** (2026-12-06; simulated chips) | Klipper ready with its chips, the first-start pages, Creality's 7-minute test print to "Print complete"; the whole self-check from the screen, input shaping included (it ended in "Move queue overflow" until the chips' serial lines were paced at their baud rate, 2026-12-03); SHAPER_CALIBRATE with Klipper's defaults without an overflow (2026-12-06) |
| K1 SE | Ingenic X2000E | **works**, as the K1C (first run 2026-12-01; simulated chips) | Creality's update 1.3.3.46 on the 1.3.3.5 boot loader: Klipper ready with its three chips, the first-start pages and the self-check from the screen. Its input shaping ended in "Move queue overflow" on 2026-12-01 (the K1C's old fault) and has not been run again since the K1C's fix |
| K1C, K1 Max, K1 SE with **SimpleAF** (pellcorp's community firmware, Kalico) | Ingenic X2000E | **works** (2026-12-01; simulated chips) | installed as a user does: rooted from the screen, `git clone` and `installer.sh --install loadcells` on the printer (through our adb), a power cycle - SimpleAF's updater writes Kalico into all three chips through Creality's boot loader; Kalico ready, load cells calibrated, G28 on the load cells, probe accuracy, bed mesh, a test print (START_PRINT with heat soak and mesh, 10 layers, END_PRINT) to "complete"; with the K1 CFS Upgrade Kit and AFC on a K1C (recipe k1c-simpleaf-cfs-afc) |
| K1C on Creality's CFS-C firmware line (X2000E build 1.1.0.27) | Ingenic X2000E | **works** (simulated chips) | boots to Creality's interface (Linux 5.10, on the K1 package's boot loader); Klipper ready with the three chips; the first-start pages and the whole self-check from the screen (heating, both fans, input shaping, 7 x 7 levelling on the bed's four pressure sensors: "Self-Check Completed"); a two-layer test print by G-code to its end. With the CFS-C kit (`set cfs=on`: its USB-to-CAN adapter, box and cutter module, all in the emulator): the box and module found and addressed, four spools on the home page, a load, an unload with the module's cut, a two-colour test print. Not working: Creality's update check of the kit ("CFS-C upgrade failed", the devices' loaders are not emulated) |
| K1 Max on the CFS-C line (1.1.0.27) | Ingenic X2000E | works, listed as untested (2026-12-02; simulated chips) | Wi-Fi joined from the screen, Ethernet, adb; the first-start pages and the self-check by the recipe k1max-cfsc-stock (input shaping, 7 x 7 levelling: "Self-Check Completed"). No print tried |
| **Creality Hi (F018)** | **Allwinner T113** | **works** (simulated chips, 2026-12-05) | first start, Wi-Fi, the whole self-check (its camera too); a CFS box fitted: load, change, unload, a two-colour job; with its three chips simulated: homing, mesh, input shaping, a print |
| **Ender-3 V4 (F009)** | **Allwinner T113 (the Hi's mainboard)** | **works** | interface, Wi-Fi, three controller chips, Klipper ready, the first-start pages and the whole self-check except the camera, Creality's sample "Wheel logo" to "Print complete" |
| **K2 (F021)** | **Allwinner T113** | **works** (simulated chips, 2026-12-05) | the 480 x 800 interface, Wi-Fi, Klipper ready, the whole first-start self-check (recipe k2-stock); a CFS box: load and unload; with both chips simulated: homing, mesh, input shaping, a print |
| **K2 Pro (F012)** | **Allwinner T113 (the K2's firmware)** | **works** (simulated chips, 2026-12-05) | the first-start pages and the whole self-check, cutter calibration included (recipe k2-stock, 2026-12-04); with both chips simulated: homing, mesh, input shaping, a print |
| K2 Plus (F008) | Allwinner T113 | not started | its screen and belt-tension modules are there; missing are its Broadcom Wi-Fi chip on this board and closed-loop Z motors |
| **K3 (F039)** | **Allwinner T113** | **works** | boots from NAND, Wi-Fi, both controller chips on Creality's firmware, homing, nozzle changes, the whole first-start self-check by the recipe k3-stock (offsets of all four nozzles included), its CFS nano feed unit (as a model, or as its own firmware in an emulated chip) and spool tags, Creality's four-colour Benchy to "Print completed"; with both chips simulated: homing by the motors' stall and the tool head's knock, mesh, a print, but not the self-check, whose nozzle offset calibration uses eddy sensor scans the simulated chips don't have. New printers start with emulated chips (since 0.1.25) |
| **SPARKX i7 (F022)** | **Allwinner T113-S4** | **works** | 640 x 480 interface, Wi-Fi, LED strip and CAN controllers, three controller chips, Klipper ready, the first-start pages and the whole self-check (recipe sparkx-stock, 2026-12-05); a CFS nano and a CFS lite on its CAN bus |
| SPARKX i8 (F030), on the i7's board | Allwinner T113-S4 | works, with Creality's own limit | the i7's firmware with the i8's identity: Klipper ready, the four-way selector, the first-start pages and the self-check except cutter calibration (Creality's configuration asks for a position between -25 and -35 and tests min <= x <= max: nothing passes), a print to completion |
| SPARKX i8 (F030), on its own board | Allwinner T113-i + its RISC-V core | partly | boots from NAND to its interface, our adb in its UBIFS overlay; Klipper ready with Creality's controller firmware on the emulated RISC-V core; nothing yet drives that core's pins (no homing, bed heating or print) |
| mBox (F038) | Allwinner T113 | not started | its storage (SPI-NAND, UBIFS - the launcher reads and writes it now) and its Wi-Fi chip are there, from the K3; the board itself is not set up |
| Ender-3 V3 Mega (F027) | Allwinner T113 (the Hi's mainboard) | blocked | its update carries no firmware for its controller chips |
| **Sovol SV08** | **Allwinner H616 (64-bit)** | **works** (simulated chips, 2026-12-04) | Sovol's own image and chip firmware: Klipper on both STM32F103 chips over USB, gantry levelling, Z offset, bed mesh, Sovol's Benchy printed to the end twice, the knob LCD with its knob in the window, the optional HDMI touch screen (a framebuffer stands in for the display engine) |
| **Snapmaker U1** | **Rockchip RK3562 (64-bit)** | **works** (2026-12-03; simulated chips 2026-12-05) | made from Snapmaker's own update file (fetched and checked): its screen by touch, Wi-Fi, its five chips on Snapmaker's firmware, tool changes through all four heads, the whole first-start "Device Calibration" (recipe u1-stock), a one- and a two-colour test print to "complete"; Snapmaker's own updater from a USB stick (the chips re-flashed through their ROM's loader, the other slot written); the community's Extended Firmware, and AFC's build of it, by recipes; a Creality CFS on a USB to RS-485 adapter feeding a tool head under AFC (recipe u1-afc-cfs, 2026-12-06). Not simulated: the feeders' motors, the purifier, the camera, the spool tag readers |
| **QIDI Plus 4** | **Rockchip RK3328 (64-bit)** | **works** (2026-12-09; mainboard chip simulated, and emulated) | QIDI's eMMC image (you supply it) and Klipper v0.12.0-65 built from source for its two chips: Klipper ready, homing, Z_TILT_ADJUST on its two Z motors, the filament width sensor, a short print through QIDI's own PRINT_START (nozzle wipe, 9 x 9 bed mesh) to the end - with the mainboard chip simulated, and again with it emulated. Our adb over its network (2026-12-10). Its touch screen simulated (our model of the panel, the default for new printers; `screen=emulated` runs the panel's own firmware): taps, QIDI's offline update of the screen program, a print to the end and an hour's run (2026-12-11). The chamber heater not brought to temperature. |
| **FlashForge Creator 5 Pro**, Creator 5 - on OpenCreator | **Ingenic X2600** | **works** (2026-12-04; simulated chips) | made from a printer's eMMC image with OpenCreator (Kalico) on it - you supply it: FlashForge publishes no firmware to download. The four chips on OpenCreator's Kalico builds, Klipper ready, homing, four-tool changes, FlashForge's tool-offset calibration, eddy probes and bed mesh, heaters, a two-tool print, Wi-Fi (its own RTL8821CU), its camera, buzzer, doors and accelerometer. Not run yet: FlashForge's own stock firmware |
| **Creator 5, Creator 5 Pro from OpenCreator from Scratch** (OCFS) | **Ingenic X2600** | **works** (2026-12-05; simulated chips) | made from OCFS's package alone, no FlashForge file: an erased eMMC and four erased chips; the first start flashes the chips through their boot loaders, downloads and installs, restarts on its own and reaches Klipper ready (recipes creator5-ocfs and creator5-pro-ocfs, about 1 h each, on OCFS development packages); then G28 and a two-tool print to complete. Each model has its own package, which tells the printer its model; until OCFS publishes those (0.1.1), build the package and give it to `create` |
| Your own Klipper printer on a **Raspberry Pi 3B** (generic-pi3b) | Broadcom BCM2837 | **works** (2026-12-09; Wi-Fi 2026-12-11) | MainsailOS 3.0.2 with a BTT Octopus on USB: Klipper ready, a short print; on Ethernet or on its own Wi-Fi (BCM43438), set up at create as Raspberry Pi Imager would; a reboot from inside the Pi |
| Your own Klipper printer on a **Raspberry Pi Zero 2 W** (generic-pi02w) | Broadcom BCM2710A1 (RP3A0) | untested (2026-12-12) | MainsailOS 3.0.2: Wi-Fi (43436P) joined, Mainsail, Klipper ready, a short print with homing (fast heating) with a BTT SKR Pico (RP2040) on its USB port (also after three reboots from inside the Pi) or on its header UART (emulated or simulated), and with a BTT Octopus on USB, straight in or behind a hub. |
| Ender-3 V3 Neo, K1 Max 2025, K1C 2025 | Ingenic X2600 | blocked | their kernel and Creality's own programs are encrypted with a key the printer holds (HANDOFF, "K1C 2025") |

Which printers are Allwinner was read from Creality's public firmware catalogue and from the
packages themselves (2026-11-29), and what each needs from its device tree and its Klipper
configuration. Those marked "not started" have not been run. The X2600 is modelled for the
Creator 5, but Creality's X2600 printers - the Ender-3 V3 Neo and the "2025" K1 Max and K1C -
stay out of reach: their kernel and Creality's own programs (the interface among them) are
shipped encrypted with a key the printer holds, so they cannot be run as shipped (HANDOFF, "K1C
2025"). The K2 SE's update is a password-protected archive and was not looked into.

All of them are in the launcher's list (below); it shows only the printers known to work
unless "Show untested printers" is ticked, and for those it cannot run yet it explains why
(`scribbler models --all` on the command line). Machine descriptions (the printer's boards,
chips and parts as a netlist, `scribbler hw`) are shipped for the Ender-3 V3 KE and V3 SE, the
CR-10 SE, the K1 family (and the K1 Max on the CFS-C line), the Hi, the K2 and K2 Pro, the
SPARKX i7 and the Creator 5 and 5 Pro (host/core/parts/printers/).

### Not tested

- **Windows and macOS, by people.** The release packages for both are built and started on
  GitHub's machines at every release, and a printer's speed is measured there after it (the
  "printer speed" workflow: a Creator 5 from OCFS through its first start, on Linux, Windows
  and macOS). On macOS (Apple silicon, macOS 26) scribbler was built from source and tried on
  2026-12-02: the launcher, and an Ender-3 V3 KE, a CR-10 SE, a K1 and a K1C on the CFS-C line
  made from fetched firmware and started to their login prompt, each with Creality's boot
  loader and with nocryboot; nothing printed. On Windows a user has run printers from the
  packages since 0.1.17; what was reported - every printer at a twentieth of real speed, and a
  Creator 5 Pro whose mainboard chip fell behind - was traced in the code and changed in 0.1.19
  and 0.1.20, without a Windows computer here to confirm it. Not looked at on either system:
  the terminal tabs, the Files tab, the USB and CAN links between emulators.
- **Against real hardware.** The emulated filament units (CFS, CFS nano, CFS lite, the K3's tag
  board) answer the printers' own unmodified software, but none has been compared with a real
  unit; their mechanics (lengths, speeds, the cam) are partly assumed. The resonances the
  accelerometers measure are guesses, not any printer's (see "Resonances"). The adb daemon
  nocry-adbd is tested against the stock adb client on TCP and in emulated printers; its USB
  side has not run on a real board yet.
- **FlashForge's own firmware on the Creator 5.** Seen only with OpenCreator and OCFS (Kalico);
  OCFS itself has not been run on a physical printer.
- **The Ingenic printers** were re-tested on 2026-12-01 (see the table and HANDOFF, "The
  Ingenic printers re-tested"); prints from the K1 family's screens and over the LAN protocol,
  not a long print on the K1C or CR-10 SE.
  Their development services (Shell, adb, Files) were seen on a KE, a K1 and a CR-10 SE
  only; the K1 Max and K1C have the K1's board and firmware and were not tried.
- **Timing on a busy computer.** A printer is several emulators whose clocks must agree. Time
  slows down automatically, as far as needed (at most 20 times), when a chip's emulator falls behind,
  when the board's emulator stalls or gets less of this computer than its processors would take,
  when Klipper on the board runs late, and as a deadline of Klipper's between two chips comes
  near; the status bar shows which ("a chip fell behind", "your computer is busy", "printer's
  computer busy", "keeping chips in sync"). No printer has a fixed slow-down; `slow`,
  `busy_slow` and `probe_slow` remain as floors a user can set for a slow computer. The rules
  are in docs/fidelity.md, "Time on a busy computer". Tested with nothing set: the K1's, the K1
  Max's and the K1C's input shaping; the SV08's homing, gantry levelling, mesh and a short
  print; the CR-10 SE's whole self-check; a K3's start and its homings by the knock, also with
  the computer deliberately loaded; the i8's X homing 10 of 10; a K1C homing with a program
  busy on the printer's own computer. Not good enough yet: the i8's homing with the computer
  loaded on purpose (fourteen busy programs: 1 of 10). The slow-down measures the emulator
  against itself; the speed of a real printer's computer was not measured.
- **Listed and never started:** the K2 Plus and the mBox.
- **Built-in cameras** are fitted where the real printer has one (the K1C and K1 Max, the Creality
  T113 printers, the Creator 5; more in "A webcam that shows the printer" below); a USB webcam that shows the simulated
  printer can be attached to any printer.

## Getting it

**Download.** The releases on GitHub (github.com/destinal/scribbler/releases; pre-releases for
now, the newest v0.1.20 of 2026-12-06) carry three packages, each with the emulators, the window
and the command line:

- Linux: `scribbler-VERSION-x86_64.AppImage` - make it executable and start it.
- Windows: `scribbler-VERSION-windows-x64.zip` - unzip it anywhere and start `scribbler-gui.exe`;
  nothing is installed.
- macOS (Apple silicon): `scribbler-VERSION-macos-arm64.dmg` - not signed by an Apple developer,
  so its first start is refused; allow it under System Settings, Privacy & Security, "Open
  Anyway".

`SHA256SUMS` beside them has their checksums, and `scribbler version` shows which version is
running. No maker's firmware is in the packages: creating a printer downloads it from the maker,
or uses a file you have.

**Build from source.**

    ./build.sh                                   # the emulators: fetches QEMU 11.1.3, adds the machines, builds
    (cd host && cargo build --release)           # the library and the command line
    cmake -S gui -B gui/build -DCMAKE_BUILD_TYPE=Release && cmake --build gui/build -j
    gui/build/scribbler-gui                       # --show PRINTER: with that printer's window; --start PRINTER: switched on, too
                                                 # (macOS: gui/build/scribbler.app/Contents/MacOS/scribbler)

`.github/workflows/release.yml` builds the three packages the same way for each tagged release.

## Getting started

When you have no printers yet, the launcher opens on a setup wizard (later: File > "Set up a
printer…"). It has five steps, and each one explains what it does and why:

1. **Your computer**: processor, memory, free disk space in the printers folder, the emulators,
   timing precision (a 15-second test that keeps running while you continue), whether the
   makers' download servers are reachable, USB access and, depending on the system, desktop
   notifications, antivirus or macOS quarantine. Nothing on your computer is changed; if
   something needs fixing, it tells you what to do. Only too little disk space for the chosen
   printer stops you.
2. **Printer**: the models that work, what each one needs, where its firmware comes from
   (downloaded from the maker, or a file you provide) and whether it has a recipe.
3. **Firmware**: downloaded from the maker with live progress and verified before it's kept. An
   interrupted download picks up where it left off (proxies: `HTTPS_PROXY`, `ALL_PROXY`, or the
   system setting on Windows and macOS; `NO_PROXY` lists hosts to reach directly). A file you add yourself is verified if it has the name
   of a file scribbler knows.
4. **Build**: the model's recipe runs a new printer through its first-run setup screens and
   self-test once, and saves the result as a golden printer (about half an hour). It runs as its
   own process, so it keeps going if you close the wizard or the launcher; the list shows it
   under "Being created". Or just create the printer, which then starts at its first-run setup
   screens.
5. **Done**: your printer, created from the golden printer in seconds, ready to start.

The same from the command line:

    scribbler doctor [--json] [--quick] [--model M] [--offline]   # step 1; exits 0 if ready, 1 on a warning, 2 on a problem
    scribbler fetch MODEL [--dry-run]                            # step 3
    scribbler setup [MODEL] [--golden|--plain] [--name N] [--yes] # all steps, asking for anything not given

## The launcher

![The launcher: the printers on the left, the chosen one's overview on the right](docs/launcher.png)

A manager for your printers, like VirtualBox for virtual machines: create a printer from its
firmware (every printer the table above calls working; the others are listed as untested or not
yet possible, with the reason), start it, and it opens in its own window. The launcher lists the
printers on the left and shows the chosen one's overview, screen, hardware, settings, files and
logs on the right. A printer's own window has its screen (the mouse is the finger), Klipper's
console, the serial console and Shell, adb, Files, USB and Tweaks as tabs, and around them
views that can be moved, floated or closed: the machine in 3D with the plastic it lays (or
flat, from above), graphs of the temperatures and of the speed against a real printer over the
whole run, the bed's shape, the controller chips, a G-code line. Layouts put them together for
a purpose ("Screen only", "Watch a print", "Test and debug") and you can save your own. Light
or dark follows the desktop, or is chosen in Preferences.

![A printer's window, layout "Watch a print": a K1C printing Creality's sample 3DBenchy, with fast heating on - its own screen, the graphs, the machine in 3D with the hull being laid](docs/printer-window.png)

The 3D view draws each model as it really looks, at its real proportions, from a description in
`gui/looks.json` (frame, base, screen, spool holders, tool head, a filament box where one is
fitted; the enclosed K1, K2 and K3 families without their panels, doors and lids, so that the
print inside stays visible); what moves - head, bed or gantry, a nozzle changer's hot
ends, the U1's and the Creator 5's tool heads, the i8's selector - follows the simulated
machine. It is Qt Widgets on a Rust library, built like [nocry](https://github.com/destinal/nocry)'s window: `host/core` knows the printers, `host/ffi` is its C interface, `gui/` the window.
Building it needs Qt 6, CMake, cargo and the emulators (`build.sh`). A printer's ext4 storage
is read and written by the library's own code (`host/ext4fs`, a separate crate); e2fsprogs is
used only by the tests, when it is installed. `gui/build/scribbler-gui --selftest out.png
[printer [tab]]` and `--selftest-window printer out.png` save pictures of the windows and exit
(the first works with `QT_QPA_PLATFORM=offscreen`; the 3D view needs a display with OpenGL).
The printers are kept in one folder (`scribbler where`); set `SCRIBBLER_WORK` to another folder
for a separate set of printers.

**Firmware and boot loader of a new printer.** Creality's firmware is downloaded from Creality
when a printer is created (the version each model was tested with, where there is more than one
line), as are Snapmaker's update for the U1 and OCFS's package for a Creator 5 from OCFS, each
checked against the size and SHA-256 this program expects; a file of your own in the
firmware folder, or named at `create`, is used instead. Sovol's SV08 image and chip firmware
and a Creator 5's eMMC image are supplied by you (their sections say where to get them). A printer
for which Creality maintains several firmware lines - the K1C and the K1 Max: the K1 family's first line
(1.3) and the CFS-C line (1.1.0.27, Linux 5.10) - offers them under "Firmware" in the New
printer dialog; on the command line each line is a separate model (`scribbler models`).
The Ingenic X2000E printers (the Nebula Pad's and the K1's families) are updated by files that
carry neither partition table nor boot loader: both come from a factory package (`.ingenic`)
of the family - one in the firmware folder, or else the family's exemplar (the Ender-3 V3 KE's,
the K1's), fetched once from Creality's releases on GitHub and checked. "Boot loader" chooses
what starts the firmware: Creality's from that package (the default), or
[nocryboot](https://github.com/destinal/nocry), the nocry project's open loader, fetched from
that project's newest release and put where the chip's boot ROM looks (`create ... boot=nocryboot`).

**How the chips run.** The New printer dialog's Hardware dial (`create ... hardware=` or
`run=emulated|simulated|mixed`) chooses whether the controller chips run their firmware in an
emulated processor or are simulated; simulated is offered for the models proven that way (the
table's "simulated chips"). A new printer of a model proven that way is created with its chips
simulated, unless you choose otherwise: the Ender-3 V3 KE, CR-10 SE and Ender-3 V3 SE, the K1,
K1C, K1 Max and K1 SE (the K1C and K1 Max also on the CFS-C line), the Hi, K2 and K2 Pro, the
SV08, the Snapmaker U1, the QIDI Plus 4 (its mainboard chip; the tool head's stays emulated) and
the Creator 5 and Creator 5 Pro where their chips hold Klipper builds (FlashForge's own firmware
can only be emulated). The other models are created with emulated chips: the Ender-5 Max and K3
(taken off that list; choosing simulated there says why), the Ender-3 V4, SPARKX i7 and i8, the
Creator 5 models on OpenCreator from Scratch and the generic printers. A chip with no program of its
own (the Ender-5 Max's leveling board on Creality's firmware) or with no emulated model yet (the
EBB36's STM32G0B1) is always simulated. `scribbler hw ID run CHIP|all emulated|simulated`, or
the Hardware page, changes it later, one chip at a time if you like; it
takes effect at the next start.

A simulated chip uses the Klipper dictionary of its own program. To make it use another
build's - for example the one in a real printer's chip - choose that firmware file:
`scribbler hw ID run CHIP simulated dict=FILE` (on the Hardware page, "Simulated, from a
file..."). FILE is a chip program (.bin, .hex or .uf2) and is checked at once: it must hold a
Klipper dictionary for the same chip family (on the Creator 5, an OpenCreator build for the
same board: FlashForge's own firmware is refused, the simulated chip has no model of it). A copy
is kept in the printer's folder; the printer's disk and the chip's flash are not touched. The
window and `status` say "simulated with the dictionary from FILE"; `run CHIP emulated`, or
simulated without `dict=`, undoes it. Simulated is refused at once when the chip's own program
has no dictionary (a program written only in part, or one that is not Klipper).

![The Hardware page of a Creator 5 Pro: its four chips simulated, the parts on each, how each chip is run](docs/hardware-page.png)

What the machine is made of - its boards, the parts on their connectors, the mechanics - is one
file for each printer, `machines/ID/hardware.json`. [docs/hardware-file.md](docs/hardware-file.md)
is its reference: every key, the parts library, the commands that change it, and how a file is
drafted from a `printer.cfg`. That file is the only description of the hardware. A `printer.cfg`
is read once to draft it, and afterwards only checked against it and asked for the few values
the firmware sets itself (microsteps, calibration results). A printer made by an earlier version
is given its file at its next start, and the start says how it went.

`host/target/release/scribbler` does the same from the command line (`scribbler help`); a
started printer is its `run` command in a separate process, so printers keep running when the
window is closed.

- **A printer matches its firmware until you fit parts.** Fitting a part works as on a real
  machine: a part on a connector or a free pin, and lines in the printer's `printer.cfg`.
  scribbler does the first: `scribbler hw ID add NAME = TYPE on WHERE` or the Hardware page puts
  the part into the hardware file, and it is on the simulated board from the next start. You add
  the lines yourself: `scribbler hw ID export-config PART [--out FILE]` (the Hardware page's
  "Export the config lines…") writes them out on this computer. scribbler never writes the
  printer's configuration or Klipper's files, so until you add the lines the firmware does not
  know about the part; the config check (`scribbler hw ID lint`, and each start) points that
  out. Probes, a BTT Eddy and a webcam are fitted with `scribbler attach` (sections below).
- **Things you can do to a running printer** (the window's "At the printer" menu and panel):
  take the filament out, open a door, tilt or bow the bed, work a filament box. What can go
  wrong with a part - an unplugged thermistor, a broken heater, a stalled fan, and more - is
  under **Faults** (section below). The firmware reacts as it would on a real printer: with the
  nozzle's thermistor unplugged the KE shows Creality's "key:2509 Sensor temperature exception".
  Also: pause and resume, restart, power off, screenshots, the printer's own web page.
- **A terminal on the board's serial ports.** The middle of a printer's window has tabs:
  **Screen**, **Console** (the board's Linux serial console: its boot messages and its login
  prompt) and, on a printer made with `shell=on` (the Hi, K2 and SPARKX i7's board,
  the SV08, the Ingenic printers' Nebula Pad - ttyS5 - and K1 board - ttyS3), **Shell** - a
  root shell of our own on the board's spare UART. They are real
  terminals: colours, full-screen programs (`vi`, `top`), scrollback (wheel, scroll bar,
  Shift+PageUp), selecting with the mouse, Ctrl+Shift+C / Ctrl+Shift+V, Shift+Insert. A serial
  line does not carry the window's size; the right-click menu's "Tell the far end this size"
  types `stty rows R cols C` on request. With the printer off, a tab shows the end of the
  last log, greyed. `scribbler console ID [shell]` opens the same port in your own terminal
  (Ctrl-] leaves). The emulator serves one terminal at a time on a port: the window takes a
  port when its tab is first opened and keeps it until it is closed, and anyone who comes second
  is told who has it. Printers started before this feature existed get it at their next start.
  A printer made with **developer access** - the "Developer access (adb and a root shell)"
  box of the New printer dialog (ticked by default; the launcher's Preferences remember the
  last choice), or `create NAME MODEL shell=on` - has our adb service and that Shell. adb
  is on for every new printer unless it is created with `adb=off`: scribbler's small adb service
  (nocry-adbd) and what starts it at boot are installed on the printer's disk, and the status
  lists it under "Tweaks on" as a change to the disk. It
  can only be chosen when the printer is created (`set ID adb=...` is refused); a printer created
  with `adb=off` has nothing of ours on its disk. The box is greyed, with the reason, for a
  model that cannot have it, and says what else it changes: on the Snapmaker U1 it turns
  on Snapmaker's debug mode (an IP address and a status line on the screen, and changes to
  the system persist); on the Wi-Fi printers adb comes over the serial line at once, and
  over the network once Wi-Fi is joined.
  A printer made with the adb service (`create ... adb=on`: the Hi, K2, SPARKX i7's board,
  the K3, which has no Shell, the Ingenic printers - Ender-3 V3 KE, CR-10 SE, K1, K1 Max,
  K1C, the Creator 5 (over its network) - the SV08, the U1 and the QIDI Plus 4 (over its network)) also has an **adb** tab: a shell through that service in
  the same terminal, connected only when you press its "Connect". The launcher speaks adb's
  protocol itself - no adb program is needed - and your own `adb connect 127.0.0.1:PORT`
  works alongside it (PORT is `adb_port` in `scribbler status ID`, and in the launcher's
  Overview). Printers get their adb ports from 5605 up (adb over the spare serial line: from
  5655 up), never 5554-5585: that is where adb looks for Android emulators by itself, and a
  printer listening there showed up in `adb devices` as "emulator-5554 offline". A printer
  made by an earlier version that has a port in that range gets a new one at its next start,
  and the start says so. `scribbler adb ID` opens that shell in your own terminal; `scribbler adb
  ID COMMAND` prints a command's output, its errors on standard error, and returns its exit
  status as `scribbler`'s. The shell is sent the window's size, and again whenever it changes.
  The daemon put on the printer is nocry-adbd, from the [nocry](https://github.com/destinal/nocry)
  repository's `tools/adbd` (MIT). The release packages carry it for each of the printers'
  processors - `tools/nocry-adbd-arm`, `-mipsel` and `-aarch64` beside the programs (in the
  macOS bundle `Contents/Resources/tools`), with `nocry-adbd.txt` naming the nocry commit
  and the zig they were built with, and the licences - and `adb=on` picks the right one for the
  model: nothing to build, no file to name. `scribbler where --tools` lists the ones it
  would use and where it looks. The services are put into a printer's storage by the library
  itself, on Windows as elsewhere.
  Alternatively, use your own build: name it with `adb=FILE` (or `$SCRIBBLER_ADBD`), or put it
  into `<work>/tools/` under those names, where a build from source looks:
  `tools/hi/build-adbd.sh [NOCRY/tools/adbd] OUT` for the printers' ARM, `--mips` for the
  Ingenic printers, `--aarch64` for the SV08, the U1 and the QIDI Plus 4 (it needs
  [zig](https://ziglang.org/download/), on Linux, macOS and Windows alike; the script tells
  you what to type on Windows); `tools/package-adbd.sh COMMIT OUT` builds all three from a commit
  of nocry, as the release workflow does. `create` refuses a daemon built for another kind. It has
  no password or key: whoever reaches the port is root on the printer, which is why it
  listens only on the emulator's private network.
  On the Ingenic X2000E printers adb goes over a spare serial line from the first seconds,
  and over the printer's own network as well: with Ethernet (`set ID network=ethernet`, on the
  K1 family) from about 20 s after the start; with Wi-Fi once the printer has joined the network
  "scribbler-open" (or "scribbler") on its screen (in the first-start pages, or later in its
  settings: it rejoins automatically after that). Their daemon and its start-up script go into the
  system's overlay partition (rootfs_data) when the printer is created; a factory reset from the
  printer's screen removes them. On Creality's CFS-C line, whose system is inside its kernel,
  the start-up scripts are put into the kernel's initramfs by rebuilding the kernel image on the
  printer's own disk; its console also has a root shell of Creality's (the Console tab).
  Printers created before 2026-12 have android-tools' old adbd and keep it until they are
  re-created: no window size, no exit status, and file copies at about a sixth of the speed. It
  can be replaced in place while such a printer runs - with the script's build in a file
  named `nocry-adbd`: `scribbler push ID nocry-adbd /tmp`, then
  `scribbler adb ID 'chmod 755 /tmp/nocry-adbd && mv /tmp/nocry-adbd /usr/bin/nocry-adbd'`
  (on a K3 made with `adb_via=stick`: push it to `/mnt/exUDISK/.test` instead, its USB stick), then switch the printer
  off and on; the script's build listens on port 5555 on its own when the old service starts
  it without options.
  A tab has one shell: when you leave it with `exit` the tab shows this, and "New shell" starts
  another below a line (the old screen stays readable); "New shell tab" opens one more shell
  at the same time in its own tab ("adb 2", ...), on the same connection.
  Such a printer also has a **Files** tab: this computer's files on the left, the printer's
  on the right (path bars, "Places" with the printer's G-code, configuration and log
  folders, hidden files, sortable columns), on that same connection. Upload and Download copy
  the selection - folders with everything in them - as do drags between the two sides and files
  dropped on the printer's side from the desktop's file manager; New folder, Rename, Delete
  (it counts first and asks) and Copy path work on the printer's side. Copies are listed
  below with their progress and can be cancelled; anything not copied stays in the list with
  the printer's own error ("Read-only file system"). For a file that already exists you are
  asked: replace, skip, the same for all, or stop. From a terminal: `scribbler ls ID [PATH]`,
  `push ID LOCAL... FOLDER`, `pull ID REMOTE... FOLDER` (`-n` skips files that already exist),
  `rm`, `mv`, `mkdir`. Good to know: copies go at about 2-3 MiB a second through the
  emulated USB network adapter (20 MiB in 7-12 s; on the Ingenic printers through their own
  network, 5 MiB in 1-4 s; about a sixth of that with the old daemon
  of printers made before 2026-12); an upload replaces a file in place, so cancelling in the
  middle of replacing one leaves neither the old nor the new file complete (a download is
  written next to its destination and moved there when complete); a link to a file is copied as the file, links to
  folders are not followed. With the old daemon also: uploaded files end up writable by
  everybody, sizes of 4 GiB or more are shown wrong and such files are not sent. Dragging
  from the printer's side out to the desktop is not offered (Download into the folder shown
  instead).
- **Closing the launcher:** with printers running it asks first. "Close, keep them running"
  closes the launcher and leaves the printers running; the next launcher lists them as running
  and can show, stop and talk to them. "Power all off and close" switches them off first.
  A launcher that crashes or is killed takes the printers it started with it (they are tied
  to it until it is closed properly), so no emulators are left running that you did not ask
  for; printers started with `scribbler start` from a terminal are tied to nothing. There is one
  launcher per printers folder (`$SCRIBBLER_WORK`, see `scribbler where`): starting it again
  brings the open one to the front, and shows a dialog if the open one is a different build or
  does not answer. `scribbler-gui --show ID` / `--start ID` from a script are handed to the
  open launcher; exit status 3 and a message on standard error if it does not answer.
- **Network:** Ethernet on the boards that have the socket (K1 Max, the default there; both
  at once with `network=both`), and as a choice on the K1 family, whose firmware loads the same
  driver; Wi-Fi on the others (not on the SPARKX i8's own board), through the emulated Wi-Fi chip of each board (Broadcom,
  AIC8800DC, RTL8189FS, the Creator 5's RTL8821CU on USB): the networks "scribbler" (WPA2,
  password `scribbler`) and "scribbler-open". A Creator 5 can have a USB Ethernet adapter
  instead (`network=ethernet`), which the real printer does not have. The printer's own web
  page, Moonraker and adb are put on ports of this computer (`scribbler status ID`).
- **Windows and macOS:** the window, the library and the emulators are written for them
  (sockets as local ports on Windows, the emulators' shared files through one portable
  helper), and each release has a package for both (see "Getting it"). What has been run
  there is under "Not tested". Mods, uploads, developer access and reading a switched-off
  printer's storage need no `debugfs`, which Windows never had: `host/ext4fs`.
- **A printer that is slow on Windows:** `scribbler timing --emulators` (about half a minute, no
  firmware needed) prints how precise the computer's timers are, what a message between two
  emulators costs, and how two chips' emulators keep time at rest; send that table with a
  report, along with what the window's status bar says while it is slow ("keeping chips in sync",
  "printer's computer busy", ...). On Windows the emulators, the printer's process and the
  window ask for a 1 ms clock tick, wait on high-resolution timers and decline Windows 11's
  throttling of programs without a visible window, and the board's share of the computer is
  calculated from its processor cycles, not from Windows' 15.6 ms clock ticks (since 0.1.19: before,
  every printer could run at a twentieth of real speed while it moved) - written from the code;
  its fallback was tested under Wine, but it has not yet been measured on a person's Windows PC (the release
  workflow prints the same table on GitHub's machines). **On macOS** a program's timers are
  delayed by a fraction of the requested time that depends on who started it, and the emulators'
  main loop waited in whole milliseconds, so a printer's emulators slowed down the printer's time. Measured on GitHub's macOS machine
  (two chips at rest, their clocks against real time): started by the application 0.84 before
  and 1.00 now; started from a launchd job's shell 0.09 before (11 times slow) and 1.00 now. The
  emulators now wait on timers that macOS does not delay (`SCRIBBLER_MAC_TIMING`: letters for
  the parts, `wr` unless set, `0` for none; see `qemu/hw/misc/scribbler_darwin.h`). Nobody
  has yet measured a person's Mac: the table has a row for every part, and Help > "Measure
  this computer's timing" in the window measures with the printer started the way the window
  starts it - which differs from starting it from a terminal. Send both tables with a report. If the antivirus scans the
  printers' folder (`scribbler where`) as the emulators write to it, excluding that folder
  from real-time scanning is worth a try: a printer's `disk.img` is written all the time.

## USB sticks

A printer's USB socket takes sticks that are files or folders of this computer, while it runs
(the firmware sees a stick being put in: Creality's screens list it under "USB drive") or
for its next start. In the printer's window: the **USB** page. On the command line:

    scribbler usb ID                               what is plugged in
    scribbler usb ID plug FILE|FOLDER [ro] [raw] [name=LABEL] [size=SIZE] [wait]
    scribbler usb ID new SIZE [name=LABEL]         a blank FAT32 stick, kept in the printer's folder
    scribbler usb ID unplug SLOT|NAME|PATH

Sticks are remembered with the printer until they are unplugged, and are in `status`.

- **A file** is a stick's image, used unchanged (raw). With `ro` the file stays untouched: the
  printer can write, and what it wrote is discarded when the stick comes out. A file that
  another printer has plugged in is refused.
- **A file that is not a stick's image** - a firmware update's `.bin`, G-code, a `.3mf`: one
  with no partition table or file system at its start - is put onto a new FAT32 stick as its
  only file, and you are told so (the window asks first). The file is only read; what the
  printer writes to that stick is discarded when it comes out. `raw` plugs such a file in
  unchanged anyway. To install a firmware update from the printer's screen, this is the stick to use.
  On a Snapmaker U1 (Settings > About > Firmware Version > Local Update) the update then runs
  as on the real printer: Snapmaker's updater re-flashes the five chips through their ROM's USB
  loader (played by the emulator; what they receive is kept in the printer's `chip-flash` folder),
  writes the other slot of the storage and restarts, and the printer starts from that slot -
  Snapmaker's own files and the community's Extended Firmware alike, newer or older.
- **A folder** becomes a FAT32 stick made by this program (one partition, long file names;
  no other tool is needed), as large as the folder plus 1 GiB, or `size=`. FAT32 cannot hold
  a file of 4 GiB or more: such a file is left out, with a warning, as is a name FAT cannot
  hold. The stick is rebuilt from the folder each time it is plugged in and at every start.
- **Copying back.** When a folder's stick is unplugged, or the printer is switched off, what
  the printer wrote goes back into the folder (not with `ro`). The printer's Linux is first
  asked to unmount the stick - through our adb, on a printer created with it; without adb the
  stick is simply pulled. FAT has no journal, so nothing can be replayed: the stick's
  file system is checked as it stands, and if it is not consistent **nothing is copied**, the
  image is kept (`usb/SLOT-kept.img` in the printer's folder) and `unplug` ends with status 2.
  Otherwise: files that are new on the stick are copied into the folder; files the printer
  changed replace the folder's, if the folder's are unchanged since the stick was made; where
  both changed, the printer's is put next to the folder's as
  `NAME (from the printer).EXT`. **Nothing in the folder is ever deleted** - a file the
  printer deleted stays. Names on the stick that are not valid file names here are left on it.
- **Where it goes:** each board's socket for a stick (`boards.json`, "usb"), alongside the chips
  that are on USB (the U1's heads, the SV08's) and the development stick, which keep their
  own ports. The K1 family's and the Nebula Pad's boards get their USB controller
  (`usb=on`) at every start for this.
- exFAT sticks are not made here; an exFAT image of your own can be plugged in as a file.

### This computer's own USB devices

A real device of this computer - a stick, a camera, a serial adapter - can be given to a
running printer: the emulator (QEMU's usb-host, through libusb, which the packages carry)
takes it over, and this computer loses it until it is unplugged from the printer or the
printer stops. Never automatically, and at the next start only with `keep`.

    scribbler usb ID pc                            this computer's devices, and whether each can be given
    scribbler usb ID plug pc:154b:1006 [keep]      by vendor:product, or by place: pc:BUS.PORT (pc:2.8)
    scribbler usb ID unplug pc1

In the window: the USB page's second list. Refused unless `--force` (command line only):
keyboards and mice, hubs, a disk with something mounted (the mounts are named) or that the
system runs from, a network adapter that is up. What each system allows:

- **Linux:** you need permission on the device's node (`/dev/bus/usb/BBB/DDD`). For a device
  you have no permission on, **Allow access…** in the window (or `scribbler usb ID allow pc:154b:1006
  [always]`) asks for the administrator's password with your desktop's own dialog (polkit's
  `pkexec`, as KDE or GNOME ask) and gives it to you - "This time": an ACL for you on that node
  until the device is unplugged (`setfacl -m u:UID:rw /dev/bus/usb/BBB/DDD`); "Always for this
  device": a udev rule for its vendor:product (`TAG+="uaccess"`) appended to
  `/etc/udev/rules.d/70-scribbler-usb.rules` under a line of ours, then `udevadm control
  --reload` and `udevadm trigger` for that device, so no unplugging is needed. Each command is
  its own `pkexec`, so "Always" may ask up to three times; the dialog says "Authentication is
  required to run a program as another user" with the command in its details. `usb ID allowed`
  lists what it allowed, `usb ID forget 154b:1006` (or "Always allowed…" in the window) removes
  only its own lines again. Only argument vectors built from numbers reach these commands,
  never a device's own name; keyboards, mice, hubs and the system's disk are refused before
  anything is asked. Without pkexec or a password dialog (a bare window manager, a container),
  the commands to run as root are shown instead; a closed dialog changes nothing. The kernel's
  own driver gets a device back after the printer.
- **Windows:** libusb can take a device only where the **WinUSB** driver is on it. Put it
  there with [Zadig](https://zadig.akeo.ie) for that one device; Windows' own driver then no
  longer has it (a disk no longer shows up as a disk in Windows) until you remove the device
  with its driver in the Device Manager and plug it in again. The list shows which driver each
  device has.
- **macOS:** storage, keyboards, mice and some cameras cannot be released without root; giving
  one of those to a printer fails, with the emulator's error. Other devices work as on Linux.

A real device answers in real time; a printer that runs slowed ("speed" below 100 % in the status
bar) does not, so a device with tight timing may misbehave then. Written from the code and
tested on Linux with a USB stick; Windows and macOS are untested.

## Adapters and filament units on any printer

A printer here can be given hardware its maker never sold it with: a **USB-to-RS-485 adapter**
in its USB socket, and a **Creality CFS** filament box on that adapter's line - on any model.
This is for people who write the software for such a combination: scribbler provides the
hardware (the adapter as the printer's kernel sees a real one, the box answering on the bus);
the program on the printer that speaks to the box is yours.

    scribbler attach ID                            what is plugged in, and what the printer's Linux made of it
    scribbler attach ID usb-rs485 [chip=ch340|cdc-acm|ft232r|cp2102] [name=NAME]
    scribbler attach ID cfs [to=NAME] [kind=model|firmware] [slots=A=pla/FF0000/80,B=none] [feeds=t0|none] [tube=MM]
    scribbler attach ID buffer on=t0 (advance=PIN trailing=PIN | fps=PIN) [travel=MM]   a buffer in that box's tube
    scribbler attach ID usb-can [name=NAME] [bitrate=500000]
    scribbler attach ID can-connector              the U1's own CAN connector as a bus
    scribbler attach ID klipper-toolhead [to=BUS]  a Klipper toolhead board on a CAN bus
    scribbler can ID BUS send 123#DEADBEEF | dump | bitrate N
    scribbler detach ID NAME                       an adapter (with its units) or one unit
    scribbler attach --list                        adapters, chips, units, each printer family's kernel drivers

- **The adapter** is one of the chips real adapters are built with, with its USB identity and
  its vendor's protocol: CH340 (1a86:7523), CDC ACM (1a86:55d3), FT232R (0403:6001), CP2102
  (10c4:ea60). Plugged into a running printer its kernel sees the cable at once; otherwise at
  the next start. Without `chip=` it is the first chip the printer's kernel has a driver for; a
  chip it has no driver for is refused, with a list of the ones it has (`force` plugs it in
  anyway):

  | Printers | Kernel | Drivers for adapters |
  |---|---|---|
  | K1, K1C, K1 Max, K1 SE (stock) | Linux 4.4.94 | ch341, cdc_acm |
  | K1C / K1 Max on the CFS-C firmware | Linux 5.10.186 | cdc_acm (no ch341) |
  | Hi, K2, K3, Ender-3 V4, SPARKX (T113) | Linux 5.4.61 | ch341 (no cdc_acm) |
  | Sovol SV08 | Linux 5.16.17 | ch341, cdc_acm, ftdi_sio, cp210x (modules) |
  | Snapmaker U1 | Linux 6.1.99 | ch341, cdc_acm, ftdi_sio, cp210x |

- **The box** is `kind=model` (our model of a CFS answers the bus; attached to a running
  printer at once - the adapter is pulled and put back) or `kind=firmware` (Creality's own box
  program in an emulated chip, from the next start; the program is taken from a Creality Hi's
  or K2's firmware package unpacked on this computer - create such a printer once). Up to four
  on one line. A CFS has no address switch: whatever talks to the boxes assigns the addresses.
- **The person at the box**: boxes are numbered after the printer's own, so
  `scribbler control ID cfs1a=out|in|empty|jam|clog|ok`, `cfs1=off|on` and the `"cfs"` of
  `scribbler status ID` work as for a Hi's box.
- **Watching the bus**: every byte on the line, with the machine's time and its direction
  (`>` from the printer, `<` to it), is in `run/NAME.tap` in the printer's folder; a firmware
  box's own console is `run/aboxN-console.log`.
- **Filament**: without `feeds=` an attached box runs electrically only - motors, switches,
  tags, its own state - and the filament it feeds reaches no tool head. With `feeds=t0` (since
  2026-12-06) its outlet goes through a tube of `tube=` mm (1500 on the U1, 1100 elsewhere) to
  that head: the box's hub pushes the filament along it, the head's filament sensor trips when
  the tip arrives, the extruder takes it once it is in the gears, and a retract pulls it back.
  Several boxes into one head meet at a joiner (only as our model, on one bus). `attach ID
  buffer` puts a buffer into that tube - two switches or a pressure sensor on free pins, for
  AFC's `pin_tool_start: buffer` - and `attach ID` shows the lines for AFC's configuration,
  which you add yourself. What was chosen and what was left out (lengths, a rigid filament, no tip
  forming, no cutter on this path): docs/fidelity.md, "The filament path from an attached box".
  A printer's own boxes (`cfs=`) are joined to its machine as before.
- **In the window**: the USB page, under the sticks - "Add adapter…" (the chips this
  printer's kernel drives first), "Plug in a unit…" on the chosen adapter, "Remove", and the
  device the printer's Linux made of each adapter. An attached box's slots and spools are in
  "At the printer", like a built-in box's.

### OpenAMS: Bambu Lab AMS units on a Klipper printer

[OpenAMS](https://github.com/OpenAMSOrg/openams) joins Bambu Lab AMS units to a Klipper printer
through its Cortex Bridge. scribbler simulates the bridge (as OpenAMS's lab firmware) and the AMS
units behind it, so OpenAMS's own installer, relay and Klipper plugin run on the printer unchanged.
For now on the generic Raspberry Pi 3 printer (`generic-pi3b`); other printers are refused with
the reason (no CDC-ACM driver in the kernel, or no systemd for OpenAMS's relay).

    scribbler hw ID add-kit openams/cortex-bridge [ams=ams-2-pro,ams-ht]   the bridge, Bambu's buffer, up to four
                                                    AMS (chained in that order), a splitter and a cutter lever
    scribbler hw ID add openams-bridge              the bridge and its buffer alone
    scribbler hw ID add ams-2-pro                   one more AMS at the end of the chain (or ams-1, ams-ht)
    scribbler hw ID add cutter-lever                a cutter lever on the head (OpenAMS cuts at every tool change)
    scribbler hw ID remove ams3                     the last AMS of the chain out again
    scribbler ams ID                                the bridge, its relay, the buffer, each AMS and its bays
    scribbler control ID ams1a=pla/E53935/80/bambu:GFA00   a spool with a Bambu tag (petg/00AE42/100: no tag; none)
    scribbler control ID ams1a=out|in|empty|jam|clog|ok    the person at the printer; ams1a_tag=unreadable|ok
    scribbler control ID ams2=off|on  bridge=off|on  bridge_usb=out|in  buffer=stuck|ok
    scribbler control ID ams2_rh=55 ams2_temp=27 ams2_door=open|closed ams2_heater=overheat|ok ams2_fan=stalled|ok

- **They are parts of the printer's hardware file**, each changed like any other part
  (`hw ID set ams1 tube=1200`, `hw ID plug ams2 ams_buffer.AMS`). The chain is the cables: the
  buffer's AMS port, then each AMS's OUT port; at most four AMS on a bridge. An AMS's name is
  `ams` and a number, because its control words begin with it. Its serial number is written into
  its part when it is added; its port on the printer, `/dev/oams/<uid>`, follows from it and stays
  the same across starts and re-plugging.
- **On a running printer** the bridge, and AMS units added to or taken from the end of the chain,
  are plugged in or out at once: the bridge's roster changes and OpenAMS's relay makes or drops
  the unit's port, as with a real cable.
- **Install OpenAMS on the printer as on a real one** (`git clone https://github.com/OpenAMSOrg/openams.git
  ~/openams && cd ~/openams && ./install.sh`); its installer finds the bridge and writes oams.cfg.
  scribbler doesn't change printer.cfg. Put the cutter lever's place (`hw ID set cutter_lever ...`)
  into oams.cfg's `pre_cut`, `cut` and `post_cut` variables.
- **In the window:** the Hardware page's Add finds the kit and its parts (search "ams"), and the
  bridge's detail shows the relay, the 24 V and the AMS chain (add, unplug, change the order). The
  printer window's "Filament units" view (View > Views, or the "Filament" layout) shows the path,
  Bambu's buffer and every bay; a click on a bay changes its spool or makes something go wrong,
  with the same words as `scribbler control`.
- **New spools** come with each AMS: Bambu PLA Basic with its tags (red, black, white, grey); an
  AMS HT gets a PETG Basic. What was chosen (tube lengths, speeds, the dryers' models) and what is
  left out: docs/fidelity.md, "OpenAMS: a Cortex Bridge and its AMS units".

### A worked example: a CFS on a Snapmaker U1

    scribbler attach u1 usb-rs485          # rs485a: a CH340, the U1's kernel has ch341
    scribbler attach u1 cfs                # cfsa: box 1, our model of it
    scribbler start u1
    scribbler attach u1                    # ... the printer's Linux: /dev/ttyUSB0

The U1's kernel says `ch341-uart converter now attached to ttyUSB0`, and
`/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0` is there. A frame on the line is `f7`, an
address, the length of what follows, a flag, a command, data, and a CRC-8 (polynomial 7) from
the length on. This script asks every filament box (class `fe`) "who is there" (`a1`) and
prints the answer - run it on the printer, for instance through `scribbler push u1 who.py /tmp/` and
`scribbler adb u1 'python3 /tmp/who.py'`:

```python
import os, termios, time
fd = os.open("/dev/ttyUSB0", os.O_RDWR | os.O_NOCTTY)
a = termios.tcgetattr(fd)
a[0] = a[1] = a[3] = 0; a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
a[4] = a[5] = termios.B230400; a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 5
termios.tcsetattr(fd, termios.TCSANOW, a)
os.write(fd, bytes.fromhex("f7fe0500a1fefef8"))   # "who is there?" to the class of filament boxes
time.sleep(1)
print("reply:", os.read(fd, 64).hex() or "(nothing)")
```

    reply: f7fe1100a1010043465341000000000000000a11

That is the box: kind 01, mode 00 (its program runs), and the twelve bytes of its chip's
number. The same exchange in `run/rs485a.tap`:

    126.153464 > f7 fe 05 00 a1 fe fe f8
    126.965054 < f7 fe 11 00 a1 01 00 43 46 53 41 00 00 00 00 00 00 00 0a 11

The line runs at 230400 baud; at another rate nothing gets through, as on a real line. The
snippet only shows that the box is alive; it is not a driver.

### CAN: a USB-CAN adapter, the U1's CAN connector, a Klipper toolhead board

- **The adapter** (`usb-can`) is a candleLight - USB 1d50:606f, what Linux's `gs_usb` binds to
  (written from the protocol, no driver or firmware code in it). Classic CAN: 11- and 29-bit
  identifiers, remote frames, 0-8 bytes; no CAN FD (the 5.10 and 5.16 kernels' gs_usb has none).
  The printer's Linux makes a CAN interface of it (`canN`; `attach ID` shows which, and which
  interface is the printer's own). Kernels with gs_usb: the U1 (6.1.99), the SV08 (5.16.17, a
  module) and the K1 CFS-C line (5.10.186); the stock K1 family (4.4.94) and the T113 printers
  (5.4.61) have no CAN at all and are refused with that reason.
- **The bus** behind it runs at `bitrate=` (500000). On it: **scribbler's test peer**, which
  acknowledges every frame (as a listening node does) and sends what you give it with
  `scribbler can ID BUS send 123#DEADBEEF` (cansend's syntax; `12345678#00` extended, `123#R`
  remote), and the units. `scribbler can ID BUS dump` prints the bus as candump does, with who sent each frame;
  `run/BUS.tap` is the same as text. While the printer's interface is at **a different bit
  rate** from the bus nothing gets through: its frames are not acknowledged (error frames come
  back, the interface goes ERROR-WARNING, then ERROR-PASSIVE) and it receives nothing; `attach ID` says
  "NOTHING PASSES: the printer's adapter is at 1000000 bit/s, the bus at 500000".
  `scribbler can ID BUS bitrate N` changes the bus's rate. Plugged into a running printer the
  kernel sees it at once, like the RS-485 adapter.
- **The U1's CAN connector** (`can-connector`) is its main chip's CAN controller, which
  Snapmaker's firmware bridges to the U1's own `can0` (gs_usb, usb 2-1): a unit attached
  `to=can-connector` is on the wire behind can0. The main chip's filter is its firmware's own,
  so can0 only shows what Klipper's bridge lets through. From the next start.
- **The Klipper toolhead board** (`klipper-toolhead`) is an emulated STM32F103 running upstream
  Klipper built for CAN (PB8/PB9) at the bus's rate, with a heater on PA1, a 100k thermistor
  (EPCOS 100K B57560G104F) on PA0 and a fan on PA8 - its own hot end, not the printer's.
  `attach ID` gives its `canbus_uuid`. Klipper is not in this repository:
  `tools/build-klipper-can.sh 500000` (or `1000000`) fetches it at a fixed commit (v0.13.0) and
  builds it once with an `arm-none-eabi-gcc`. Up to four; each starts with the printer.

### A worked example: a USB-CAN adapter on a Snapmaker U1

    scribbler attach u1 usb-can                    # cana: a candleLight, the bus at 500000 bit/s
    scribbler attach u1 klipper-toolhead to=cana   # toolhead1, canbus_uuid ef7fc2b7df54
    scribbler start u1
    scribbler attach u1                            # cana ... the printer's Linux: can1
                                                   # the printer's own CAN interface: can0 (the main chip)
    scribbler adb u1 'ip link set can1 up type can bitrate 500000'

This asks every Klipper node that has no id yet "who are you?" (Klipper's admin identifier
3F0, command 00) and prints the replies - run it on the printer, through `scribbler push u1
who.py /tmp/` and `scribbler adb u1 'python3 /tmp/who.py can1'`:

```python
import socket, struct, sys
s = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
s.bind((sys.argv[1] if len(sys.argv) > 1 else "can1",))
s.settimeout(1)
s.send(struct.pack("<IB3x8s", 0x3F0, 1, b"\x00"))   # Klipper's admin id: "nodes without an id, who are you?"
try:
    while True:
        can_id, n, data = struct.unpack("<IB3x8s", s.recv(16))
        print("%03X#%s" % (can_id & 0x1FFFFFFF, data[:n].hex().upper()))
except socket.timeout:
    pass
```

    3F1#20EF7FC2B7DF5401

That is the board: 20 "I need an id", its uuid ef7fc2b7df54, 01 Klipper. In `scribbler can u1
cana dump`:

    (90.206397)  cana       3F0   [1]  00   (printer)
    (90.206967)  cana       3F1   [8]  20 EF 7F C2 B7 DF 54 01   (toolhead1)

The snippet shows the bus is alive; it is not a driver.

### A worked example: a Klipper toolhead board on a U1's CAN connector

    scribbler attach u1 klipper-toolhead to=can-connector
    scribbler start u1
    scribbler adb u1 '/home/lava/bin/enable_can0.sh'          # or: ip link set can0 up type can bitrate 500000
    scribbler adb u1 'python3 /home/lava/klipper/scripts/canbus_query.py can0'
    #   Found canbus_uuid=ef7fc2b7df54, Application: Klipper

Then in the U1's printer.cfg (`[include toolhead1.cfg]`), a file such as:

    [mcu toolhead1]
    canbus_uuid: ef7fc2b7df54

    [heater_generic toolhead1_heater]
    heater_pin: toolhead1:PA1
    sensor_type: EPCOS 100K B57560G104F
    sensor_pin: toolhead1:PA0
    control: watermark
    max_temp: 120

    [fan_generic toolhead1_fan]
    pin: toolhead1:PA8

and `RESTART`: Snapmaker's unmodified Klipper connects to it through the main chip's bridge;
`SET_HEATER_TEMPERATURE HEATER=toolhead1_heater TARGET=60` heats it to 60 °C and
`SET_FAN_SPEED FAN=toolhead1_fan SPEED=0.5` runs the fan.

Things found along the way, which a real board would run into too:
- **can0 must be up before Klipper starts.** `FIRMWARE_RESTART` resets the U1's main chip, its
  USB bridge comes back and can0 is down again ("Unable to open CAN port: Network is down"):
  bring it up (enable_can0.sh) and `RESTART`.
- **Klipper's version.** Klipper from 2026-02 on asks `query_analog_in` with a new field, which
  Creality's older Klipper on the K1 line cannot send ("Unable to encode: query_analog_in"): the
  board is built from v0.13.0, which both the K1's and the U1's Klipper speak to.
- **Creality's `[creality_quick_control]`** (in the K1 line's printer.cfg) sends Creality's own
  `quick_ctl_set` to every MCU; upstream Klipper has no such command and Klipper shuts down
  ("Unknown command: quick_ctl_set"). With the section commented out, a K1 Max on the CFS-C
  firmware drives the board on a USB-CAN adapter (its startup sets can0 to 1 Mbit/s: attach
  the adapter with `bitrate=1000000` and build the board for 1000000).

## A bed that is not flat

The simulated bed is flat unless you change it, and the printer finds out the way a real
one does: by probing. `scribbler control ID WORDS` (or the Bed panel of the printer's window)
sets its shape while the printer runs; the shapes add up, every probe - strain gauges,
CR-Touch, eddy coils, a probe you fitted - reads the same surface, and `scribbler status ID`
shows it (`printer.bed_shape`: the amounts, `more` for what is not a height, and `grid`, 9 x 9
heights of the bed as it is now, front row first). Heights are in mm; real beds show up to
0.5 mm, and up to 1.5 mm is accepted.

| word | unit, range | what it is |
|---|---|---|
| `bed_tilt_x`, `bed_tilt_y` | mm | higher at the right edge / at the back edge, as much lower opposite |
| `bed_bow` | mm | higher in the middle than at the middle of an edge: a dome; negative: a bowl |
| `bed_twist` | mm, -1.5 to 1.5 | a saddle: the back right and front left corners higher, the other two as much lower |
| `bed_corner_fl`, `_fr`, `_bl`, `_br` | mm, -1.5 to 1.5 | that corner alone higher (front left, front right, back left, back right) |
| `bed_bump` | mm, -1.5 to 1.5 | a local bump, or a dent when negative - debris under the plate |
| `bed_bump_x`, `bed_bump_y` | mm | where it is, in the bed's coordinates; if never set: the middle of the bed (0 is the bed's edge, and `status` shows the position in use) |
| `bed_bump_width` | mm, 2 to 2000 (0: 30) | how wide it is at half its height |
| `bed_wave` | mm, -1.5 to 1.5 | waviness as of a magnetic sheet: up and down by so much, both ways across the bed |
| `bed_wave_length` | mm, 2 to 2000 (0: 60) | from one crest to the next |
| `bed_warm_bow` | mm, -1.5 to 1.5 | the bed bows by so much more when it is as warm as `bed_warm_temp` |
| `bed_warm_gain` | 0 to 5 (0 and 1: off) | the plate's own shape (bow, twist, waviness) is so many times as large when warm |
| `bed_warm_temp` | degrees C, 30 to 150 (0: 60) | where "warm" is: the shape grows in proportion from room temperature to there, and on past it up to twice |
| `bed_noise` | mm, 0 to 0.5 | a probe that does not repeat: each descent finds the bed off by an error with this standard deviation. Off (0) unless set |
| `bed_noise_seed` | a number | which sequence of errors; the same seed gives the same run again |
| `bed=flat` | | removes the whole shape again (the probe's scatter stays as set) |

```
scribbler control my-k1c bed_twist=0.3 bed_bump=0.25 bed_bump_x=60 bed_bump_y=150 bed_bump_width=50
scribbler control my-k1c bed_warm_bow=0.2 bed_warm_temp=60     # flat when cold, a dome at 60 degrees
scribbler control my-k1c bed=flat
```

Like everything done with `control`, the shape is a state of the running machine: a printer
that is switched off and on again has a flat bed.

## A weight on the bed (calibrating load cells)

Kalico's `LOAD_CELL_CALIBRATE` (SimpleAF with load cells) asks you to put a known weight on the
bed. `scribbler control ID bed_weight=GRAMS` puts one on the middle of the simulated bed, and
`bed_weight=0` takes it off; the Bed panel has it as "Weight on the bed" under More. Nothing is
on the bed unless you put it there, and a printer that is switched off and on again has an
empty bed.

It works on printers whose load cells sit under the bed: the K1 family (four, one near each
corner, sharing the weight) and the Ender-3 V3 SE (one). A printer whose gauge is in the tool
head refuses it.

```
LOAD_CELL_CALIBRATE                          # in the printer's console (Fluidd, Mainsail)
TARE                                         # with the bed empty
scribbler control my-printer bed_weight=3000 # on this computer: 3 kg on the bed
CALIBRATE GRAMS=3000
ACCEPT                                       # then SAVE_CONFIG
scribbler control my-printer bed_weight=0    # take it off again
```

Kalico refuses a weight that changes the reading by less than 1 % of the sensor's range: use
3000 g on an Ender-3 V3 SE (1100 g is the least it takes), 6000 g on a K1. The
calibration comes out near 80 counts a gram.

That figure is ours, not a measurement: the gauges read 80 counts more for each gram on them,
chosen to agree with the weights SimpleAF's wiki asks for on a K1 and with how stiff the
simulated bed is under the nozzle (150000 counts for a millimetre pressed in). The one gauge
of an Ender-3 V3 SE reads the whole weight, as it reads all of the nozzle's push wherever the
nozzle is; on the real printer it sits under one corner of the bed and feels only part of a
weight in the middle.

## Bed probes you can fit

A probe on the tool head that the printer was not sold with, wired to its pins. The simulated
machine knows where it sits beside the nozzle and makes it feel the simulated bed under it -
its shape included (`scribbler control ID bed_tilt_x=0.4 bed_tilt_y=-0.2 bed_bow=0.15`, see above) -
with a small repeatable scatter. Klipper's configuration stays up to you: `scribbler attach ID`
shows the printer.cfg lines that go with it.

```
scribbler attach ID bltouch [on=PORT|CONTROL,SIGNAL] [x_offset=MM] [y_offset=MM] [z=MM] [replace|also]
scribbler attach ID crtouch | inductive | tap [on=PIN] ...
scribbler attach ID                 # the tree: built-in probes, attached ones, their printer.cfg lines
scribbler detach ID bltouch
```

| probe | what the simulator does |
|---|---|
| `bltouch` (BLTouch 3.x), `crtouch` | the servo commands Klipper's `[bltouch]` sends (deploy, stow, touch switch mode, self-test, reset, 5 V / open drain output and store), the 10 ms trigger pulse and the pin pulled up after it, touch switch mode's level, an **alarm** when it is deployed onto the bed ("BLTouch failed to deploy"), cleared by a reset |
| `inductive` (LJ12A3 / LJ18A3, NPN normally open) | a switch that pulls its line low within its range of the (steel) bed and releases a little higher; `drift=` mm per degree C the bed is over 25 C (off by default) |
| `tap` (Voron Tap / OptoTap) | the nozzle is the probe: trips `z=-0.3` mm (the pre-travel) below the bed's surface, no offset |

- **Where it is wired**: `on=` a named port or free pins as printer.cfg names them
  (`on=PB0,PB1`, `on=nozzle_mcu:PA8,nozzle_mcu:PA9`; a pin the printer uses is refused). Ports:
  the KE's `crtouch-port` (and the CR-10 SE's `cr10se-crtouch-port`) - its CR-Touch is unplugged
  while the other probe is in its socket, and plugged back on `detach`; the K1 family's
  `nozzle-probe` (nozzle board PA8/PA9, the pins SimpleAF's bltouch.cfg uses - not with the CFS
  kit, whose cutter switch is PA8).
- **One probe at a time unless you ask for more**: a printer with an attached probe refuses
  another, naming it; `replace` swaps it in one step, `also` fits a second (a scanning probe
  beside a Z switch). Built-in probes (the K1 family's load cells, the KE's CR-Touch, the U1's
  coils) are never removed: printer.cfg decides which probe Klipper uses.
- Fitted **at a start** (switch the printer off and on), as on a real printer.
- The window: USB page, "Adapters and units", **Fit a probe…** (it asks before a second probe:
  Replace it / Fit both).
- With SimpleAF on a K1: attach first, then `installer.sh --reinstall bltouch --mount Default`
  on the printer; SimpleAF leaves the load cells' calibration (`#*# [load_cell_probe]`) in the
  SAVE_CONFIG block, which Klipper then refuses ("Option 'sensor_type' ... must be specified"):
  delete those lines, and set `[bltouch] z_offset` to the probe's `z`.
- **Not built yet**: BTT Eddy Duo / Eddy Coil, Cartographer - see HANDOFF.md, "Bed probes".
  Beacon's firmware is proprietary: not emulated. The BTT Eddy on USB is built: next section.

### BTT Eddy (USB): a probe with its own Klipper chip

```
tools/fetch-btt-eddy.sh             # once: the firmware it runs (SimpleAF's btteddy.uf2, fetched and checked)
scribbler attach ID btt-eddy [x_offset=MM] [y_offset=MM] [z=MM] [name=NAME] [kind=firmware|simulated] [replace|also]
```

An emulated **RP2040** running the firmware SimpleAF flashes onto a real Eddy, with TI's LDC1612
on its I2C (`i2c0f`) reading a coil over the simulated bed and a thermistor on `gpio26`. It is
plugged into the printer's USB socket and shows up just like a real one:
`/dev/serial/by-id/usb-Klipper_rp2040_<16 hex digits>-if00` (`scribbler attach ID` prints the
printer.cfg lines with it). `z=` is how high the coil sits over the nozzle's tip (2.5 mm by
default; BTT: 2-3 mm); the offsets default to SimpleAF's Default K1 mount (x -23, y 0).

- **With SimpleAF on a K1** (tested on a K1C): attach, start the printer, then on the printer
  `installer.sh --reinstall btteddy --loadcells-zoffset --mount Default` (SimpleAF's btteddy now
  wants the load cells for the Z offset; eddy-ng is the alternative). It finds the Eddy by its
  by-id name automatically.
- **Calibration has a paper test**, as on a real printer: `BTTEDDY_CALIBRATE_DRIVE_CURRENT`,
  then **move the head to the bed's middle first** (`G0 X110 Y110`: from X 219 after homing the
  calibration's own move is out of range, on a real K1C too) and `BTTEDDY_CURRENT_CALIBRATE`.
  Klipper then waits in a **manual Z probe** ("Use TESTZ to adjust position ... ACCEPT"): that is
  expected, not a fault. Lower the nozzle with `TESTZ Z=-...` until it touches the paper - in
  scribbler, `scribbler status ID` shows the true height (`"z"` of the printer: the nozzle over
  the bed) - stop at about 0.1 mm, `ACCEPT`, then `SAVE_CONFIG`. Then G28 homes Z with the Eddy
  and `BED_MESH_CALIBRATE` scans (`rapid_scan`).
- Its temperature is an estimate (room temperature, warmed by a hot bed the closer it is); the
  coil's own drift with temperature is off, so temperature compensation calibrates against a flat curve.
- `kind=simulated` runs our model of the Eddy's Klipper in place of the emulated RP2040 (as
  `chips=simulated` does for a printer's own chips; the same coil, noise and conversion timing;
  found to match the emulated one on a SimpleAF K1C: calibration, G28, PROBE_ACCURACY, a rapid
  scan). `kind=firmware` is the emulated chip; without `kind=` the printer's `chips` setting
  decides. To switch: `detach`, then `attach` with the other kind. eddy-ng's commands are not
  in the simulated one (its chip stops with an error that names them): use `kind=firmware` for eddy-ng.
- Not modelled: the RP2040's USB boot mode (BOOTSEL: SimpleAF's re-flash from the printer), DMA,
  PIO (the Eddy Duo's CAN mode), the second core.

## A webcam that shows the printer

A USB webcam in the printer's USB socket whose picture is scribbler's own drawing of the printer
(the 3D view's), seen from where the camera is placed - so timelapses, failure detection, print
farm monitoring and the firmware's own camera pages can be tried without a printer. The printer
sees a UVC camera (MJPEG and YUYV; 640x480, 1280x720, 1920x1080; 30, 15, 10 and 5 frames a
second, never above its fps=; by default 1280x720 at 15); its Linux needs `uvcvideo`.

```
scribbler attach ID webcam                        # where the model's own camera is (else above the front)
scribbler attach ID webcam pos=245,-45,30 look=110,110,-60 fov=70 res=1280x720 fps=15
scribbler attach ID webcam name=cam pos=...       # move or turn it (the picture follows at once)
scribbler attach ID webcam on=head pos=30,-20,10 look=0,0,0      # a nozzle camera
scribbler attach ID webcam identity=creality      # the K1 family's and the KE's stock camera service accepts it
scribbler attach ID webcam identity=flashforge    # named as the Creator 5's camera ("Integrated Camera")
scribbler attach ID webcam h264=on                # H.264 too, made by the camera (as Creality's T113 printers want)
scribbler attach ID                               # streaming or not, frames, drawn by GPU or software
scribbler detach ID cam
```

- **Placed like a real camera**: `pos` (where it is) and `look` (the point it looks at), mm: X and
  Y from the bed's front left corner, Z up from the bed's surface with the printer at Z 0 - home
  a real printer, lower it to Z 0 and measure; a K1's bed then moves down while the camera stays put.
  `on=head`: both from the nozzle's tip, moving with the tool head; `on=bed`: from the bed's
  front left corner at its surface, moving with the bed. `fov`: degrees from top to bottom. The
  K1 family, the Hi and the U1 default to their own camera's position.
- **Nothing is drawn if nobody watches**: the camera asks for a picture only while the printer's
  software reads its stream; the first request starts the drawing program (`scribbler-gui
  --camera`, no window), which exits two seconds after the last. A camera nobody reads costs nothing; a still
  printer being watched costs almost nothing (an unchanged picture is sent again, not drawn).
- **GPU or software**: drawn on the GPU where the desktop session provides OpenGL, otherwise in
  software (`render=software` or `SCRIBBLER_CAMERA_SOFTWARE=1` forces it). `attach ID` shows which.
- `transfer=bulk` (default) or `iso` (isochronous, like most webcams); hot-plugged into a running
  printer; kept with the printer and its snapshots.
- **A printer's own camera**: a new K1C or K1 Max has its camera, a part of its hardware file
  (`cam`, `camera/uvc`, `identity=creality`); `scribbler hw ID disable cam` takes it out, and
  `scribbler fault ID set cam_camera=pulled` pulls its plug while the printer runs. Its picture
  is in Creality's apps and on the printer's port 8080 (mjpg_streamer, through cam_app, which
  uses the printer's own video unit: H.264 for the live view, the timelapse and the AI).
  The Creality T113 printers (Hi, Ender-3 V4, K2, K2 Pro, K3, SPARKX i7 and i8) have theirs too: a
  camera that sends H.264 of its own (`h264=on`), as their cam_app wants it - on the K2's and K3's
  OTG port, switched on by its power pin on the Hi and the Ender-3 V4 (`power=PG18:low`).
- **Stock firmware**: the camera service of the K1 family and the Ender-3 V3 KE (auto_uvc.sh,
  cam_app) accepts only Creality's camera modules; `identity=creality` makes the camera identify
  as one (a JHTG-66K1, which both lines' tools accept). SimpleAF's
  ustreamer and other mainline set-ups (crowsnest, mjpg-streamer) accept any UVC camera. The
  Snapmaker U1's stock camera service uses its built-in camera only.
- **Creator 5 and Creator 5 Pro**: created with their own camera (`create` plugs it in: 1280x720 at
  30, low on the front left looking across the bed at the docks, `identity=flashforge` - the
  name FlashForge's software looks for); OpenCreator streams it on the printer's port 8080. The
  streamer's port 8080 is forwarded for every printer: `status` net_more "8080" -
  `http://127.0.0.1:PORT/?action=stream`. The printer's own URLs for it (OpenCreator writes
  `http://<printer IP>:8080/...` into Fluidd's default camera) point at its address on the
  emulator's network, which this computer cannot reach: in Fluidd add a camera with the
  forwarded port.
- **Clear the bed**: the window's **Clear the bed** (or `scribbler clear-bed ID`) takes the
  printed part off the bed for the whole printer: every camera and every window, one opened later
  too, shows the bed empty; the next print shows on it.
- The window: USB page, "Adapters and units", **Add a camera…** / **Change the camera…**.

## Resonances: what the accelerometers feel

(All of this, with what was checked and what is open, on one page: [docs/accelerometers.md](docs/accelerometers.md).)

The emulated accelerometers (ADXL345 on the K1 family, the CR-10 SE, the Nebula Pad's sensor, the
SV08's tool head and an EBB36, LIS2DW12 on
the Hi, Ender-3 V4, K2, SPARKX, U1 and Creator 5, LSM6DSO on the K3; every printer in
docs/accelerometers.md's table) measure a model of what they ride on
(qemu/hw/arm/printer_boards.c, `ResProfile`):

- **Modes.** Each is a mass on a spring, with its frequency, damping, how the printer's axes
  drive it and how it appears on the sensor. A `steps` mode hangs on the belts and follows the
  stepped position. A `head` mode rings on the head, driven by the belt modes' acceleration,
  so it couples into another axis without steady cross-talk. A grid of multipliers lets a mode
  change with where the head is. Up to 8 modes.
- **Exact integration over the steps.** Between two steps the stepped position is constant,
  and the modes are solved in closed form over each stretch. Each step is taken at the moment
  the motors made it, from a step history in the shared World. A reading is the mean
  acceleration over its interval, as the chip's filter computes it.
- **The sensor's own noise**, from the datasheets: an ADXL345 at 3200 readings a second is
  about 4 counts (16 mg) RMS. Each chip also gets a fixed zero-g offset per axis. The noise
  comes from a generator seeded by the description, so a run repeats. The ADXL345's
  DATA_FORMAT (range, full resolution) is honoured.
- **The frame knock** for the K3's sensorless homing is unchanged.

| | default | opt-in (off unless chosen, shown among the tweaks) |
|---|---|---|
| modes | one per axis the sensor feels: 52 Hz in X, 43 Hz in Y (the Creator 5: 50/40), damping 0.07 - **guesses**, not measurements of any printer | your own profile: `scribbler set ID resonance=FILE` (`resonance=model` goes back), or the accelerometer part's `set.resonance` in a hardware.json of format 3 (host/core/parts/README.md) |
| integration over the steps | exact | - |
| noise and offsets | the datasheets' | **Accelerometers without their noise (less faithful)**: `scribbler set ID accel_ideal=on` |
| when a sample is taken | the mean over the chip's sample interval, at its nominal rate | a profile's `sensor` block (clock error, filter delay, jitter); **Accelerometers that sample at the exact instant (less faithful)**: `scribbler set ID accel_exact=on` |
| the drivers' electrical phase | TMC2209/TMC2240 MSCNT and MSCURACT, counted from the step pulses (`DUMP_TMC` shows them) | - |
| disturbances | none | a profile's `disturbances`: a motor's position error at its electrical period or any harmonic, a belt's teeth, torque ripple, a fan's imbalance, the extruder's stepping (docs/accelerometers.md) |

A shipped model gets a profile only from measurements of a real printer of that model, with
their source named. None has one yet.

**Making a profile from a real printer**: `tools/resonance-fit.py`. Run Klipper's
`TEST_RESONANCES AXIS=X OUTPUT=raw_data` (and `AXIS=Y`) on the real printer, at one or more
head positions, then:

    python3 -I tools/resonance-fit.py fit --run raw_data_x.csv x 110 110 --run raw_data_y.csv y 110 110 -o profile.json
    scribbler set ID resonance=profile.json

The tool works as follows:

- It rebuilds the moves Klipper commanded and takes the response as the ratio of the two power
  spectra, so no clocks have to line up.
- It fits the emulator's own model: `--form steps` for modes on the belts, `--form head` for a
  belt mode with modes ringing on the head. `--modes N` sets how many.
- Runs at several positions make a grid.
- `selftest` fits known profiles back from recordings the model makes, with an ADXL345's noise:
  frequencies within 0.12 %, damping within 2.2 %, gains within 1.3 %.
- It needs numpy only for speed.

**Timing between chips.** An accelerometer on a different chip from the motors (the K1's nozzle
board, the Hi's) feels each step at the time it was made, as on the printer. While it measures,
its emulator waits before each measurement until the motors' emulator has written the steps up
to that moment. Until 2026-12-07 it took the steps a fixed 4 ms late on the K1 family (1.25 ms on
the K3) instead: the emulator's doing, not the printer's. `SCRIBBLER_ACCEL_SYNC=0` brings that
back. A wait is given up after 20 ms of the host's time; a step written later is applied at
once, never lost. What Klipper still sees between the two chips, and what the waiting costs:
docs/accelerometers.md, "Timing between chips".

A constant delay is a pure phase shift: Klipper's spectra and SHAPER_CALIBRATE are unchanged by
it. Before 2026-12-06 the same skew between emulators showed as a jitter of +-3 ms, which is
broadband noise.

**Older and newer emulators.** The step history is appended at the end of the shared World, so
every field before it keeps its place. All the emulators of one start come from one
qemu-system-arm. If an emulator from before the history steps the motors, it never writes the
history (its count stays 0), and the reader takes the motors' counts at each reading, as it did
before. Nothing is misread.

## Testing input shapers

**The vibration recorder** shows what the model says the head actually does, not what a sensor
reads. It only observes, and is off unless started:

    scribbler vib ID start [FILE]     # a CSV line each millisecond of the printer's time
    scribbler vib ID stop             # ... and FILE.json, the summary
    scribbler vib ID summary [FILE] | status

It runs in the emulator of the chip that steps X, through the same model as the accelerometers.
Each line holds:

- the printer's time and the host's;
- the factor by which time is slowed;
- the stepped X and Y;
- the modes' deviation of the head from them (um), and its acceleration.

The summary cuts the recording into moves and gives, per move and for the run:

- the deviation's RMS and peak;
- the **residual energy** in the 0.2 s after each move (the integral of the deviation squared)
  and the frequency it rings at;
- the printer's time and the host's.

Alongside it, each accelerometer's readings as the firmware took them go into FILE-accel-CHIP.csv
(time, raw counts and mm/s², on the printer's axes), and the summary adds their rate and their
noise while the head is still (docs/accelerometers.md).

Recording costs about 0.4 % of a core (0.7 % with 8 modes) and 70 KB a second. In the printer
window: the **Vibration** pane (View › Views, or Job › Record vibrations), with live graphs and
the summary.

**The synchronised export**, for work that needs phase (a motor-phase correction such as
FieldShaper, or checking one): `scribbler vib ID start [FILE] --export` writes, beside the
recording, every step pulse with its direction and the driver's MSCNT, every accelerometer sample
as the chip made it (raw and without noise) and when Klipper read it, the model's true head, each
chip's clock, and Klipper's own commanded moves and step queues. Every time is on the printer's
shared clock, the logic analyzer's. `tools/fsx.py` reads it and writes CSV; `fsx.py kat` checks
that disturbances planted in a profile come back at their amplitude and phase. Off unless asked
(its processor cost was within the spread of a busy host; its files grow about 0.8 MB a second while the head moves fast). docs/accelerometers.md, "Work that needs phase", has the format and an A/B recipe.

**A/B runs**: `scribbler shaper-ab GOLDEN --variants none,klipper,custom --repeats 3`
(`tools/shaper-ab.py` passes its arguments through to it; in the window: Job › Compare input shapers
(A/B)…). For each variant and repeat it does the following, one printer at a time:

1. Makes a copy of the golden printer.
2. Calibrates:
   - **none**: shaping off;
   - **klipper**: `SHAPER_CALIBRATE` with its defaults, then its recommended shapers set with
     `SET_INPUT_SHAPER`;
   - **custom**: your G-code lines (`--custom-gcode`) or your command (`--custom-cmd "... {id}"`,
     for FieldShaper and the like).
3. Runs the same moves (`--gcode FILE`, or a built-in pattern of sharp moves with pauses) with
   the recorder on.
4. Deletes the copy.

It reports per variant, over the repeats: the calibration's time on the printer and on the
host, the time factor, Klipper's CPU time, and the moves' residual energy, settling RMS, peaks
and dominant frequency, and how much of X's motion shows in Y and back. With `--export` it also
writes each recording's synchronised export and adds the head's motion at each motor's
electrical period (VFA). Pass the model to test against with `--set resonance=FILE`, and speed-ups
with `--set fast_heat=on`. Shaper settings go only through Klipper's commands or yours; no
printer file is edited. To compare FieldShaper with Klipper's own calibration, install it on a
printer yourself, save that as your golden printer, and run it as the custom variant
(docs/accelerometers.md, "Testing a phase-correction tool").

What this measures and what it does not:

- **Measured**: the vibration of the model's head. That is how well a shaper cancels these
  modes, how long a calibration takes, and how it compares with another on the same emulated
  printer.
- **Not measured**:
  - a real printer's vibration (only as close as the profile);
  - the absolute CPU cost on the real chip: Klipper's CPU time is the **emulated** processor's
    and compares variants with each other only;
  - print quality.

## Simulated plastic

What the part would look like if the head moved as the resonance model says. The emulator
already knows where the steppers put the head and how far the model's frame lets it swing
(the same model the accelerometers feel, above). Recording both, with the extruder, gives
the path the nozzle really took. scribbler turns that into the printed part, with the ringing
on its walls. It is a **simulation**, only as close to a real print as the printer's
resonance profile (the default profiles are guesses: docs/fidelity.md).

**In the printer window**: switch it on in the **Tweaks** tab, under **Simulated plastic**
(off by default; `scribbler set ID plastic=on` does the same). While it is on, every print is
recorded by itself, however it was started; switched on during a print, recording starts at
once. Then:

- the **Machine** pane draws the part along the head's true path. Its colour menu has
  **By deviation** (blue inward, red outward, the scale beside it); **Exaggerate** draws the
  deviation ×1 (true size, the default) up to ×50, across the path only; **Walls** gives the
  outer walls' deviation; **Export the part…** writes PLY, 3MF or STL;
- the **Vibration** pane gets a second mode, **Unrolled wall**: the outer wall laid flat,
  layers up. Hover for the layer, the place and the deviation; drag across ripples along a
  layer to measure them (their number, wavelength and frequency).

The last 5 recordings are kept per printer; the oldest are deleted when a print starts, and
the printer's log (launch.log) says which. **Recordings kept** on the Tweaks tab, `scribbler plastic ID keep N`
or `scribbler set ID plastic_keep=N` changes it (0 keeps all).

```
scribbler plastic ID start          # record now, by hand (also with the switch off)
scribbler plastic ID status         # recording?, rows, what it costs the emulator
scribbler plastic ID stop
scribbler plastic ID keep [N]       # how many recordings are kept (0: all)
scribbler plastic ID export part.ply [--exaggerate 20] [--tier 0|1|2] [--outer] [--layers A-B]
scribbler plastic ID ringing [--band 10 | --bands 1-5,6-15]
scribbler plastic ID wall wall.png
```

- **The recording**: the chip that steps X writes, each millisecond while the head moves, the
  stepped place, the model's deviation from it, the extruder's steps, the hotend's temperature and
  the fan, into `plastic/plastic-SECONDS.raw` in the printer's folder. The extruder's steps come
  with their true times, even when another chip steps the extruder (on a K1C, the tool head's).
  Reading the firmware's state only: nothing is sent to Klipper, and no printer file is touched.
- **The part**: beads are found where the extruder pushes filament while the head moves, and
  their width from the filament used. Outer walls are found from the layer's own beads (no
  slicer comments are needed). Outer walls follow the true path; the rest the stepped one. The
  detail is kept to 2 µm (tier 2), 10 µm (tier 1), or none (tier 0: the commanded path).
  While recording, the model is built a layer at a time beside the recording
  (`plastic/plastic-SECONDS.bin`); `export` builds it again from the recording.
- **Exports**: PLY (binary; each vertex carries `deviation_um`, the outward deviation from the
  steps, and a colour: blue inward, red outward), STL, and 3MF (with the colours).
  `--exaggerate N` multiplies the deviation across the path, so 50 µm of ringing can be seen.
- **ringing**: after each corner of an outer wall, the frequency, the peak, how fast it decays
  and the wavelength it leaves on the wall, per band of layers, against the profile.
- **wall**: the outer wall unrolled into a picture, along the wall across and layers up,
  coloured by the outward deviation.

Checked on 2026-12-07 on an emulated K1C: a hollow 40 mm tower with two walls, 100 mm/s, five
acceleration bands (1500, 3000, 5000 and 7000 mm/s², then 7000 with Klipper's ei shaper at
52.4 Hz), pressure advance 0; fast heating on. The walls along X rang at 43.01 Hz and those
along Y at 51.74 Hz (the profile: 43 and 52 Hz), with e-fold times of 52.5 and 43.0 ms (the
profile's damping gives 52.9 and 43.7). The peak rose with the acceleration (walls along X:
11, 67, 126 and 195 µm) and fell back to 12 µm with the shaper on. The exported PLY
(128,320 vertices, 256,200 triangles) was read back by an independent reader: whole, no
degenerate faces.

Recording cost the emulator **0.22 to 0.35 % of one core** while printing (its own count of the
time it spends, `status`), on a host with a load average of 14 to 30; about 32 KB a second
of recording while the head moves. With the recording off, the extruder's steps cost one test
each and nothing is written: the same tower printed with it off left the extruder's history
empty, and took as long (200.8 s printing both times). The model of the whole tower (330,139
records) is built in 0.2 s.

## Printing at the wrong height: the height check

A print can come out "perfect" by every other measure - the steps, the temperatures, "Print
complete" - and still be laid in the air: a wrong Z offset, Klipper's idea of Z out of step with
the motors, a power-loss resume that declared the wrong height. So while a print lays plastic,
scribbler compares how high the nozzle **truly** is over the bed under it (the board's own
physics: the bed's shape and the Z motors' tilt in it, not the 3D view's drawing) with the height
the G-code asked for there. The G-code's height comes from the file being printed, at the place
Klipper's `virtual_sdcard` has read to (through Moonraker, or Klipper's own socket over adb): the
height of the last move there that extrudes, so a Z-hop or a travel doesn't count.

- **Tolerance:** 0.5 mm, enough for a bed mesh, the probe's Z offset and some babystepping.
  `scribbler set ID height_check_mm=0.3` changes it; `height_check_mm=off` switches the check off.
- **Only a sustained difference counts:** 2 mm of filament laid beyond the tolerance in a row,
  either way - above the bed, or at or under its surface.
- **What it says:** `scribbler status` has `plastic_laid` for the current or last print - its file,
  the layer count, the first layer's true height over the bed (median, lowest, highest), the worst
  difference from the G-code's height so far, the verdict (`ok`, `floating`, `digging`) and, for a
  print it flags, a warning such as "Printing in the air: layer 2 was laid 25.60 mm above the bed
  where the G-code asked for 0.60 mm". The printer window shows it in the Machine pane's
  **Height** row, in red when it flags, and says the warning on its status line.
- **run-test fails** a print it flags: state `wrong-height`, the warning among the errors, the
  summary as `plastic_laid` in the result.

It is a diagnostic, so it's on by default. Proven on a stock Ender-3 V3 KE (chips simulated, fast
heating, Auto Z offset run by `skip_setup`), each row a print with `run-test`:

| Print | What was done | Expected | Check | run-test |
|---|---|---|---|---|
| ok-square | 4 layers of a 20 mm square | pass | ok; first layer 0.40 mm over the bed (G-code 0.30: the Z offset the printer measured) | complete |
| ok-zhop | the same, a 0.6 mm Z-hop before every wall | pass | ok | complete |
| ok-babystep | `SET_GCODE_OFFSET Z=0.2` at layer 2, `Z=-0.2` at layer 3 | pass | ok | complete |
| ok-bridge | two pillars, a 20 mm bridge over the gap, two layers on top | pass | ok | complete |
| ok-mesh | a warped bed (`bed_corner_fl=1.5 bed_bow=0.4`), a bed mesh made on it, a 40 mm square over the warp | pass | ok; first layer 0.47 mm over the bed | complete |
| bad-offset-up | `SET_GCODE_OFFSET Z=25` before the print | catch | floating: "layer 2 was laid 25.40 mm above the bed where the G-code asked for 0.60 mm" | wrong-height |
| bad-desync | `SET_KINEMATIC_POSITION Z=-24.7` at layer 2 (Klipper believes Z 25 mm lower than it is) | catch | floating: "layer 3 was laid 25.70 mm above the bed where the G-code asked for 0.90 mm" | wrong-height |
| bad-mesh | the same mesh, the bed made flat again (`bed=flat`): where the mesh lifts the nozzle, the print floats | catch | floating: "layer 1 was laid 0.86 mm above the bed where the G-code asked for 0.30 mm" | wrong-height |
| bad-resume | a resume that homes X and Y only and declares Z 1.2 (`SET_KINEMATIC_POSITION`) with the nozzle 19 mm higher | catch | floating: "layer 1 was laid 20.00 mm above the bed where the G-code asked for 1.20 mm" | wrong-height |
| bad-offset-down | `SET_GCODE_OFFSET Z=-0.5` before the print | catch | digging: "on layer 1 the nozzle was 0.10 mm into the bed where the G-code asked for 0.30 mm above it" | wrong-height |

The bed's shape is limited to 1.5 mm a corner, so the wrong mesh is 1.5 mm off at its corner, not
more; the square over it floats 0.86 mm at most. Not run: vase mode.

**Tool heads that each have a dock** (FlashForge Creator 5, Snapmaker U1): the height is that of the
nozzle of the head the carriage carries, not the carriage's own point. A Creator 5's nozzles hang
about 2.5 mm below the carriage's probe pin, where Klipper's Z counts from, and its firmware lifts
Z by the same amount for each head (`tN_measure_z - station_z`). So the axes say 2.81 for a first
layer the nozzle lays at 0.27 (G-code 0.30). With no head on the carriage there's no nozzle and
nothing is checked. The 3D view lays each head's plastic at its own nozzle too, X and Y included
(up to 0.8 mm off the carriage on a Creator 5's T2), and draws the carried head there.

`python3 tools/height-check/matrix.py PRINTER FOLDER` runs the table again on a printer of yours
(make it a throwaway one: the rows change its bed's shape and its G-code offset, and make a bed
mesh); tools/height-check/make-gcode.py writes the test prints.

## Tweaks and presets

Settings that speed a printer up or change how it is emulated, saved with the printer (its
settings in machine.json: kept across restarts and in snapshots). The printer window's
**Tweaks** tab shows those for the printer's firmware - stock, or SimpleAF (Kalico), detected by
asking Klipper for SimpleAF's macros, or from its files while it is off - each with its current
state, read from the printer or its settings, and its control. One that cannot be changed right
now (the printer off, Klipper not ready yet, something only a later version can do) is greyed
out with the reason. **Advanced** also shows the settings for special cases.

| Tweak | Firmware | How | Afterwards |
| --- | --- | --- | --- |
| Fast heating (`fast_heat`: off, on = 20x, or a number) | any | the emulator: a heater at full power heats that many times faster, back to real speed near its target | the next start ("takes effect at the next start" while it runs) |
| Heat scale (`heat_scale` 1..10, advanced) | any | the emulator: every heater heats and cools that many times faster; Klipper's PID was not tuned for that - leave it at 1 when calibrating | the next start |
| Fast firmware restart (`fast_restart` on/off, **less faithful**) | any; printers whose controller chips start in Creality's boot loader (K1 family, Nebula Pad printers, Hi, K2 and K3 families) | the emulator: after a reset a chip's own firmware asked for (FIRMWARE_RESTART) the loader starts the firmware at once instead of waiting its 16 s for a handshake; power-on and resets from outside keep the whole wait (docs/gd32-bootloader.md) | the next start |
| Bigger TLB in the board's processor (`mips_big_tlb` on/off, **less faithful**) | any; boards with an Ingenic MIPS processor (K1 family, Nebula Pad, Creator 5) | the emulator: the XBurst2 has a TLB of 4096 entries instead of 288 (Config1/Config4 report it, Linux reads it at boot), so programs that touch many pages take far fewer TLB refills; boot, calibration and printing showed no measurable gain (measured below, under the XBurst2) | the next start |
| Heat soak before a print (`heat_soak` on/off) | SimpleAF | `SET_PIN PIN=Bed_Warp_Stabilisation VALUE=0/1` over Moonraker, now and again each time Klipper becomes ready (SimpleAF's configuration sets it back at every Klipper start) | nothing |
| Skip the first-start pages and calibration (`skip_setup`, on the U1, K1C, K1 SE and Ender-3 V3 KE) | stock | writes what the first-start pages and device calibration leave into the printer's storage while it is off (calibration results as measured on the simulated printer) - it changes files on the printer's disk | the next start |
| Accelerometers without their noise (`accel_ideal`) | any | the emulator: the model's motion alone, without the sensors' datasheet noise and offsets (less faithful) | the next start |
| Accelerometers that sample at the exact instant (`accel_exact`) | any | the emulator: each sample is the motion at one instant, the sensor's clock exactly on time, instead of the mean over its interval (less faithful) | the next start |
| Resonance profile (`resonance=FILE`) | any | the emulator: what the accelerometers ride on, from your own profile (see "Resonances") | the next start |
| EXPERIMENTAL camera and USB socket as one device (`usb_composite`) | Creator 5; the K1 family and the Nebula Pad's printers | the emulator: no USB hub in front of the camera, about 30 % of a core saved while it streams | the next start |

The window caps fast heating at 30x: above it a bed overshoots its target by 4-10 C and a hot
PID_CALIBRATE can exceed max_temp, to save only about 3 s over 20x (the command line accepts up
to 100).

A tweak that changes Klipper's configuration does not restart anything automatically: it is
staged, and the tab shows **needs restart (Klipper)** with **Restart now**. Several staged
changes share one restart; the button waits while a print runs ("pending until idle"); afterwards
the tab shows whether Klipper came back ready.

**Presets.** The new-printer dialog has two dials, each a named set of these settings:

- **Print experience:** *Accurate* (real heating and heat soak: the printer as it really is),
  *Balanced* (fast heating only: the heaters' approach, holding and PID stay real), *Fast* (fast
  heating, no heat soak).
- **Hardware:** *Emulated* (the controller chips emulated, and the filament units - the Hi's and
  the K2's CFS, the K3's and the i7's CFS nano, the i7's CFS lite - running their own firmware in
  an emulated chip where the printer has such a unit), *Mixed* (chips emulated, the units as a
  model of their program), *Simulated* (the units as a model, and the controller chips simulated
  where the model has been proven that way: the fewest emulated processors; see "How the chips run"
  above).

**Advanced** in the dialog shows every setting the dials set, each editable; a dial then reads
**Custom** once its settings match none of its presets. The next new printer starts with the
dials used last (File > Preferences... > New printers). From a terminal:

    scribbler create "My K1C" k1c print=fast hardware=simulated
    scribbler tweaks ID                         # the tweaks, their state, a staged restart
    scribbler tweak ID heat_soak=off fast_heat=30
    scribbler tweak ID --restart                # the staged Klipper restart; waits until it is back
    scribbler set ID print=balanced             # a dial on an existing printer

The catalogue is data: host/core/src/tweaks.json (id, label, description, firmware, layer,
value, how to read, apply and undo it, what it needs afterwards).

## The programs flashed into the chips, and their history

When software in the printer re-flashes a controller chip through its loader - SimpleAF's mcu
update on a K1 or KE, a vendor's own update, the U1's DFU, the Creator 5's boot stages, whatever
does it - the new program is kept in the printer's folder and the chip runs it from then on:

    chip-flash/<chip>.bin                      what the chip runs (absent: its firmware package's file)
    chip-flash/history/<chip>/history.json     one entry per distinct program, oldest first
    chip-flash/history/<chip>/<stamp>.bin      a copy of each, stamp = UTC time + short SHA-256
                                               (2026-12-05T07-41-12_3f9a2c1b.bin)

The history begins at a chip's first flash, with what the chip ran before: the factory's
program, by reference to the firmware package's file in the printer's `fw` folder (with its
SHA-256), not copied - it is copied in only when an installed update is about to replace that
file. A completed flash becomes an entry only if its program differs from the newest entry's,
so a power cycle that flashes the same build again adds nothing, and the newest entry is
always what the chip runs. An entry has the time, the SHA-256, the size, the version its
Klipper dictionary gives ("Kalico v2026.08.00-14-g95698ac7"), the version Creality's loader
reports with it ("mcu0_001_G32-mcu0_021_000"), how it got there (factory, flashed, found, use)
and the run it was flashed in. scribbler does not know what flashed it: the loaders accept a
program from anyone. A printer from before the history gets its flashed programs as entries
("found") at its next start.

    scribbler chips ID history [CHIP]          # each chip's entries; * is what it runs
    scribbler chips ID use CHIP STAMP|factory  # that program from the chip's next start
    scribbler chips ID forget CHIP STAMP|old   # entries deleted; never the newest

`use` and `forget` work only while the printer is off. A program is complete when its loader is
done with it (the emulator then writes the file in one step); while a flash is half done the
loader keeps `<chip>.bin.partial` next to it and nothing is recorded. The history is part of
the printer's folder: snapshots, golden printers and copies take it along, and deleting the
printer deletes it.

You are told about every flash, whatever made it: a program written by the printer's own
software, or one you chose with `use`, `use-file` or Flash again. The launcher shows a desktop
notification ("K1C: chip "nozzle" flashed - noz0_001_G32-noz0_003_000, 25 096 bytes, SHA-256
3f9a2c1b0d4e; was 77aa01b2c3d4"), the printer's window shows the same line in its status bar for
half a minute, the run's log (launch.log) gets it, and `scribbler status ID` has the latest one
as `chip_flash`. A flash that stops halfway (its `.partial` mark left behind, the file unchanged
for 10 seconds) is reported as "only partly flashed"; what the chip does next is up to the crash
banner. There is no notification for the factory entry a history starts with, or for a program
found at a start. To turn the desktop notifications off, use Preferences > Notifications >
"Notify when a chip is flashed"; the window's status line still shows them. The printer's
`chip-flashes.json` keeps the last 20.

## The chips, one by one

The printer window's **Chips** view (View > Views, a right click on the tabs, or "Details" at a
chip on the Hardware page) and `scribbler chips ID` show each controller chip: what it is and
how it is connected, whether it runs emulated or simulated, the program it runs - the version
in it (Klipper's or Kalico's, from the dictionary; Creality's loader name), its file, size and
SHA-256, and where it came from (the firmware package's own, or flashed on a date: the history
above) - and, while the printer runs, its state (running, in its boot loader, without power,
shut down with Klipper's reason), the version it reported to Klipper, baud, clock, how far
behind real time it is, its last reset and the cause, bytes in and out. Anything that cannot be
known is shown as unknown, with the reason - never guessed.

    scribbler chips ID [status [CHIP]] [--json]
    scribbler chips ID reset CHIP              # its reset button
    scribbler chips ID power-cycle CHIP        # off for a second (--off-ms N), on: memory lost
    scribbler chips ID boot CHIP               # reset into its boot loader, where one stays
    scribbler chips ID use CHIP STAMP|factory --now   # that program at once, the printer running

These are what a hand at the board would do, and faithful: Klipper loses the chip and reports
it ("Lost communication with MCU ..."), and FIRMWARE_RESTART brings it back. A power cycle here
affects this chip alone. The printer's own power switch is modelled where it is known: on the K1 family
the computer switches the three chips' supply with its pin PB28 and holds the mainboard chip's
reset with PA07 (Creality's mcu_reset.sh after a chip stops answering and at a factory reset;
check_fw.py at every Klipper start on the CFS-C firmware) - the three lose power together and
come back from a cold start in their boot loaders, emulated or simulated, and the view says the
printer's computer switched them off.
`use ... --now` holds the chip, replaces its flash with the chosen program and releases it: an
emulated chip runs that program, a simulated one on a serial line uses its dictionary
(a program without one cannot be chosen for a simulated chip). Chips that cannot take a
program while running - simulated ones on USB or CAN, an RP2040 - report this before anything is
changed; without `--now` the program runs from the printer's next start. With a print running
the window asks first. Every action is written to the printer's `chip-actions.log`.
Emulators built before this view report less (the fields show this) and can only reset.

![The Chips view of a Creator 5 Pro: its four chips, each simulated with its Kalico build, and the actions on one](docs/chips-view.png)

Tested and working: a K1C with SimpleAF, its chips emulated and simulated - the status, reset and
power cycle of the nozzle chip, the nozzle chip switched between Kalico and Creality's program
while the printer ran; a Creator 5 Pro with its four chips emulated - the status, the boot
stage of an N32 board and the mainboard chip's ROM loader, and back. Not tested: a Creator 5
chip switched to another program from its history (the image built from public parts has no
FlashForge flasher, so nothing could be flashed into its chips to switch between); the
refusals of simulated USB and CAN chips and of the RP2040; the question asked while a print
runs.

### A chip by itself, for a Klipper host of your own

`scribbler board` runs one controller chip of a printer on its own, without the printer's
computer, so that a Klipper host you are writing or testing can talk to it as it would to a
board on a USB cable or a serial port:

    scribbler board ID [CHIP] [--socket PATH | --port N]
    scribbler board ID stop

The chip (the first one unless CHIP names another) runs simulated or emulated, as the printer
has it, with the printer's firmware and its simulated axes, endstops and heaters, starting where
the printer's do. Its serial line is served on a Unix socket (`serial.sock` beside the printer's
run folder unless `--socket` says where) or on 127.0.0.1:N with `--port N` (the default on
Windows). The command prints where to connect, for example `unix:/.../serial.sock` - a host
that only opens serial devices can be given one with `socat PTY,link=/tmp/board,raw,echo=0
UNIX-CONNECT:/.../serial.sock`.

- A chip on a UART: its bytes are passed on as they are.
- A simulated chip that Klipper reaches over USB (an Octopus's STM32F446, say): it is moved to a
  UART for the run, which gives the same bytes.
- An emulated chip whose firmware talks USB: scribbler is the computer at the other end of the
  cable - it enumerates the chip's USB device and passes on its serial data, as /dev/ttyACM0
  would. When the chip resets (a FIRMWARE_RESTART), the connection closes as the device goes
  away, and the device is enumerated again when it comes back.

The chip keeps to this computer's time and is never slowed down, as a real board isn't: the
slow-down that keeps an emulated printer's own Klipper in step with its chips would leave a host
outside it with a board whose clock it can't follow. One connection at a time: a new one takes
over the line. The printer must be off, and can't be started while its chip runs by itself. `scribbler list` shows the printer as "board", and
`scribbler status ID` has a "board" entry with the chip, how it runs and where its line is.
Chips on a CAN bus can't run by themselves yet.

Tested: a BTT Octopus v1.1 (Klipper v0.12) of a generic CB1 printer, simulated and emulated,
with microklippy (docs/experiments/microklippy.md) homing it the way Klipper does on the whole
printer.

## When a chip crashes

A chip whose processor locks up (its program faults, and faults again in the fault handler) or
that keeps resetting stays that way, as a real one would: scribbler never resets, re-flashes or
restarts it on its own. What it adds is that you can see it, and why. While a printer runs,
scribbler checks each emulated chip once a second. When one crashes:

- the printer window shows a red banner over its page - what happened in a sentence, what to do
  ("Flash the chip again"), and Flash again, Copy details and Report buttons; the launcher's list
  marks the printer red, and a notification reports it;
- the Chips view's state shows how and why ("Crashed and stopped (lockup) at 14:02:31 UTC: a fault
  inside its fault handler at 0x08004a30, where the flash is erased - its program is only partly
  written (16 384 of 36 096 bytes) ..."); the state key stays `dead` for scripts;
- Klipper's messages get scribbler's line under each line the crash explains ("Lost
  communication with MCU 'mcu'"); Klipper's own files are not changed;
- a report is written into the printer's folder, `crash-reports/<time>_<chip>.txt`: the
  diagnosis, the fault's registers, the program the chip runs and the one it was meant to be,
  the chip's flash history and resets. The last 20 are kept; snapshots don't include them.

When the resets are expected - a tool on the printer that reprograms or backs up the chips
switches their power on purpose - press Dismiss on the banner: the banner goes, and the window
and the list say "Running" again. The alert is back if the chip recovers and then fails again, or
another chip fails; chips the printer's computer resets together are dismissed together. Nothing
else changes: the Chips view, the report and `scribbler list` / `status` still say what
happened, and nothing is remembered after the printer is switched off. On a printer started
with your own system (`kernel=FILE`) on which Klipper has not answered, the banner says who
resets the chip and leaves Klipper out.

The diagnosis is worked out from what the emulator reports (the fault registers, the vector
table, the program's bytes) and the chip's flash history: a program only partly written (the
fault handler or the code it jumped to is in erased flash, often with the `.partial` mark a
flash that did not finish leaves), an empty flash, a fault inside the fault handler, or a reset
loop - by the program itself or by the board's reset line. With an older emulator build that
does not report the fault registers, scribbler says so and makes the diagnosis from the PC and
the program file where it can. Flash again offers the complete program the partial one was meant
to be (a history entry that it is the start of), or another file.

    scribbler list                     # ... ! chip "mcu" crashed: partly written program
    scribbler status ID                # one line about it on the error output, the record in the JSON
    scribbler messages ID [--follow]   # "# scribbler: chip "mcu" crashed at ..." under Klipper's lines
    scribbler chips ID                 # its state, and "crash": the diagnosis and its report
    scribbler chips ID use CHIP STAMP --now        # a whole program from the history, at once
    scribbler chips ID use-file CHIP FILE [--now]  # a program file (.bin or Intel HEX) not in the history

`wait` and `run-test` stop at once when a chip crashes - it does not recover on its own -
run-test with the state `chip-crashed` (exit status 2), the crash's reason first among its
errors and the record as `chip_crash`; `logs` and run-test's logs take the run's
`chip-crash.json` and its crash reports. Simulated chips are not watched: they run no program
of their own that could crash.

## Faults: what can go wrong with a part

Any part of a running printer can be made to fail, now or later, and the firmware detects it
through its own sensors, just as on a real printer. A fault acts on the emulated hardware -
the thermistor's reading at the chip's analogue input, the heater's power in the thermal model,
the end switch's pin, the probe's signal, the carriage that does not follow every step, the
filament that does not move, the mains - never on Klipper's or the printer's files. It works the
same with emulated and simulated chips. Faults never clear themselves: one ends when it is
cleared, at the end of its `--for` time, or when the printer is switched off.

| Group | Part | Kinds |
|---|---|---|
| Temperature | each thermistor | open circuit, shorted, stuck, intermittent (a loose wire that opens in bursts), off the block (the hot end's: it reads the air next to it, so the block overheats) |
| Temperature | each heater | dead, weak (part of its power), stuck on (keeps heating after Klipper shuts down, until heat loss balances its power; no thermal fuse is simulated) |
| Temperature | each fan with a speed signal | stalled (the speed signal stops; the fan's cooling is not simulated) |
| Motion | each end switch (or a driver's DIAG line, for sensorless homing) | stuck pressed, never pressed |
| Motion | the probe (a switch, a CR-Touch, the strain gauges) | stuck triggered, never triggers |
| Motion | each motor | skips steps (a layer shift of a given distance), belt slips (a share of the steps above a given acceleration, in whole teeth) |
| Filament | each filament switch | filament removed |
| Filament | the spool | runs out (the switch now; after the end of the filament has gone a given distance further, nothing is fed) |
| Filament | the nozzle | clogged (the extruder turns but nothing comes out) |
| Cables and networks | the serial line to each chip on one of the board's UARTs | noisy (one byte in N, either way, arrives with a bit flipped), cut |
| Cables and networks | the USB cable to each chip on USB (SV08, U1) | unplugged (the chip's device disappears from the system until the cable goes back in; the chip keeps running), loose plug (out for a moment now and then) |
| Cables and networks | each adapter put in with `attach` | unplugged (the system loses the device; the adapter loses its power and settings) |
| Cables and networks | the Ethernet cable (where the printer's network is wired) | unplugged (the network chip reports no link) |
| Cables and networks | the Wi-Fi network (where the printer is on Wi-Fi) | access point gone (scribbler's networks go off the air; each Wi-Fi chip notices the way its real one does, and it is up to the printer to join again when they come back) |
| Storage | the built-in eMMC or SD card, a NAND flash and its SD card, each USB stick | read errors and write errors (one sector in N, the same sectors every time), slow (an SD card or eMMC stays busy after each write; a stick answers later), refuses writes (worn out, read-only), damaged data (one sector in N reads back with a bit flipped) |
| Power | the mains | power cut (the mains signal drops first where the printer monitors it, then after the power supply's hold-up time - 30 ms by default - every board and chip stops at once) |

Only the parts this printer has are offered (`scribbler fault ID list`). When: `now`, after a
time (`+30s`), at a height (`z=2.4`: in the emulator, exact to the step), at a layer
(`layer=5`), at a progress (`progress=40%`) or when Klipper's log says something
(`log=REGEX`) - the last three watched by scribbler from Moonraker and Klipper's log, within
about half a second; how late each fired is written in the run's `faults.log`. On a printer
without Moonraker (the stock K1 family) the layer comes from Klipper through adb, where the
file sets it (`SET_PRINT_STATS_INFO CURRENT_LAYER=`), and progress is not available. For how
long: until cleared, `--for 10s`, or `--for intermittent:200ms/5s` (on and off). Random choices
come from `--seed` and the printer's clock, so a run can be repeated exactly.

    scribbler fault ID list                                    # this printer's parts and what each can do
    scribbler fault ID set nozzle_thermistor=open              # now, until cleared
    scribbler fault ID set x_motor=skip:2mm --at layer=5
    scribbler fault ID set nozzle_heater=weak:40% --at +60s --for 30s
    scribbler fault ID set spool=runout:50mm --at layer=3
    scribbler fault ID set power=cut --at progress=50% --for 20s   # the power back after 20 s
    scribbler fault ID status | log | clear [all|N|PART]
    scribbler fault ID plan FILE.json [--check]                # a list of faults with their times

**Cables, networks and storage** are set by scribbler on the emulators' devices rather than in the
emulated parts' own timing: `now`, after a time, a layer, a progress or a log line (all within
about half a second), not at a height; `--for` ends them, and only the loose USB plug comes and
goes by itself. A noisy or cut line is done in scribbler's relay between the board and the chip,
so it is the same for emulated and simulated chips; chips on USB get the cable faults instead
(their data is in the USB packets, which check themselves). Storage errors reach the printer the
way its storage reports them: an SD card or eMMC answers a read it cannot do with a data error to
its controller, the SPI NAND with an uncorrectable ECC status, a USB stick with an I/O error in its answer.
**Damaged data** is the only fault that can change what is stored - once the printer writes back
what it read - so scribbler takes a snapshot of the printer first (`--no-snapshot`, or untick it in
the dialog, to skip it): every emulator pauses for the copy, which is instant where the file
system can copy on write. The other storage faults never change the image.

    scribbler fault ID set mcu_line=noise:500 --for 30s
    scribbler fault ID set wifi=gone --at layer=3 --for 60s
    scribbler fault ID set storage=read_errors:200
    scribbler run-test ID FILE.gcode --fault "nozzle_usb=pulled --at +30s" --expect "Lost communication"

The window has the same in its **Faults** menu and panel (in the "Test and debug" layout): the
dialog shows what each fault does, what Klipper usually reports, and the matching command
line. While a fault is active, an amber "1 fault active" label appears next to the printer's state
(a blue "1 fault pending" while it waits for its height, layer or time). When Klipper reacts,
a banner quotes its message and how long after the fault it came; a heater stuck on turns the
banner red and offers "Cut power…". Klipper's
console in the window shows an amber scribbler line whenever a fault is set, triggers or is
cleared.
The old control words (`hotend_sensor=open`, `bed_heater=dead`, `fan1=blocked`,
`filament1=out`) still work, and `fault ID set` takes them too.

A **fault plan** is a list of faults with their times, `faults/NAME.json` in the printer's
folder - `[{"set": "x_motor=skip:2mm", "at": "layer=5"}, {"set": "nozzle_thermistor=open",
"at": "+60s", "for": "10s"}]` - set by `fault ID plan`, the window's "Fault plan…", a recipe's
`{"fault": "x_motor=skip:2mm --at layer=5"}` step, and run-test:

    scribbler run-test ID FILE.gcode --fault "nozzle_thermistor=open --at +60s" --expect usual --within 10s
    scribbler run-test ID FILE.gcode --faults plan.json --expect "not heating at expected rate"

With `--expect`, run-test ends `fault-caught` (exit status 0) when Klipper says those words (or
what it usually says to that fault, `usual`) within `--within` (60 s unless given) of the fault,
else `fault-missed` (exit status 2); its result has the faults and Klipper's reaction. A paused
print counts as a reaction ("print paused"): Klipper's filament sensor pauses the print but
reports the runout only in its log file. run-test
sets its faults once the print has begun - on the stock K1 family, after Creality's start sequence
has heated and homed - so to fail the homing itself, set the fault with `scribbler fault ID set`
before starting the print. Not
modelled: a fan's cooling, a filament motion sensor, piezo and pad probes and probes fitted
with `attach`, a brown-out, a thermal fuse, noise on a CAN bus, a USB stick pulled out (it can be
taken out in the USB dialog), storage in the EXPERIMENTAL composite device's card reader.

## A debugger on a chip

You can attach gdb to an emulated chip, much like an SWD probe on its debug pins: scribbler
starts QEMU's gdb server in that chip's emulator, on a port of this computer only (127.0.0.1,
never another address), while the chip keeps running - nothing restarts. In the printer window,
the Chips view has a "Debug…" button for the selected chip (so does the crash banner), and the
command prints the same line to paste:

    scribbler chips ID debug CHIP [--port N] [--wait] [--elf FILE]
    scribbler chips ID debug CHIP off
    scribbler chips ID debug                   # the chips being debugged, and their ports

    $ scribbler chips k1c debug nozzle
    chip "nozzle": gdb server started on 127.0.0.1:3333 (added live: the chip keeps running, nothing was restarted).
      gdb-multiarch -ex "target remote 127.0.0.1:3333"
    ELF: none known for this program (Klipper v0.10.0-...). Load your own ELF with symbols from the same build ...

The port is the first free one from 3333 unless you pick one with `--port`; `status` lists them
as `chip_debug`. The command names arm-none-eabi-gdb or gdb-multiarch if installed, otherwise a
gdb that supports ARM. For symbols, scribbler offers an ELF it knows for the program the chip
runs, after checking that its bytes match: one you gave with `--elf` (remembered for next time),
`<name>.elf` or `klipper.elf` next to the program file, or one that was next to a file you gave
to `use-file`. Otherwise load your own (Klipper's `out/klipper.elf` from the same build).
`--wait` resets the chip and holds it there until gdb continues, so you can follow the program
from its first instruction. `off` stops the server and lets a halted chip run again, like
unplugging a probe.

It behaves like a real probe: halting the chip in gdb stops its processor and its clock, and the
Chips view shows "Chip halted by the debugger". Klipper gets no answer from the chip in the
meantime and may shut down ("Timer too close", "Lost communication with MCU"), as with a real
board; FIRMWARE_RESTART brings it back. A crashed chip keeps its memory and registers, so gdb can
read them where the processor locked up, but it can't make the chip run again (stepi and continue
just wait; press Ctrl+C). Simulated chips are refused, with the reason: none of their program
runs. Nothing is added until you ask, and after the printer's next start no chip has a debugger.

## A rescue system on a K1, and the mainboard chip's debug port

A K1-family printer can start a system of your own in place of the one on its disk, such as
the [nocry](https://github.com/destinal/nocry) project's rescue image, and that system can
read and write the controller chips: the tool head's and the bed's through their boot
loaders, the mainboard chip's whole flash through its debug port (SWD), which the K1's board
wires to two pins of its computer. [docs/swd.md](docs/swd.md) says what of that port is
modelled and what each answer rests on.

    scribbler create rescue-k1 k1c run=emulated adb=on
    scribbler set rescue-k1 network=wifi kernel=nocry-rescue-k1.uImage ports=5560,5555
    scribbler start rescue-k1
    scribbler status rescue-k1          # net_port: the web page (80); net_more: 5560 and 5555

`kernel=FILE` starts the image directly; `kernel=off` goes back to the disk's own system. With
nocryboot on the disk and the rescue image stored by nocry's installer, the real way in works
too: `scribbler touch rescue-k1 780 240 --hold 12` right after `start` holds a finger on the
screen while the boot picture shows. The chips must be emulated (`run=emulated`): a simulated
chip has no flash controller and no debug port.

The rescue system comes up on the Wi-Fi network the printer's own firmware has saved, or opens
an access point of its own, which the emulator cannot join from outside: join `scribbler-open`
on its screen (Wi-Fi > Connect to a network) or in Creality's system beforehand. Its services
for a computer are off until switched on under Advanced > Remote access.

`scribbler set NAME outside=off` cuts a printer off from everything beyond this computer - no
internet, no local network - so a system under test can fetch nothing and send nothing, while
its web pages, adb and the other forwarded ports still answer here. It works for every printer,
and `outside=on` (the default) undoes it.

`scribbler set NAME flash_times=max` makes the mainboard chip take the longest erase and
program times its data sheet allows, to try a programming tool's waits; the chip's log
(`scribbler log NAME mcu`) says afterwards how the tool timed its writes.

An emulated chip holds no copy of Creality's boot loader: its first 12 KiB read as erased
flash until something is written there (a whole image of a real chip, restored over the debug
port, is kept and read back). The loader that answers is scribbler's own model either way.

## Capturing signals: the logic analyzer

scribbler can show what a logic analyzer clipped onto the board's pins would show. It records
the signals you choose on a running printer, each timestamped on the printer's own clock, and
writes them for PulseView and sigrok-cli (`capture.sr`) and GTKWave (`capture.vcd`), plus
Klipper's messages decoded as text (`messages.txt`). Capturing is off until you start it: the
emulators record nothing before that, and the hooks have no measurable cost (see below).

    scribbler capture ID signals                 # the printer's pins by part ("stepper_x step"), and the groups
    scribbler capture ID start                   # Klipper's lines, endstops, drivers, heaters, fans, dir/enable
    scribbler capture ID start --signals line,steps,endstops --for 10
    scribbler capture ID mark "before the homing"
    scribbler capture ID stop                    # writes captures/TIME/ and exports it
    scribbler capture ID start --ring 20 --on klipper-shutdown,chip-crash
                                                 # keeps at least the last 20 s in memory; saved when Klipper shuts down
                                                 # or a chip crashes (or with `capture ID save-ring`)
    scribbler capture ID list | keep CAPTURE
    scribbler capture ID export CAPTURE [--vcd] [--sr] [--rate HZ] [--from S --to S] [--out FILE] [--all-channels]
    scribbler capture ID messages CAPTURE [--chip mcu] [--grep endstop]
    scribbler capture decoder --install          # installs the Klipper decoder in your sigrok decoder folder

Groups: `line` (Klipper's serial line in both directions, as bytes), `endstops` (endstops,
probes, DIAG and other switches), `drivers` (the stepper drivers' UART pins and their
datagrams), `heaters`, `fans` and `motion` (direction and enable) are captured by default.
`steps` (up to 160 000 edges per second per motor), `accel`, `adc` (converter readings), `other`
and `all` are optional. Single signals can be given by id (`mcu.PC2`) or by name
(`stepper_x.step`).

Every signal is labelled with how it was captured (listed in the capture's README.txt):
- **edge**: the pin level as the chip drove it, at the time of the instruction that changed it
  (for a simulated chip, at the time Klipper's clock gives for it);
- **byte**: the exact bytes on the line, at the time the chip received or sent them; their bits
  are drawn at the line's baud rate (USB and CAN lines have none and are drawn at 1 Mbaud, which
  the README notes);
- **transaction**: a driver datagram whose individual bits are not seen;
- **value**: a converter reading, at the moment the firmware took it;
- **reconstructed**: derived rather than seen on a wire. A simulated chip's step pulses have no
  width, so they get Klipper's `step_pulse_ticks` (or its 2 us default), and a pulse shorter than
  one .sr sample is widened to one sample. Each case is listed.

If the disk can't keep up, the emulators wait instead of dropping events: the printer's clock
runs slower, and README.txt reports how long each chip waited. Captures are stored in the
printer's folder (`captures/`). The 10 most recent are kept, plus any marked with `keep`, and
snapshots leave them out.

In the printer window, **Machine > Logic analyzer** opens a pane with Record / Stop for the
chosen groups (or a ring buffer of the last seconds, saved when Klipper shuts down or a chip
crashes), Mark, the list of captures, and a timeline of the selected capture. For each chip the
timeline shows Klipper's messages in both directions as decoded boxes, the line's bytes, the
pins as waveforms, the drivers' datagrams and readings, and the marks; each track shows how it
was captured. The mouse wheel zooms around the pointer, dragging pans, a double click shows the
whole capture, and clicking a message or track shows its details. Find jumps to the next message
containing the text, and Open in PulseView opens the `.sr` file there (or the capture's folder
if PulseView isn't installed).

![The Logic analyzer pane: a G28 X on a K1C, Klipper's tmcuart_send to the Z driver, its bits on the driver's UART pin and the answer](docs/logic-analyzer.png)

In PulseView, open `capture.sr` and add the UART decoder: it takes the first chip's line to the
chip as RX and the line from it as TX (the lines are named for the chip's side, `mcu line to the
chip (RX)`), so set its baud rate (8N1) and stack **Klipper** on top of it. The decoder learns
the dictionary from `identify` if the capture saw Klipper connect; otherwise point it at the
chip's `<chip>.dict.json` in the capture's folder.

The `.sr` file is sampled only as fast as its fastest line needs (at least 4 samples a bit:
1 MHz for Klipper's usual 230400 or 250000 baud), and it leaves out the channels that never
change during the capture (README.txt lists them with their level; the VCD has them all, and
`--all-channels` keeps them). Both matter in PulseView: each time a decoder is added or changed
it decodes the whole file again (about 4 s for 45 s at 1 MHz on a fast desktop; README.txt
warns above 20 million samples, and `--from`/`--to` export a part), and on a Wayland desktop it
draws every channel again for each movement of the pointer, so a 45 s capture with 28 channels
on a 4K screen at 150 % put it half a minute behind a 1000 Hz mouse. With the 13 channels that
change it keeps up. If it still lags, start PulseView with `QT_QPA_PLATFORM=xcb`.

Measured cost, on a K1C (three emulated chips) on a busy 20-core host, as the chips' CPU time.
Idle for 60 s with capture off: 89 % of one core without the hooks and 92 % with them (three runs
each, ranging 88-91 % and 88-96 %). Five squares of 180 mm at 250 mm/s: 35.6 s of CPU without the
hooks and 35.7 s with them (five runs each, ranging 33-39 s). While recording the default groups:
33.8 s; with every step edge as well (3.7 million events in 137 s, 0.16 MB/s): 30.7 s, and the
chips never had to wait for the disk. All differences are within the spread between identical
runs on that host.

Not captured yet: SPI and I2C transfers of bus devices, LED strips, CAN frames, hardware PWM,
the filament units' pins and the pins of the printer's Linux board.

## The printer report

Printer > Export printer report in the launcher (also the window's Machine menu, the list's
right-click menu) or `scribbler report ID [FILE.zip] [--list]` makes one zip to attach to a bug
report: the versions (scribbler, the emulators, the operating system, the processor), the printer's
settings, hardware file, description and configuration, the chips' states and flash histories,
its crash reports, klippy.log and moonraker.log, the run's log, the emulators' messages, the
serial console, the chip actions, the status and Klipper's messages. Never the chips' programs,
the disk image, screenshots or G-code files. Logs keep their last 2 MB (klippy.log also its
first 256 KB, where its configuration is), the console its last 1 MB; the zip stays under 25 MB.
It works with the printer running or off (then from what the last run left behind).

Private details are removed before anything goes in, each value replaced by a placeholder such
as `<lan-ip-1>` - the same one in every file, so the logs still line up: the home folder, the
printers' folder and the temporary folder (every spelling, on Linux, macOS and Windows), your
user name, this computer's name, tokens and keys, Wi-Fi names and passwords, serial numbers,
MAC addresses, IP addresses (not 127.0.0.1, nor the emulators' own 10.0.2.x and 10.0.3.x), and
e-mail addresses. Only these are searched for; README.txt in the zip lists what was removed and
how often, never the values. The window shows every file as it will be saved before anything
is written; `--list` prints the same and writes nothing. Without FILE the zip goes into
Documents as `scribbler-report-ID-DATE.zip`.

## Golden printers and recipes

A **golden printer** is a switched-off printer kept as a snapshot in a useful state: first-start
pages done and the self-check run, or SimpleAF installed and calibrated. A new printer created
from one (`scribbler create NAME from=SNAPSHOT`) starts there in seconds instead of half an hour
or more. `scribbler snapshots` lists them; `snapshot`, `restore`, `snapshot-delete` manage them.

A snapshot contains the maker's firmware, so none can be shipped. Instead there are **recipes**: scripted setup
steps, shipped with this program (host/core/recipes/), that build the same golden printers from
your own firmware, and rebuild them after an update of the emulators:

    scribbler recipe list                          # the recipes, their models, what each starts from
    scribbler golden list                          # each recipe's golden printer and whether it has been made
    scribbler golden make ke-stock                 # a new Ender-3 V3 KE, first start and self-check (12 min)
    scribbler golden make cr10se-stock             # a new CR-10 SE, first start and self-check (35 min)
    scribbler golden make e5max-stock              # a new Ender-5 Max, first start and self-check (30 min)
    scribbler golden make e5max-simpleaf           # from e5max-stock: SimpleAF, Kalico in all three chips, calibrated (12 min)
    scribbler golden make e3v3se-simpleaf          # a new Ender-3 V3 SE with SimpleAF, calibrated (39 min)
    scribbler golden make k1c-stock                # a new K1C (--model k1-se: a K1 SE), first start and self-check (23 min)
    scribbler golden make k1-simpleaf              # from k1c-stock: SimpleAF, calibrated -> k1c-simpleaf (12 min)
    scribbler golden make k1c-simpleaf-cfs-afc     # from k1c-simpleaf: the K1 CFS kit with AFC (4 min)
    scribbler golden make k1max-cfsc-stock         # a new K1 Max on the CFS-C line, first start and self-check (30 min)
    scribbler golden make hi-cfs-stock             # a new Hi with a CFS box, first start and self-check (40-50 min)
    scribbler golden make k2-stock                 # a new K2 (--model k2-pro: a K2 Pro), first start and self-check (30-50 min)
    scribbler golden make k3-stock                 # a new K3 with its CFS nano, first start and self-check (2 h)
    scribbler golden make sparkx-stock             # a new SPARKX i7, first start and self-check (42 min)
    scribbler golden make sv08-stock               # a new Sovol SV08, its first start (4 min; you supply the image)
    scribbler golden make u1-stock                 # a new Snapmaker U1, first start and device calibration (1.5 h)
    scribbler golden make u1-extended              # from u1-stock: the community's Extended Firmware (3 min)
    scribbler golden make u1-afc                   # from u1-stock: Extended Firmware with AFC, AFC turned on (6 min)
    scribbler golden make u1-afc-cfs               # from u1-afc: a CFS on a USB to RS-485 adapter, AFC's installer (3 min)
    scribbler golden make creator5-pro-ocfs        # a Creator 5 Pro from OCFS's package, its whole first start (1-1.5 h)
    scribbler golden make pi02w-dietpi             # a Raspberry Pi Zero 2 W with DietPi; KIAUH installs Klipper, Moonraker, Mainsail (1.5 h)
    scribbler golden make creator5-ocfs            # the same for a Creator 5
    scribbler create "My K1C" from=k1c-stock       # then: a printer from it, in seconds

`golden make` creates a temporary printer, runs the recipe on it (its window opens in the
launcher if one is open), takes the snapshot and deletes the printer; the steps and how long
each took are written to `<work>/recipe-logs/`. A recipe that starts from another recipe's golden
printer tells you so (`--with-base` makes that one first). If a step fails, the message names it
and the printer is kept, switched off, for inspection. Printers with our adb service get the adb
daemon that comes with the program (as `create ... adb=on`: the packages' `tools/nocry-adbd-*`, or
a build from source's `<work>/tools/`); `--adbd FILE` uses your own build instead. `recipe run PRINTER ID` runs a
recipe's steps on an existing printer; `name=value` sets a recipe's parameters (for SimpleAF:
`saf_repo=`, `saf_ref=` - a git URL or a bundle file on this computer). The SimpleAF and AFC
recipes need the internet on the printer's side (they clone from GitHub), and so does a Creator 5's
first start from OCFS (it fetches OpenCreator, Kalico, Moonraker and the web pages); the times are
from one computer, most of them with fast heating on while the recipe ran (the golden printer has
it off again).

What a recipe is: a JSON file with the models (and firmware) it is for, what it starts from (a
new printer, another recipe, a snapshot), the settings it needs, its steps, and the golden
printer's name and note. Steps: start, stop, power_cycle, wait (`ready`, `idle`, ... as `scribbler
wait`), gcode, adb (a command; `until` repeats it), adb_bg (a long one such as an installer, left
running on the printer, its log followed), push, git, control, set, tap (`after`: each touch waits
for a fresh line of a log; `again`: a second touch that long after), swipe (`[x1, y1, x2, y2]`: a
finger put down, drawn to the end in 25 moves over 1.5 s and lifted, checked as a tap is), attach
(an adapter or filament box, in the syntax of `scribbler attach`: `"usb-rs485 name=rs485a"`), wait_log (`fail`: a line on
which the step fails at once), message,
sleep, fetch (a file from an https address, kept only if it has the SHA-256 and size the recipe
names), install_update (a firmware update file installed on the switched-off printer, as
`scribbler install-update`). Screen taps are checked against what the printer's screen app writes in its own log
("change language btn clicked", "load page selftestall"), or against the screen changing at all;
no picture of the maker's screens is in a recipe or in this repository. Your own recipes go in
`<work>/recipes/*.json` (one with a shipped recipe's id takes its place); `recipe show ID` prints
a shipped one to start from. A recipe may turn speed-ups on while it runs (`"speedups":
{"fast_heat": "on"}`); the golden printer has them off again, and its note says they were used.
The Ender-5 Max's recipe heats 5 times faster rather than 20: the printer's screen ends the
self-check ("hotbed power corrupt") when the bed warms up too quickly, and 10 times set it off.

`scribbler touch ID X Y` takes the place in the screen's pixels as the printer's window shows it,
turned as the screen is mounted: 800 x 480 on a K1, K2 or K3, 320 x 240 on a Hi, 272 x 480 on
a Nebula Pad printer as built (480 x 272 in the landscape holder). Until December 2026 the K2
family, the K3 and the Creator 5 took their taps in the panel's own 480 x 800 frame instead
(and a Nebula Pad in the landscape holder in 272 x 480), scaled onto the window; `--frame WxH`
still reads them that way, for scripts written then (`--frame 480x800`). Recipes give their own
frame (`"screen"`) and are not affected.

### Firmware built by others: the Snapmaker U1's Extended Firmware

A Snapmaker U1 is created from an update file, and can install another one later, as the real
printer does from a USB stick:

    scribbler create NAME snapmaker-u1 [FILE]      # a new, empty printer from Snapmaker's update (or FILE)
    scribbler install-update ID FILE               # FILE installed on a switched-off printer, its data kept

`install-update` rewrites both slots' boot and system partitions and keeps the printer's own
data (settings, calibrations, Wi-Fi, files); the root file system's kept overlay is cleared as
the printer's updater clears it, and adb is put back on a printer created with it. The firmware's
own updater works as well - the screen's Local Update from a USB stick (`scribbler usb ID plug
FILE`): it re-flashes the chips through their ROM's USB loader, writes the other boot slot and
restarts, and the emulator then starts the printer from that slot (the boot control record in
`misc` names it; the kernel and the Klipper configuration are taken from there, and adb and the
Wi-Fi network are put back as `install-update` puts them). `install-update` is the quicker way.

When FILE was not built by Snapmaker, `create` and `install-update` print a one-line note and carry on:

    note: this update file says it is "2.0.0-paxx12-24" (variant "extended"), built from Snapmaker's
    2.0.0.205_20260914173503. It was not built by Snapmaker; scribbler uses it anyway.

Nothing is refused and nothing is asked; `status` then has `firmware_says`. How it is detected:
from what the file says about itself - the version in its header (Snapmaker's are four numbers), whether
the Linux board's image was packed with Rockchip's packer, and the root file system's version
files (`/etc/FULLVERSION` in Snapmaker's form of version and build date; no `/etc/BASE_VERSION`
or `/etc/BUILD_PROFILE`). Its limits: an update file carries check sums but nothing that could
prove who built it, so this is recognition, not proof - a rebuild that kept all of Snapmaker's
marks would pass as Snapmaker's, and a future Snapmaker build that numbered itself differently
would get the note.

The community's [Extended Firmware](https://github.com/paxx12-snapmaker-u1/SnapmakerU1-Extended-Firmware)
(paxx12's; Snapmaker's firmware with Mainsail alongside Fluidd, a settings page, SSH, camera and
timelapse services) is meant for a printer that has already run Snapmaker's firmware: on a new, empty
printer it cannot make the certificates its MQTT broker needs, and Klipper does not connect. So
it comes as a recipe on top of the stock golden printer:

    scribbler golden make u1-extended              # needs u1-stock (--with-base makes it first)
    scribbler create "U1 extended" from=u1-extended

The recipe fetches the project's tagged release v2.0.0-paxx12-24 from its GitHub releases, keeps
it only if it has the SHA-256 and size the recipe names, installs it with `install-update`,
starts the printer, checks the version the firmware reports, that Mainsail is installed and that
the calibrations are unchanged, homes once and takes the snapshot. Only a tagged release can be
named by its hash. v2.0.0-paxx12-24 is built from Snapmaker's 2.0.0.205, while u1-stock runs
2.1.2.159: a step back in Snapmaker's version, which the firmware accepts (it puts its own
printer.cfg, fluidd.cfg and moonraker.conf back; the chips run 2.0.0.205's programs). The
project's rolling build of its develop branch is on 2.1.2.159 but is rebuilt at every push:
download it yourself and give it to the recipe, `scribbler golden make u1-extended --as
u1-extended-rolling update_file=FILE`. The firmware's own settings are left at its defaults:
Fluidd as the web page, SSH off, its settings page behind the screen's Advanced Mode. Where its
SSH server is switched on, the printer's port 22 is at `status`'s `net_more` "22".

### AFC on the Snapmaker U1, and a Creality CFS on it

[AFC](https://github.com/AFCProject/AFC-Klipper-Add-On) publishes a build of the Extended
Firmware with AFC in it (v1.3.0's `U1_extended_develop_2.1.2_AFC_1.3.0.bin`; `base_2_0=on` takes
the `main_2.0.0` one). Two recipes make a U1 with it, and one with a CFS:

    scribbler golden make u1-afc                   # needs u1-stock
    scribbler golden make u1-afc-cfs               # needs u1-afc
    scribbler create "U1 AFC CFS" from=u1-afc-cfs

u1-afc fetches the update file (kept only with the SHA-256 and size it names), installs it and
turns AFC on as a user does: the screen's Settings, Maintenance, Advanced Mode (the firmware's
settings service runs only with it), a restart, then the setting "AFC" through that service. The
first start with AFC changes the chips' configuration; Klipper restarts on its own, its RFID reader's
reset pin is still held, and it stops ("System Failed to Start" on the screen). Restarting Klipper's
service clears it, as it does on the printer; the recipe does that and taps "Got it".

u1-afc-cfs attaches a USB to RS-485 adapter and a CFS feeding tool head 1, runs AFC's installer
(an additional unit, Creality CFS, its defaults: the box on AFC's tool head e0) and restarts
Klipper. AFC's CFS file expects Creality's kit cable, a CH340 (1a86:7523, Linux's ttyUSB, the
`/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0` that `ls /dev/serial/by-id/` shows). The U1
firmware's udev rules open only ttyACM and ttyS to all users, and Klipper runs as lava, who is
not in `dialout`: AFC's open fails with "Permission denied" and the box is "NOT RESPONDING". A
user with that cable adds a rule, and so does the recipe: `KERNEL=="ttyUSB[0-9]*", MODE="0666"`
in `/etc/udev/rules.d/61-usb-serial-ttyusb.rules`. One more thing: AFC restores the lane
each tool head had without checking that the lane still exists. A U1 that ran AFC with filament
in head 1 remembers that head's own lane "e0", which the box's lanes replace, and the first T0
stops with "e0 Unknown"; after a G28, `SET_LANE_LOADED LANE=lane1` then `UNSET_LANE_LOADED` in
AFC's console clears it. u1-afc leaves the heads empty, so the recipe only checks. Klipper's and
AFC's configuration files are exactly what AFC's installer wrote.

## By hand

Without the launcher - the Ingenic boards (for the Hi see its own section):

    ./build.sh                                   # fetches QEMU 11.1.3, adds the machine, builds
    ./run.sh nebula <eMMC image>                 # a window with the screen; serial console in the terminal
    ./run.sh k1 <eMMC image>                     # a K1's mainboard: its 480 x 800 panel lies on its side, the
                                                 # window shows it upright (rotate=270 unless set otherwise)
    ./run.sh nebula,rotate=90 <eMMC image>       # the picture turned clockwise (90, 180, 270): the
                                                 # KE's screen is mounted on its side; the mouse follows
    ./run-machine.sh <eMMC image> <printer.cfg> <firmware folder>   # the board and the printer's chips together (see below)
    SCALE=2 ./run.sh nebula,rotate=90 <image>    # the same picture in a window twice the size

An eMMC image is a full-disk image of a board: a backup made with `nocry backup`, or a new one
made from a firmware file with nocry (7,820,083,200 bytes is the size of the boards' eMMC - measured
on a K1 Max and a Nebula Pad, assumed for the K1, K1C and K1 SE; the partition table ends 1,664
sectors before that, room for a backup table; the file is sparse):

    truncate -s 7820083200 board.img
    nocry restore --target board.img --os Ender-3_V3_KE_1.1.0.12.ingenic --yes

`-bios FILE` starts a first-stage loader from a file instead of the one on the image (like
`nocry run-spl` on a board). `-d unimp` logs every access to a register that has no model.

## The printers one by one

The Allwinner T113 printers (the Creality Hi, the Ender-3 V4, the K2 family, the K3, the
SPARKX): one machine, `-M creality-t113` in `qemu-system-arm`, with what differs between printers as
its settings (screen size and type, the panel's identity, which serial port carries what, the
boards on the RS-485 line); `-M creality-hi` is the same with the Hi's. The launcher creates a
printer from Creality's update as published for download and starts board and chips together:

    scribbler create "My Hi" hi          # or: k2, k2-pro
    scribbler start my-hi                # gui/build/scribbler-gui --start my-hi: with its window

An update does not carry the first loader, the partition table or U-Boot's environment: the
image builder generates those, and they have not been compared with a real printer. The
printer's web pages are forwarded from its Wi-Fi network: join "scribbler-open" (or "scribbler") on its screen first.
(`tools/hi` holds the scripts the Hi was first brought up with; the launcher has taken over.)

### Your own printer on a Raspberry Pi (3B, Zero 2 W)

`scribbler create NAME generic-pi02w CARD.img cfg=printer.cfg fw.mcu=klipper.uf2 network=wifi` (or `generic-pi3b`)
makes a Pi from the SD card image you'd use. The Pi's config.txt and cmdline.txt are followed at every start, as its
firmware would, also when the Pi reboots itself.

- **MainsailOS** (tested: 3.0.2) has Klipper, Moonraker and Mainsail on it already; it's the default on the Pi 3B
  and the Zero 2 W.
- **DietPi on the Zero 2 W** (`os=dietpi`) is the lightest system for the Zero's 512 MB (measurements below), and is
  to become the Zero's default once the emulator's USB fix is in. DietPi doesn't come with Klipper, so the recipe does
  what a DietPi user does, and keeps the result as a golden printer that new Zero 2 W printers start from, ready:

      tools/build-klipper-generic.sh skr-pico e6c3e65fd583f2759f60dbec20a559e45d08fbd3   # the SKR Pico's firmware
      scribbler golden make pi02w-dietpi
      scribbler create "My Zero" from=pi02w-dietpi

  It takes DietPi's image for the Zero (`DietPi_RPi234-ARMv8-Trixie.img` from dietpi.com/downloads/images, unpacked,
  in the firmware folder) and sets the printer's copy of the card for DietPi's unattended first start
  (`first_boot=unattended dietpi_software=git,python3`: AUTO_SETUP_AUTOMATED=1 in dietpi.txt, and DietPi's Git and
  Python 3), Wi-Fi and the serial console, leaving DietPi's passwords as they are. Once DietPi has set itself up,
  KIAUH (from github.com/dw-0/kiauh) installs Klipper, Moonraker, Mainsail and nginx with its own command line, as the
  dietpi user. KIAUH's settings pin Klipper to the commit the SKR Pico's firmware is built from. The printer is the
  recipe's example printer.cfg: a small CoreXY printer on a BTT SKR Pico in the Zero's USB port. Outside access is on
  only while the recipe sets it up, and off again in the golden printer. The recipe ends by shutting the Pi down from
  inside, as you would before taking its power away (DietPi keeps /var/log in RAM and saves its folders at shutdown).
- **USB on DietPi, for now:** the recipe puts the USB port on the mainline dwc2 driver, as MainsailOS sets it
  (`usb_driver=dwc2`: `dtoverlay=dwc2,dr_mode=host` in config.txt; `status` says which driver a Pi printer runs,
  `usb_driver`). DietPi's own choice on the Zero, Raspberry Pi's dwc_otg driver, isn't emulated well enough yet: with
  a board talking over USB, the SD card's writes can fail. This goes away once it is. Until the emulator's dwc2 fix is
  in, the Wi-Fi on dwc2 is slow (about 35 KB/s instead of 1.4 MB/s), so the recipe's downloads take hours.

  Measured on the same Zero 2 W with a BTT SKR Pico on USB (2026-12-12; emulated, on a busy computer, so the times
  are long; fast heating for the print). DietPi: a printer from the recipe's first golden printer, with the dwc2 line;
  nginx wasn't running in it.

  | | DietPi | MainsailOS 3.0.2 |
  |---|---|---|
  | Memory Linux has | 462 MB (GPU 16 MB) | 352 MB (GPU 128 MB, MainsailOS's `[pi0]` setting) |
  | In use at idle, Klipper ready | 132 MB, no swap used | 177 MB, and 36 MB in swap |
  | In use while printing | 135-142 MB | 180-181 MB, 35 MB in swap |
  | Klippy, Moonraker, nginx | 33, 58, (not running) MB | 32, 34-36, 13 MB |
  | From power on to Klipper ready | 88 s | 576 s |
  | A reboot from inside, back to ready | 92 s | 630 s |
  | Its first start, to Klipper ready | 1 h 20 min by the recipe (DietPi 35 min, KIAUH: Klipper 31, Moonraker 13, Mainsail 2) | 1125 s (Klipper is on the image) |
  | A print (homing, 3 layers) | complete; first layer at a true 0.20 mm (height check: ok) | the same |

Before the first start, scribbler sets up the printer's copy of the card the way you would by hand: only the files the
system offers for it, on the boot partition. The system itself is a normal one and nothing inside it is changed. Your
image file stays as it is, and `status` shows what was set (`card_setup`).

- **Wi-Fi:** `network=wifi` sets up the Wi-Fi as Raspberry Pi Imager does (cloud-init's network-config), or on a
  DietPi card as DietPi's guide says (the network in dietpi-wifi.txt, Wi-Fi on in dietpi.txt);
  `wifi_network=scribbler`, the default, WPA2 with the password "scribbler", or `scribbler-open`. The Pi 3B's chip is a BCM43438,
  the Zero 2 W's a 43436P (boards made since November 2025; `set ID wifi=43436s` for an earlier one). Bluetooth isn't
  emulated.
- **Controller boards:** on USB (the Pi 3B's sockets; the Zero 2 W's one port, as through an OTG adapter, or the four
  sockets of a hub in it: `set ID usb_hub=usb2`, or `usb1` for a full-speed one), on CAN through
  a USB-CAN adapter (Pi 3B), or on the 40-pin header's UART (`serial: /dev/ttyAMA0` or `/dev/serial0`, with
  `dtoverlay=disable-bt` as MainsailOS has it): a BTT SKR Pico built for "UART0 on GPIO0/GPIO1", or a K1 mainboard.
- **Serial console:** on from the first start, for printers made with 0.1.32 or later: scribbler adds
  `console=serial0,115200` to cmdline.txt, as raspi-config's "login shell over serial" does (DietPi has it already, and
  `CONFIG_SERIAL_CONSOLE_ENABLE=1` in dietpi.txt). The window's Serial console page shows the boot messages and a login
  prompt. It follows the header's pins: the PL011 where config.txt moves Bluetooth off it (`dtoverlay=disable-bt`, as
  MainsailOS has it), otherwise the mini UART (DietPi). When printer.cfg puts a board on the header's UART
  (`/dev/ttyAMA0`, `/dev/serial0` or `/dev/ttyS0`), the serial console is left off (on DietPi: set to 0, and DietPi
  turns it off itself), because the board needs that port; `status` says so. Printers made earlier keep their card as
  it was: turn it on inside the Pi (raspi-config, Serial Port).
- **DietPi's own Klipper?** DietPi's software list has no Klipper, Moonraker or Mainsail (OctoPrint only), so KIAUH
  puts them on, as on a real DietPi. On a DietPi card printer.cfg goes to /home/dietpi/printer_data/config.
- **Reboots:** when the Pi reboots itself (or its watchdog resets it), scribbler starts it again from the card, reading
  config.txt and cmdline.txt anew as the Pi's firmware does, and a kernel an update installed. Raspberry Pi OS's first
  start (MainsailOS's) changes the disk's ID and cmdline.txt; before 0.1.32 a restart after that didn't find its
  system. MainsailOS's first start doesn't reboot by itself: the restart seen on new cards was its watchdog, which
  fired while systemd reloaded itself on a busy computer, and since 0.1.32 the Pi's time is kept to what it gets
  done while its watchdog runs, so the first start goes through to Klipper in one go.

### The Creality Hi (F018, firmware 1.1.0.79)

What works (2026-11-29):

- OP-TEE and U-Boot from the update start, U-Boot loads the kernel from the image, Creality's
  Linux 5.4 comes up on both cores without warnings about missing hardware, and the interface
  appears about 70 seconds after power-on.
- The start-up picture: the firmware decodes its JPEGs with the chip's video engine, which is
  modelled for that.
- Screen (240 x 320, mounted on its side) and touch (Goodix GT9xx): the mouse is the finger.
- Wi-Fi: Creality's driver for the AIC8800DC chip finds the emulated chip, loads its firmware
  and scans. Two networks are on the air: "scribbler" (WPA2,
  password `scribbler`) and "scribbler-open" (open), for trying what a program does with a right and a wrong password. The
  first-start pages were completed on Wi-Fi.
- USB (OHCI/EHCI), the real-time clock, the IOMMU, the clock controller.
- Three controller chips (mainboard, tool head, bed) run Creality's Klipper firmware; at power-on
  the printer's update tool talks to their boot loaders as on the machine.
- The X and Y motors are closed-loop drives on an RS-485 line: their boot loaders and their
  own protocol are answered (parameters, faults, stall modes).
- The first-start self-check runs to its end: heating, both fans, homing (X and Y on end
  switches, both Z motors against their limit switches), probing the bed through the nozzle's
  pressure sensor (a CS1237), filament cutter calibration, input shaping with the two LIS2DW
  accelerometers, and an 81-point bed mesh. The camera check fails: there is no camera.

Since then, started from the launcher: the whole first start and self-check by the recipe
hi-cfs-stock (2026-12-02, with a CFS box fitted); a two-colour job with the box (below); and,
with its three chips simulated (2026-12-05), homing, a mesh, input shaping and a print to its
end. Missing: a camera, sound (the printer's device tree switches its sound card off; it has
a buzzer). Measured on one computer on 2026-11-29, the emulated T113 ran at about a quarter of
a real one's speed; the processor emulation has been made faster since, and has not been
measured against a real Hi.

### The Ender-3 V4 (F009), firmware 1.1.0.57

    scribbler create "My V4" ender3-v4
    scribbler start my-v4

The Hi's mainboard (the same device tree, byte for byte, the same three chips) in a bed slinger
with ordinary stepper drivers on X and Y, one Z motor and no filament box. Tested in runs
through the launcher:

- U-Boot's start-up picture from the second second (the V4's update is the only one that
  carries one, written where the update writes it), then Creality's boot pictures and the
  interface, upright (the V4's panel is mounted the other way round from the Hi's), in about
  75 seconds; touch; the Wi-Fi list, joining, DHCP.
- All three chips through the printer's update tool, Klipper ready after about two minutes;
  nothing is on its RS-485 line, and the printer's tools wait for the boxes and motors it
  might have, then carry on.
- The first-start pages (language, obstructions, privacy, Wi-Fi, time zone, Creality Cloud) and
  the self-check from the screen, with no filament loaded: nozzle heating, hot-bed heating,
  heat-break fan, model fan, cutter check, input shaping and auto-levelling (7 x 7) pass; the
  camera check fails - no camera is emulated.
- A print from the screen: Creality's sample "Wheel logo" from the printer's own files, with
  the levelling before it, to its end, three times ("Print complete" on the screen, which goes dark at the end of a
  print until touched). The screen wants the spool holder's
  filament set first (the spool icon, Edit: Generic PLA and a colour).

New in the simulated machine with it: the V4's purge position is found the same way as its
cutter, by running X against the frame at the other end until the X driver reports "stalled"; the
switch at the cutter (its blade at rest, or the lever pushed in) works without a filament
box; the filament switch and the hot-end fan read the way the V4's configuration has them.
`scribbler control ID filament0=out` takes the filament out (the self-check wants none);
`=in` puts it back (for printing). Assumed: where the cutter's lever and the frame are (in
the middle of the range the firmware accepts), how far the lever moves the switch, that the X switch
gives a high level when pressed.

### The K2 (F021) and K2 Pro (F012), firmware 1.1.7.1

Tested in runs through the launcher (2026-11-30):

- U-Boot reads the panel's identity over MIPI-DSI and tells the kernel which panel it is;
  Creality's interface appears at 480 x 800 about 105 seconds after power-on. The boot
  pictures play; touch works; the network page lists both Wi-Fi networks.
- Both controller chips go through the printer's update tool, and so do the two closed-loop
  motors and the RFID board on the RS-485 line. The extruder's closed-loop drive hangs behind
  the tool head's chip, on its own serial port, and is answered there. Klipper: "All
  motors are normal", "Printer is ready".
- The first-start self-check runs to "Self-Check Completed", all seven items: nozzle and bed
  heating, both fans, cutter calibration with the first homing (X against its drive's stall
  line, the nozzle wiped on a silicone wiper while its strain gauge is checked), input
  shaping, and auto leveling with Z alignment and the bed mesh.
- The K2 Pro, from the same update: boot, Klipper ready, and the self-check to its end in one
  run in which the cutter's lever was 0.1 mm off; with that corrected the cutter item
  passed in a second run, which was not run to the end.

Belt-tension modules are a part that can be fitted (`scribbler set k2 belt_modules=on`), left
off for the K2 and K2 Pro: their configuration names the modules, but they are, as far as we
know, only on the K2 Plus. Without them the firmware starts and checks itself as above.

Since then: the golden printers k2-stock and k2-pro-stock by the recipe k2-stock (2026-12-04:
the first-start pages, Wi-Fi with its password and the whole self-check, the K2 Pro's cutter
item included); a CFS box fitted (`set cfs=on`, see "The CFS filament box"); and on each, with
both chips simulated (2026-12-05), homing, a mesh, input shaping and a print. Missing: the
chamber camera (the firmware looks for it on the USB port every ten seconds), Ethernet (the
driver finds no PHY and gives up). The resonances input shaping finds are the simulator's
own, not a K2's.

### The K3 (F039), firmware 4.0.3.3.17

    scribbler create "My K3" k3
    scribbler gcode my-k3 NOZZLE_LOAD NOZZLE=1           # pick up the second hot end (needs its Wi-Fi joined)

Tested in runs through the launcher (2026-11-30):

- It boots from one SPI-NAND flash chip, as the printer does: U-Boot and the kernel find the
  chip, attach UBI, mount the system, and the firmware formats its own data volumes on the
  first start. The flash image - Allwinner's layout, UBI with its volumes - is built by the
  launcher itself. Its SD card holds G-code and logs, and the launcher reads them from there.
- Its writable volumes (the overlay `rootfs_data`, and `UDISK` with its Klipper configuration)
  are UBIFS, which the launcher reads and writes with its own code, on Linux, macOS and Windows alike
  (no mkfs.ubifs): what the printer last wrote is read from the journal, as the printer's
  kernel would at its next start. `create ... adb=ADBD` puts the adb service into its overlay,
  as on the eMMC printers (`adb_via=stick`: on a USB stick the firmware runs a script from,
  the way K3s made before 2026-12-01 have it). Its printer.cfg in UDISK is read, never written.
- The interface (a different program from the K2's) appears about two minutes after
  power-on; touch works.
- Wi-Fi: the Realtek RTL8189FS, a chip whose driver does the 802.11 conversation itself, so
  the model plays the air - beacons, answers to scans, authentication, association. Scan, join
  and DHCP were tested on the K3; WPA2 with a right and a wrong password on a K2 given the same
  chip.
- Its main controller, a GD32H737 (Cortex-M7), runs Creality's Klipper firmware unchanged, and
  so does the tool head's chip; both pass the printer's update tool at power-on, and Klipper
  reports ready. This chip drives X, Y and Z itself - coil currents by PWM and ADC, no driver
  chips - while Klipper still sends it ordinary steps.
- It homes: X and Y by the motors' back-EMF - the simulated machine has the coils, and the
  firmware's own stall detection finds the frame - refined by the knock the tool head's motion
  sensor (LSM6DSOE) records; Z on the nozzle's pressure sensor.
- It changes nozzles: the rack with its four hot ends, the clamp, the switches and the eddy
  sensor are simulated, and Creality's offset calibration (`XYZ_OFFSET_CALC`) puts back and
  fetches every nozzle and saves four offsets. The launcher's 3D view shows the rack and where
  each hot end is.

- The first-start self-check from the screen, with no filament loaded: nozzle and bed heating,
  both fans, "Nozzle pick/place calibration" - the firmware finds the rack by creeping a
  carried hot end against it and feeling the jolt - and "Cutter calibration" pass.

  The printer then came to its home screen; the items after those two were not read.

- Its feed unit, the CFS nano (the screen's "Filament Feed System": one motor and a selector
  for four separate filament paths, one to each hot end), is fitted unless switched off
  (`scribbler set my-k3 feed_unit=off`). It is a model of the unit on the printer's RS-485 line -
  its replies, four filaments each on its own path to a hot end, their odometers - not the
  unit's own processor. The printer finds it at power-on and the Filament page shows four
  spools. The unit has no tag reader; the K3's separate board that reads the spools' tags is
  emulated alongside it, so a tagged spool shows with its colour and material when its filament is
  pushed into the unit (`scribbler set my-k3 feed_unit_tags=A=petg/00FF00/40,B=none`), and a
  spool without a tag is set on the screen. Loading and
  unloading a slot from the screen ran to "completed", the cut included.
  `scribbler control my-k3 nano_a=out` (in, empty, jam, ok; `nano=off`) is the person at the unit.

- The feed unit can also run **its own program**: `scribbler set my-k3 feed_unit_emulation=firmware`
  (back with `=model`). Then the file your printer's firmware ships for the unit
  (`cfs4_300_G31-cfs4_326_000.bin`; scribbler carries none of Creality's programs) runs in an
  emulated chip of the unit's type, in its own emulator on the printer's RS-485 line,
  behind a small boot loader of ours (`firmware/unit-boot`: Creality's is not in any firmware
  package). The unit's board is simulated on the chip's pins: its two motors, the selector
  cam and its home sensor, the inlet and buffer sensors, the odometer wheels, the four lights.
  The printer's power-on tool finds it, Klipper connects (as "CFS-Nano-Pro": that is how the
  program of board 300 identifies itself), filaments pushed in are pre-loaded and their tags read,
  loading, unloading and printing with nozzle changes work as with the model, and
  `feed_unit_program=blank` shows the printer writing the program into the unit at power-on.
  `feed_unit_hardware=200` is the other board the K3's firmware has a program for (no
  buffers). `scribbler log my-k3 unit-console` is the program's own log. It is the real
  program in a simulated world: what the program reports and does is its own; the mechanics and
  sensor levels around it, and the boot loader, are our assumptions. The model is the
  default and was corrected based on what the program showed.

- **Which units have a firmware option** (each the program of your printer's own firmware package,
  in an emulated chip behind our loader `firmware/unit-boot`; the model stays the default):
  the CFS nano on a K3 (RS-485) and on a SPARKX i7 (CAN, board 015) - `feed_unit_emulation=firmware`;
  the CFS box of the Hi and the K2 family (cfs0, RS-485) and the SPARKX i7's CFS lite -
  `cfs_emulation=firmware` (`cfs=2`: two boxes, an emulator each); and the CFS mini on a SPARKX i7 -
  `cfs_mini=on`, which has no model at all. Tested for each: found by the printer's power-on tool,
  shown on its screen, a load and an unload from the screen; for the CFS box on a Hi also its
  self-check, a change of colour and a two-colour job. A CFS box in this form starts its
  program on its own 5 s after power-on when no tool talks to it, as a real box does (for a
  printer without Creality's tool). Its program finds a spool's tag by turning the spool past
  the reader and reads it with a key made from the tag's number, but our tags are blank, so its
  spools show as without a tag ("?": set the filament on the screen before loading). Not yet:
  the CFS Pro, the tag boards.

- **The K1 Series CFS Upgrade Kit, a fitted part** (`scribbler set ID cfs_kit=on` on a K1, K1C,
  K1 Max or K1 SE, then `cfs=1..4`, `cfs_slots`, `cfs_emulation=model|firmware` as on the Hi). It
  is for SimpleAF with the AFC add-on (Creality's own kit firmware is not emulated). Its parts go
  into the printer's hardware file, so SimpleAF's own printer.cfg does not change the machine (the
  setting `hardware=stock` is no longer needed, and goes in the next release). What it fits: the kit's tool head in the simulated machine
  (the filament sensor on the nozzle chip's PA10; the cutter lever, struck along +Y against the
  frame's pin, whose switch on PA8 closes near the end of its travel; the purge chute and wiper
  strip at the back edge, with a check that reports - in `status` under `printer.kit`, and the
  chip's error log - when the head enters the chute from the side or with the bed too high), and its
  USB cable: a CH340 on the board's USB port that the K1's kernel names
  `/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0`, with the boxes on the RS-485 line behind it
  (the model, or `cfs_emulation=firmware`: the box's own program from a Hi's or K2's package).
  The kit's positions are data (`host/core/src/mods.json`): measured for the K1 and K1 Max,
  assumed to be the K1's for the K1C and K1 SE. Tested on a K1C with SimpleAF and AFC: the cable
  found, AFC finds the box, a load, an unload with the kit's cut, AFC's park, poop and brush in
  the chute without a collision.

- A print with nozzle changes: Creality's "4-Color Benchy_PLA.gcode" from the K3's SD card,
  started from the screen, ran to "Print completed" (42 minutes of the printer's time). The
  printer loaded all four filaments on its own before it began, changed nozzle three times in the
  job, each filament's odometer following the extruder, and put the last hot end back.

The changer's mechanics are partly assumed: the firmware shows what it expects from the clamp and
the sensors, not how they are built. So are the feed unit's geometry (how far a filament has to
travel, where the head's switch and the gears are) and its timing. Not emulated: the camera.

### The SPARKX i7 (F022), firmware 1.1.5.10

    scribbler create "My i7" sparkx-i7
    scribbler start my-i7

The K2's type of mainboard with a T113-S4 (256 MiB in the chip's package) and four features of
its own: the touch chip and the board's small memory chip on each other's I2C buses, an LED
strip of 20 on the chip's LED controller, a CAN bus for its filament units, and a secure
firmware that asks which chip it runs on before it hands the CAN controller to Linux.
Tested in runs through the launcher:

- Boot pictures and Creality's interface, upright at 640 x 480 (the panel is 480 x 640 on its
  side; U-Boot finds it among ten candidates by asking for its identity), in about 65 seconds;
  touch; the Wi-Fi list, joining, DHCP.
- The LED strip is driven without errors (it breathes white while the printer starts); its
  twenty lights are drawn in the printer's window under the machine's picture.
- `can0` comes up at 500 kbit/s; the printer's power-on tool looks for filament units (three
  frames, no answer) and is done in under four seconds; Klipper then polls the bus once
  a second. The bus acknowledges every frame, which a real bus with no unit on it would not.
- With `scribbler set ID feed_unit=on` a CFS nano is on the bus (off by default; four inlets
  that join before the one tool head): the power-on tool and Klipper find it, the screen's
  "CFS nano" tab shows its four slots (to be set manually), and from the screen a filament was
  loaded, changed for another slot's with the cut and the pull-back, and unloaded. A short
  hand-made job with three slots, started by G-code, changed filament twice and finished; the
  firmware ships no multi-colour job, and the screen refuses a file without the slicer's
  colour table. `scribbler control ID nano_a=out` and similar commands play the person at the unit.
- With `set ID cfs=on` instead a CFS lite: found by the tool and by Klipper, the "CFS lite"
  tab with four spools and the humidity, one slot loaded and unloaded from the screen. Its
  feeding is assumed to work like the filament box's, its slots have to be set manually, and
  no change between slots or print was tried with it.
- All three controller chips (two GD32F303, one GD32E230 under the bed, each with the
  firmware Creality ships) pass the printer's update tool; Klipper is ready after about a
  minute and a half.
- The first-start pages (language, transport bracket, obstructions, privacy, Wi-Fi, account)
  and the self-check from the screen, with no filament loaded: nozzle heating, hot-end fan,
  model fan, bed heating, homing, cutter calibration, input shaping - "Self-Check Completed",
  and the home screen. By G-code afterwards: Creality's `G29` (nozzle wipe, 9 x 9 mesh). No
  print yet.

Two things in the simulated machine are new with it: the X end switch sits on the tool head,
and the tool head's chip copies it to the mainboard while X is homed (the chip's own firmware
does that; the simulator only puts the switch in its place); and the filament cutter's position is
found by the mainboard's chip stepping X against it until the X driver reports "stalled".

The screen program has the chip's 2D accelerator copy every picture it shows onto the frame
buffer's other one; that one job is emulated (without it each redraw waited out a tenth of a
second). Not emulated: the camera. The CFS nano and the CFS lite are boards that answer the
bus, not their own firmware; the nano's geometry and the lite's way of feeding are assumed. Assumed too: the chip's identity word (0x6800) and what the first
loader tells the secure firmware about it (worked out from that firmware's own checks), where
the cutter's lever is, and that the X switch gives a high level when pressed.

### The SPARKX i8 (F030) on the i7's board

    scribbler create "My i8" sparkx-i8
    scribbler start my-i8

The i8 comes on two boards. On the SPARKX i7's (board CR3CN250101C13) it runs the i7's firmware
(1.1.5.10), which picks the i8's own configuration and chip firmware by the identity's model
F030; that is what is emulated, on the i7's machine. Its own board (CR3SUF030C10: the T113-i's
RISC-V core as the main controller, SPI-NAND with UBIFS, an Altobeam Wi-Fi chip on USB) is not
emulated; a study with a plan is in the notes.

New with it: the **four-way filament selector** on the tool head - a disc that a DC motor turns
to one of four positions, each signalled to the tool head's chip by three light barriers; the
chip's own firmware drives it, and the simulated disc responds as its firmware expects (only the
next position's pattern counts). `scribbler status` shows the disc's angle and position;
`control ID filament0=out` ... `filament3=in` are its four filament switches.

**Homing X spans two chips**: X is homed on the tool head's switch while the mainboard's chip
steps it, so Klipper has 25 ms to pass each chip's message on, a deadline the emulated board met
only one time in three at full speed. Until 2026-12-01 time ran three times slower
throughout (nine in ten); now each chip's emulator watches that deadline and slows time as
it comes near, holding the factor for two seconds: 8 homings in 10 passed (the two failures
the first of the series). `set ID slow=3` still slows throughout, for a computer that needs
it. Klipper is ready about 2 min 40 s after power-on; the self-check takes about 20 minutes.

Tested: the interface by touch, Wi-Fi, LED strip, CAN, the three chips, Klipper ready; the
selector by G-code from every position to every other; the first-start pages and the self-check
from the screen - nozzle, fans, bed, homing and input shaping ticked; **Cutter calibration
fails, as it must**: this configuration wants the cutter's position between -25 and -35 and its
module tests `-25 <= x <= -35`, which nothing satisfies (the i8's own firmware has -40 .. -34).
The quad-rack's slots on the screen's filament page stay disabled (the 1.1.5.10 screen program
shows them as an unconnected "CFS lite"); loading through the "Spool holder" tab heated and
flushed but did not finish. A print of the shipped `block_PLA_17m.gcode`, started by G-code,
ran to its end ("Print completed", 29 minutes of print time; the selector turned through all
four positions while the start purged the loaded channels). The firmware ships no multi-colour job.
The hot-end fan's pin is inverted (`!nozzle_mcu:PA9`): models.json's `fan_signals` records this,
or the simulated fan would run while the fan is off.

### The Sovol SV08 (image 2.3.3, chip firmware 7.22)

The first printer here that is not Creality's and the first with a 64-bit board: an Allwinner
H616 with four Cortex-A53 (BigTreeTech's CB1 design on Sovol's main board), Debian 11 with
Klipper, Moonraker and Mainsail, and two STM32F103 controller chips on USB. Machine
`-M sovol-sv08` in a third emulator, `qemu-system-aarch64` (`qemu/hw/arm/h616.c`).

**You supply the image.** Sovol publishes the eMMC image
(`H616_2.3.3_debian_sovol-2.3.3.img`, 5.2 GB) in a Google Drive folder linked from
wiki.sovol3d.com/en/SV08, which a program cannot download from. Download it and put it into the
work directory's `firmware` folder; `scribbler create "My SV08" sovol-sv08` copies it for the
printer and gives the copy the size of the 8 GB eMMC module. The image is Sovol's and is not
part of this project.

**And the chips' firmware.** It is not in the image: Sovol publishes one file for both
controller chips (`Sv08_klipper_7.22.bin`) in the Drive folder "Burning Firmware" linked from
wiki.sovol3d.com/en/How-to-burn-firmware-to-the-motherboard-adapter-board. Put it next to the
image (the same folder, the one above, or a folder next to the image's); the printer's first
start copies it. Sovol's files are never run on this computer, only inside the emulators.

What was tested (2026-11-30), started from the launcher:

- The machine starts from the image alone: it does the boot ROM's and the SPL's part (there is
  no memory controller for the SPL to train), then the image's own TF-A and U-Boot run,
  U-Boot reads `boot.scr`, the device tree and its two overlays, and Linux comes up with four
  processors and Sovol's unchanged device tree. The file system grows into the module at the
  first start. About a minute to the login prompt.
- Wi-Fi (the RTL8189FS model of the K3) is joined the way Sovol documents: a USB stick with
  `wifi.cfg`. The launcher makes the stick for the emulator's network and plugs it in once the
  printer is up - a stick plugged in from power-on is read before the Wi-Fi is ready.
- Mainsail (port 80) and Moonraker (7125) answer on the forwarded ports (`scribbler status`:
  `net_port`, and three above it for Moonraker); `scribbler gcode` goes through Moonraker.
- Speed: on an emulated core Klipper's own batch mode plans Sovol's sample Benchy about eight
  times faster than it prints. The board's emulator runs free on four host threads, as the
  T113's does; only controller chips count instructions.
- **The two controller chips** are STM32F103 running Sovol's build of Klipper, each in an
  emulator (`qemu/hw/arm/stm32_usbfs.c`: the GD32F303 model with ST's USB device
  controller). Each chip's USB port is a device in a port of the board's USB host
  (`usb_chip_link.c`), the cable between the two emulators a socket: Sovol's kernel finds two
  `1d50:614e` devices with the chips' numbers as serial numbers, the tool head's first, and
  Sovol's start script writes them into printer.cfg as on a real printer. Klipper's clock
  estimates of the chips stay within 400 ppm over a session, round trips 1 to 2 ms.
- **The machine**: Klipper ready; `G28` (X and Y sensorless on the drivers' DIAG pins, Z on
  the inductive probe); `QUAD_GANTRY_LEVEL` on a gantry that starts askew (0.74 mm between
  the probe points, 0.03 mm after one round); Sovol's `Z_OFFSET_CALIBRATION` on the nozzle's
  pressure switch; a 9 x 9 bed mesh; bed and hot end to temperature with the fan's speed read.
  While Z comes down on the probe, Klipper must pass each chip's message on to the other within
  25 ms, and on the emulated board it is occasionally late: time slows as that deadline
  approaches (until 2026-12-01 a fixed threefold `probe_slow`, which a printer can still be given).
- **The knob LCD** is drawn by the main chip (a UC1701 on a bit-banged bus) and shown in the
  window's Screen tab at a whole-number scale, with the knob under it: a step left, the round
  knob, a step right. The mouse wheel over the knob (or the LCD) turns it, dragging its rim
  turns it, a click in its middle presses it (held as long as the button is); with the mouse
  over the LCD or the knob the arrow keys turn it (Down / Right: down a list) and Enter
  presses it. A lamp shows the beeper. Tested through the window: Sovol's menu, the cursor both
  ways, the Prepare submenu in and out, "Preheat PLA" heating and "Cooldown". The machine's
  picture has the bed standing still and the gantry at its height on its four corners, its
  tilt drawn forty times over until it is levelled. Mainsail's address is a link in the
  window's status bar.
- **A print to its end**: Sovol's sample `3DBenchy_Fast_12m.gcode`, uploaded and started
  through Moonraker, printed to "complete" twice in a row (heating, gantry levelling, adaptive
  mesh, purge, then 692 s of printing and 3.57 m of filament each time) on a computer with
  nothing else heavy running (load 3-7 on 20 threads). Klipper's clock estimates of the two
  chips stayed within 1000 ppm, round trips at most 3 ms.
- **Not yet**: on a busy computer the gantry levelling at the print's start can fail with
  "Communication timeout during homing probe"; once, with the computer's disk busy, the board
  stood still for about a minute two thirds into a print and Klipper stopped (cause unknown). The main chip's emulator still falls behind by up to 36 ms now and then while
  printing. No Ethernet or sound.
- **The accelerometer**: the ADXL345 on the tool head, on its STM32F103's SPI2 (select PB12),
  with the chips emulated or simulated. Sovol's own menu items (Advanced, "Auto-Calibrate" and
  "Belt test") run `SHAPER_CALIBRATE` from the knob: mzv 52.6 Hz in X and mzv 43.8 Hz in Y
  either way, the Belt test's "x 52.6, y 43.8" on the LCD after its restart (2026-12-11,
  docs/accelerometers.md).
- **The optional 5-inch HDMI touch screen** (`screen=touch` or `screen=both`): Sovol's image
  runs KlipperScreen on it, under X on the kernel's framebuffer. **A framebuffer stands in for
  the HDMI display engine**: the H616's display engine, TCON and HDMI controller are not
  emulated, so the machine gives the kernel a `simple-framebuffer` instead (a driver the image
  has) by adding it to the device tree in memory as the kernel starts - nothing in Sovol's
  files changes. 800 x 480, shown turned the way the panel is mounted (the image draws upside
  down for it). The touch is a USB multi-touch panel on the board's USB; the mouse is the
  finger, a drag scrolls. With `screen=both` the touch screen sits above the knob LCD and its
  knob, as wide as the window. Tested: KlipperScreen drawn and connected to Klipper; taps
  through its panels; Home All from it homing the machine; a list scrolled by a drag; with
  both screens, Preheat PLA from the knob shown on the touch screen and Preheat ABS and
  Cooldown from the touch screen shown on the LCD.

Its own settings: `screen=knob` (the default: the standard printer, without the optional
HDMI touch screen; Sovol's system restarts KlipperScreen and an X server every second
forever when there is no screen, so its start link is taken out of this printer's copy of the
image), `screen=stock` (the copy untouched), `screen=touch` (the HDMI touch screen alone,
KlipperScreen's start link as published) and `screen=both` (the knob LCD and the touch
screen). The setting changes the printer's copy of the image, so it is set while the printer
is off, and after a run only once its system was shut down (Mainsail's power menu:
Shutdown, then switch it off): a printer switched off while running keeps changes in its
file system's journal, which only its own next start applies.
For development, `create ... shell=on` adds a unit of our own with a root shell on the
board's spare serial port (the printer's "shell" socket); nobody logs in.

Things the image does on its own, seen here and left unchanged: `/etc/rc.local` runs
`make flash` in Klipper's source at every start, which fails to compile (a link in its build
directory points into the computer the image was made on) and takes the scripts rc.local
started down with it; `hostapd` restarts every two seconds for want of a configuration.

### The Snapmaker U1 (update 2.1.2.159)

    scribbler create "My U1" snapmaker-u1          # Snapmaker's update file, fetched from Snapmaker and checked
    scribbler start my-u1

Snapmaker's tool changer: four tool heads in docks at the back, a Rockchip RK3562 board running
Snapmaker's Linux with Klipper, Moonraker and Fluidd, a main controller chip (an Artery AT32F403A)
and a chip in each tool head (AT32F415). Machine `snapmaker-u1` in `qemu-system-aarch64`
(`qemu/hw/arm/rk3562.c`), the chips in `qemu/hw/arm/at32.c`. The printer is created from Snapmaker's
own update file (or one you put into the firmware folder): the eMMC as on a new board,
started with the update's own kernel and device tree (the board's loader and U-Boot are not run
yet).

![A U1 in the launcher: Snapmaker's home screen on the printer's own touchscreen, and "Tool heads and build plate" beside it](docs/u1-screen.png)

- **Screen** (3.5 inches, 480 x 320): shows Snapmaker's interface; the mouse acts as a
  finger. Wi-Fi (the board's AMPAK AP6212) joins the emulator's network "scribbler" automatically;
  Fluidd and Moonraker are at the ports `status` lists.
- **Five chips** run Snapmaker's firmware from the update: the main chip on the board's
  UART6 and USB (Klipper's USB-to-CAN bridge, which Snapmaker's start script looks for), each
  tool head's chip on its own USB port behind the board's hub. Klipper is ready about a minute
  after the start, nothing re-flashed. With all five chips emulated a U1 is six emulators: about
  two and a half cores of this computer at rest; simulated (proven 2026-12-05) far less.
- **The tool changer is simulated**: the carriage picks up a head from its dock and returns it
  using the firmware's own moves, and the docks' and heads' sensors follow, so the firmware's checks
  pass or fail as the moves do. The nozzles' coils respond to a nozzle touching the plate, the bare
  bed or the bed's calibration hole. `control ID` mounts a head by hand (`tool=0`), takes one
  away (`head2=out`), jams a dock (`dock2=jam`), takes the build plate off (`plate=off`), moves
  a nozzle (`head2_offset=x/y/z`) or cuts the mains (`mains=off`: the firmware's power-loss
  watch saves and stops). The window's "At the printer" has the same as "Tool heads and build
  plate", and says what the firmware is waiting for a hand to do.
- **Tested** (from 2026-12-03, update 2.1.2.159): the screen's first-start pages by touch and the
  whole "Device Calibration" (nozzle cleaning, the offsets of all four heads with the plate
  taken off when asked, 169-point levelling, vibration compensation) to the home screen - the
  recipe u1-stock does the same; tool changes T0 to T3, a jammed dock reported as "pickup
  failed", a 13 x 13 mesh flat and on a tilted bed; a one-colour and a two-colour test print
  through Snapmaker's own start G-code to "complete"; Snapmaker's own updater from a USB stick
  (see "USB sticks"); the community's Extended Firmware and AFC's build of it (below). With all
  five chips simulated: the start script's version check, G28, tool changes through all four
  heads, SHAPER_CALIBRATE on the first head's accelerometer and a two-tool print.
- **The guesses**: the coils' response, the hole's size, the dock tolerances and the nozzles'
  offsets are assumptions, not measurements of a real U1; so is the mains signal (100 pulses a
  second, read as 230 V).
- **Not simulated**: the feeders' motors, their speed signals and the sensors in their ports
  (so loading filament from the screen), the purifier, the camera, the spool tag readers.
  Filament is always in the heads (`control ID filament2=out` takes it out).

`create ... skip_setup=on` (a tweak, off unless chosen) starts a new U1 at its home screen with
the first-start pages and calibration done. A U1 created with adb (the default) has Snapmaker's
debug mode on - an IP address and a status line on its screen, and changes to its system kept -
which the firmware needs for our adb to stay installed; one created with `adb=off` is exactly as
the update leaves it.

### The FlashForge Creator 5 and Creator 5 Pro (Ingenic X2600)

    scribbler create "C5 Pro" flashforge-creator5-pro-ocfs   # from OpenCreator from Scratch: its package, fetched, or a FILE given
    scribbler golden make creator5-pro-ocfs                  # that printer's whole first start, as a golden printer
    scribbler create "C5 Pro" flashforge-creator5-pro IMAGE chips=DIR   # from a printer's eMMC image and its chips' firmware

FlashForge's tool changer: four tool heads on a rack at the back, an Ingenic X2600 board
(`qemu/hw/mips/x2600.c`: two XBurst2 cores like the X2000E's, 512 MiB like a real Creator 5's), a
GigaDevice GD32H737 on the mainboard that drives the motors itself (`gd32h737.c`), and three
Nations chips (`n32g4xx.c`): two N32G455 (the eBoard and the heaterBoard) and an N32G430 (the
levelBoard). The Creator 5 Pro adds a chamber heater, filtration, and door and lid switches.

There are two ways to create one, matching the two kinds of system for it:

- **OpenCreator from Scratch (OCFS)** (`flashforge-creator5-ocfs`, `...-pro-ocfs`): a whole system
  built from public source and installed from one package, with no FlashForge file. Each model has
  its own package, which tells the printer its model, so nothing is asked on the touchscreen:
  OCFS-creator5-<version>.ingenic for the Creator 5, OCFS-creator5pro-<version>.ingenic for the
  Pro (not a `-keep-spl` one, which has no partition table). If you don't give one, `create`
  downloads OCFS 0.1.1's package for the model from the project's releases, checked by size and
  SHA-256; you can also give a package you built with OCFS's `./build.sh`. The other model's package is refused; the
  older single package (0.1.0) is taken with a warning, and its first start asks for the model on
  the touchscreen. The printer starts as a board that was never programmed: an eMMC with the
  package on it and four chips with nothing in them. Its first start flashes the chips through
  their boot loaders, downloads OpenCreator's files and Kalico from GitHub at the commits the
  package pins, restarts on its own and installs them, then downloads Moonraker, Fluidd, Mainsail
  and Entware - so it needs the internet, over a USB Ethernet adapter in the printer's USB port
  (an accessory; a never-programmed printer has no stored Wi-Fi). The recipes creator5-ocfs and
  creator5-pro-ocfs take it through that start.
- **A printer's own eMMC** (`flashforge-creator5`, `...-pro`): FlashForge publishes no image or
  update to download, so this is created from an eMMC image (`tools/c5-disk.py` makes one from a
  folder of `dd` dumps) and the four chips' firmware from a folder (`chips=DIR`: OpenCreator's
  Kalico builds, or FlashForge's own `.hex` files). Tested with OpenCreator's system on it.

What is emulated with it: the screen (480 x 800, Goodix touch), the printer's own Wi-Fi (an
RTL8821CU on USB, joining "scribbler-open" automatically and "scribbler" from the screen), the
board's USB hub with the built-in camera behind it (its picture is the simulated printer, as
"A webcam" below; OpenCreator streams it on port 8080), the buzzer (beeps as tones, melodies as
samples), the doors and lid (`control ID door=open`, `lid=open`), the eBoard's LIS2DW12
accelerometer, the tool docks with each head's switches and the lock on the carriage, the eddy
probes, heaters, fans and the TMC2209 drivers on a chip's serial line. The chips' loaders - the
GD32H737's ROM loader, FlashForge's boot stage on the Nations chips - are scribbler's own models
(docs/fidelity.md, "The chips' boot loaders"); what they receive is kept as the chips' programs
(see "The programs flashed into the chips"). The first loader (SPL) is played by scribbler unless
`set ID spl=run`, which runs the one on the eMMC. Where this support came from, and how it was
checked against the open firmware it could have drawn on: docs/creator5-provenance.md.

Tested: on OpenCreator (Kalico, 2026-12-04) homing, four-tool changes, FlashForge's tool-offset
calibration, the eddy probes and a bed mesh, the heaters, a two-tool print, Wi-Fi, the camera,
the buzzer, the doors and the accelerometer; from OCFS development packages (2026-12-05) both
models' whole first start by their recipes, then G28 and a two-tool print to complete, with the
chips simulated. Not tested: FlashForge's own stock firmware on it; a published OCFS package
taken through its whole first start here; anything on a physical printer. Two settings change
files on such a printer's disk and are off unless chosen: `keep_machine` (the start-up script's
model line, for an image made into the other model) and `camera_conf` (for an image without
FlashForge's camera streamer).

### The Ender-3 V3 SE with SimpleAF (Nebula Smart Kit)

    scribbler create "My V3 SE" ender3-v3-se chips=e3v3se.bin
    scribbler golden make e3v3se-simpleaf          # the pad's first start, SimpleAF installed, a mesh and a print

Creality's Nebula Smart Kit on an Ender-3 V3 SE with the C13 mainboard (the KE's board), run
with pellcorp's SimpleAF: SimpleAF's base firmware for the retail pad
(`NEBULA_ota_img_V8.1.1.0.29.img`, from pellcorp's downloads) on the Nebula Pad, mounted
landscape, and pellcorp's Kalico (`e3v3se.bin`) in the mainboard's GD32F303. Neither firmware
carries the mainboard's program, so you supply both files: in the firmware folder (or its
`simpleaf/`), or `chips=` at `create`. The board's own 28 KiB boot loader is not emulated (no
copy of it is available): the chip starts the program as that loader does when its SD card holds
no update, and runs at the 72 MHz the program sets. Creality's own firmware for this printer is
not offered, and the C14 mainboard is not emulated. Tested (2026-12-06, emulated chip): the pad's
touch calibration and Wi-Fi joined with its password on its screen, SimpleAF cloned and
installed by the printer, Kalico ready, G28, a 12 x 12 mesh on the CR-Touch, a short print to
complete; and an AFC external buffer on a box feeding its head (see `attach ID buffer`).

A new printer runs its mainboard chip simulated (2026-12-08: the same recipe to a complete
print; `scribbler hw ID run all emulated` puts the chip's own program back). SimpleAF's load cell
Z offset (`installer.sh --loadcells-zoffset`) works on either: calibrate it with
[a weight on the bed](#a-weight-on-the-bed-calibrating-load-cells).

### The CFS filament box

    scribbler set my-hi cfs=on                    # a box with four PLA colours; cfs=2: two boxes
    scribbler control my-hi cfs1a=out             # at the box: a spool out, in, empty, jammed
    scribbler control my-hi cfs1a=clog            # its filament blocked past the head's filament sensor; =ok frees it

Creality's four-spool box can be fitted to a Hi, a K2 or a K2 Pro. It is a model of the box on
the printer's RS-485 line - its replies, its slots and tags, and the filament's path to the
tool head, which the printer's extruder and cutter take part in - not the box's own processor
running the box's firmware. Tested on a Hi and a K2 with one box: the printer finds it at
power-on, the screen shows its four colours, loading, changing and unloading from the screen
work, the K2 shows Creality's errors for a slot that runs out and for a jam, and a two-colour
job on the Hi changed slot in mid-print and finished. Not tried: several boxes, running out
during a print. The CFS-C kit of the K1 family is described with the K1C on that line below; the SPARKX i7's CFS mini runs only as its own firmware (`cfs_mini=on`), with no model; the K3's CFS
nano is described with the K3.

A filament blocked beyond the box, as when you hold a finger where it leaves the printer's
filament sensor, or a blocked hot end: `scribbler control ID cfs1a=clog` (the printer window's
hand controls: **Blocked**), and `cfs1a=ok` frees it. The filament still reaches the sensor, which
trips; it stops 10 mm further on, before the extruder's gears. What the box pushes after that
fills its buffer until the buffer reads full and the box's motor stalls, and the extruder's gears
turn without taking it. A filament already in the gears stops where it is, and the gears slip.
Pulling it back still works. When it is freed, what the buffer holds pushes the filament on to
the gears, which take it when they turn (our choice: how a real box's buffer gives back its
travel is not known). The same word works on an attached box (`attach ID cfs`), whether it runs
as our model or its own firmware.

## The first Ingenic board, as found (2026-11-28; history - the table above is current)

Tested with one image: Ender-3 V3 KE firmware 1.1.0.12 on the `nebula` machine.

- Creality's factory first-stage loader runs unchanged: clocks, memory set-up, eMMC, start of core 1.
- Creality's boot-logo program (`rtos`) runs on core 1 and its picture appears in the window.
- The firmware's boot animation plays: its 230 JPEG pictures are decoded by the emulated video
  unit ("helix"), as on the board.
- Creality's Linux 4.4.94 starts on both cores, mounts the root file system from the eMMC, formats
  and mounts the data partitions on first start, and loads its closed driver modules.
- Wi-Fi: its driver (Broadcom dhd) finds the emulated chip, loads its firmware into it and brings
  `wlan0` up. The network page lists the open network, "scribbler-open"; joining it (confirm the
  empty password) gives the pad an address from the emulator's network and real traffic passes
  both ways (see "Network").
- The firmware's start-up scripts run to the end and Creality's interface appears in the window
  (the first-start language page, about 95 seconds after power-on on a busy computer).
- Touch on the Nebula Pad (NS2009 on I2C4): the mouse is the finger, and the interface responds.
- With the emulated KE mainboard attached (`run-machine.sh`), the firmware's Klipper finds its
  microcontroller, reports "Printer is ready", and the first-start self-check runs: it homes
  X, Y and Z, heats nozzle and bed, wipes the nozzle, measures the Z offset with the pressure
  sensor and goes on to bed levelling.

The K1C on **Creality's CFS-C firmware line** (model `k1c-cfsc`, from
`CR4CU220812S12_ota_X2000E_V1.1.0.27.*.img`, the update for K1, K1C, K1 Max and K1 SE fitted
with the CFS-C kit): Linux 5.10 with its root file system inside the kernel, Creality's newer
interface `vectorp`. The update has no boot loader; its parts go into the K1's own partition
layout, and the K1 1.3.x package's boot loader starts them. For it the X2000E machine has the
efuse's "done" bits, the rotator unit (every frame is turned through it into the 480 x 800
panel) and the display controller's writeback. A root shell is on the serial console (the
firmware's own `getty -n -l /bin/sh`). Tested: the interface, the first-start pages by touch,
Klipper ready with the kit's chip firmware, the whole self-check ("Self-Check Completed"; the
bed's four pressure sensors are read as HX711s, as this line's bed chip firmware reads them) and a
test print. The CFS-C kit (`set cfs=on`): the SoC's USB controller (QEMU's DWC2) with a
candleLight USB-to-CAN adapter on it, the kit's CAN bus, its box and its cutter-and-buffer module,
all inside the emulator; tested: both found and addressed by Klipper, four spools on the home page,
load, unload with the module's cut, a two-colour test print. Creality's update check of the kit
fails ("CFS-C upgrade failed" at start; the devices' loaders are not there) (HANDOFF).

The `k1` machine (K1 firmware 1.3.3.5, an image made with `nocry restore --model "CR-K1"
--board CR4CU220812S12`): loader, boot-logo program, kernel and Creality's interface start;
the first-start language page appears and answers taps (Goodix GT9xx touch on I2C4). It then
shows "key:110" as long as its microcontrollers are missing. `./run-machine.sh <image>
<the image's printer.cfg> <its firmware folder>` adds them: Creality's firmware for the
mainboard's, the tool head's and the bed's chip, each in its own emulator, on one
simulated printer. Klipper reports "Printer is ready"; the self-check heats nozzle and bed
and passes both fan tests; X and Y home against the frame (CoreXY, the drivers' stall
signal), Z homes on the four load cells under the bed, and input shaping runs to its end
against a simulated accelerometer (it finds the simulated tool head's resonance). On a slower
computer, where Klipper on the emulated pad cannot keep up with that test, time passes slower
for the whole printer while the pad's processors are busy (automatically; seen 2026-12-01: 1.3 to
12 times during the sweep, which ended in its recommendation at full speed and failed without
it; `BUSY_SLOW=2`, or the printer's `busy_slow`, adds a floor). Bed
levelling probes its 5 x 5 points and saves the mesh, and Creality's own sample Benchy from
the K1's image prints to its end at full speed (27 minutes with heating and calibration;
`VIEW=1` shows it in the K1's box, the bed going down). Not yet: Wi-Fi (the K1's chip is
not the Nebula Pad's).

Any printer: `run-machine.sh` starts a printer from its own Klipper configuration.
`tools/printer-desc.py` reads from it the chips, pins, motors, drivers, probes and fans,
`-M printer-boards,desc=<file>` simulates that, one emulator for each chip on the SoC's
UART the configuration names. Each `[mcu NAME]` runs the firmware folder's file named for it
(`mcu0_`, `noz0_`, `bed0_` for Creality's three, otherwise `NAME*.bin`); one with no such file
is left out as if unplugged, and `create` and each start report it (Klipper then
reports "mcu 'NAME': Unable to connect"). KE and K1 run this way and nothing about them is
hard-coded in the simulator. The CR-10 SE (two chips; image from `nocry fetch F003`) passes its whole
first-start self-check: heating, homing X and Y without end switches and Z with its CR-Touch
on the other chip, the Z offset from the pressure sensor behind its nozzle, a 7 x 7 bed
mesh, input shaping. While its CR-Touch probes, Klipper has 25 ms to pass each chip's
"still homing" on to the other; time slows as that deadline approaches (automatically;
`PROBE_SLOW=3` adds a floor).

On a busy host the emulators of one printer's chips drift apart, and Klipper ends a print
with an internal error; so each reports how far behind it is, and time is slowed for the whole
printer by what the one furthest behind needs (`LAG_SLOW`, also the limit of the board's and
the deadlines' slowing: 20). A K1 print that died within
half a minute of the host being loaded now prints on, a little slower. The K1C, K1 Max and K1
SE, described the same way, run too (see the table).

What is still open (2026-12-06; HANDOFF has the details):

1. The T113 printers not started - the K2 Plus, the mBox - and the pins of the SPARKX i8's own
   board's RISC-V core; the i7's CFS mini as a model, and a sliced multi-colour print on the i7.
2. FlashForge's own firmware on the Creator 5. Creality's X2600 printers stay blocked by their
   encryption.
3. The printers' own cameras: the video unit's H.264 encoder and decoder (camera, time-lapse).
4. nocry-rtos and the rescue kernel (not run yet); nocryboot's ways around a damaged slot.
5. USB boot mode on the X2600, for `nocry` and Ingenic's own tools.
6. Resonance profiles measured on real printers, in place of the guessed ones.
7. Creality Print itself against an emulated printer.

The serial console can be shared: `tools/serial-hub.py` (a read-only watch socket, an input socket, a transcript).

## How it is built

| File | What it models |
| --- | --- |
| `qemu/hw/mips/x2000.c` | the X2000E boards (the Nebula Pad, the K1 mainboard); the boot ROM's job (load the loader from the eMMC, or wait in USB boot mode) |
| `qemu/hw/mips/x2600.c` | the FlashForge Creator 5's X2600 board: what differs from the X2000E, the efuse and memory PHY, the SPL's work played (or the eMMC's SPL run, `spl=run`), PWM for the buzzer, the pins to the chips' BOOT0 and reset |
| `qemu/hw/mips/x2000_eth.c`, `x2000_cfsc.c`, `cfsc_kit.c`, `x2000_ch341.c` | the K1 Max's Ethernet PHY; the K1 family's CFS-C kit (its USB-to-CAN adapter, box and cutter module) and the K1 CFS Upgrade Kit's CH340 cable |
| `qemu/hw/mips/x2000_soc.c` | CPM (clocks, power domains, reset), watchdog and the TCU counter, RTC, interrupt controller, core control unit (second core, mailboxes), system timer and per-core timers, GPIO, memory controller |
| `qemu/hw/mips/x2000_msc.c` | eMMC/SD host: QEMU's SDHCI plus what Ingenic's code relies on |
| `qemu/hw/mips/x2000_dpu.c` | display controller: layers, pixel formats, "frame done" events, the window |
| `qemu/hw/mips/x2000_touch.c` | the touch chips: the Nebula Pad's NS2009 and the K1's Goodix GT9xx, both on I2C4; the mouse is the finger |
| `qemu/hw/mips/x2000_vpu.c` | the video unit's JPEG decoder (baseline, 4:2:0), which the boot animation is played with |
| `qemu/hw/misc/scribbler_bcm43430.c` | the Wi-Fi chip of the X2000 boards and of the Snapmaker U1 (BCM43430 / BCM43438 on SDIO, modules AP6212 and AP6212A) at the level its drivers talk to it: the networks "scribbler-open" (open) and "scribbler" (WPA2), bridged to the emulator's network backend |
| `qemu/hw/mips/x2000_eeprom.c` | the printer's configuration memory (BL24C16F on I2C2), kept in the printer's `eeprom.bin` |
| `qemu/hw/arm/t113.c` | the Allwinner T113 board (Hi, K2): what the first loader does, clock controller, pins, timer, real-time clock, IOMMU, display engine and panel timing with the window, the MIPI-DSI host and a panel that reports its identity, Goodix touch, eMMC and SDIO hosts, the DMA controller, the thermal sensor, the backlight's PWM and switch (the window dims with it), USB, the video engine's JPEG decoder, the mainboard's memory chip (BL24C16F), kept in the printer's `eeprom.bin` |
| `qemu/hw/arm/stm32_usbfs.c` | the STM32F103 as the SV08's two controller chips: the GD32F303 model as a whole chip, with ST's USB full-speed device controller (double-buffered bulk endpoints as Klipper uses them), SPI2, the firmware from the start of flash |
| `qemu/hw/arm/usb_chip_link.c`, `usb_chip_link.h` | a chip's USB port as a device on the board's USB host, the two emulators joined by a socket: what crosses it, and the board's end |
| `qemu/hw/arm/h616.c` | the Sovol SV08's Linux board (Allwinner H616, 64-bit): what boot ROM and SPL do, the power chip, identity and temperature, USB hosts, the SD hosts and the Wi-Fi chip from the T113; plain read-back registers for the rest |
| `qemu/hw/arm/rk3562.c` | the Snapmaker U1's Linux board (Rockchip RK3562, 64-bit), started with the update's kernel and device tree: clocks and power domains as read-back registers, GPIO, I2C with the RK809, SARADC (the hardware version), the eMMC host, the DesignWare SDIO host with the Wi-Fi module, timer 0, USB hosts with the tool heads' hub, the display (VOP2, its IOMMU, the MCU panel) and the touch chip |
| `qemu/hw/arm/at32.c` | the U1's controller chips: Artery AT32F403A (main) and AT32F415 (each tool head), with their USB device (the ROM's DFU loader is played in `usb_chip_link.c`) |
| `qemu/hw/arm/n32g4xx.c` | the Creator 5's Nations N32G455 and N32G430 chips |
| `qemu/hw/arm/rp2040.c`, `rp2040_usb.c` | the RP2040 of the BTT Eddy probe, on USB |
| `qemu/hw/arm/klipper_sim*.c.inc` | the simulated chips: an engine that speaks Klipper's chip protocol by the firmware file's own dictionary, with each firmware family's commands (Creality's, Kalico's, Snapmaker's, the Creator 5's, the K3's) in files of their own (docs/fidelity.md) |
| `qemu/hw/arm/chip_loaders.c.inc` | the chips' boot loaders as models: the GD32H737's ROM loader, FlashForge's boot stage |
| `qemu/hw/arm/creality_cfs.c` | Creality's CFS filament box as the printer's bus sees it, with the filament's way to the tool head; also the SPARKX i7's CFS lite |
| `qemu/hw/arm/creality_nano.c` | the filament feed unit (CFS nano) as the printer's bus sees it: four filaments, each to its own hot end (K3) or joining before one tool head (SPARKX i7) |
| `qemu/hw/arm/unit_frame.c`, `unit_frame.h` | a filament unit as its own chip (a GD32F303 with the unit's real program): flash, loader and program, the program's console, the link to the printer (RS-485 or CAN), status and controls; `firmware/unit-boot/` is the boot loader in front of the program, one source built for each kind of unit |
| `qemu/hw/arm/nano_board.c`, `lite_board.c`, `mini_board.c` | the boards on those chips' pins: the CFS nano (K3 on RS-485, SPARKX i7 on CAN), the CFS lite, the CFS mini |
| `qemu/hw/arm/unit_bus.c`, `bxcan.c` | small parts on a unit's pins (I2C with an EEPROM and a humidity sensor, SPI, WS2812 lights, DC motors with current sense); the bxCAN-style CAN controller of the units' chips |
| `qemu/hw/arm/t113_rs485.c` | the boards on a printer's RS-485 line (and the same frames cut up for the i7's CAN bus): closed-loop motor drives, belt-tension modules, the RFID board - their boot loaders and their own protocol, from a description of which the printer has |
| `qemu/hw/arm/t113_dma.c`, `t113_spi.c` | the T113's DMA controller, and its SPI controller with a SPI-NAND flash chip (the K3's storage) |
| `qemu/hw/arm/t113_ledc.c`, `t113_can.c` | the T113's LED strip controller and its CAN controller (the SPARKX i7's light strip, and the bus its filament units hang on) |
| `qemu/hw/arm/t113_g2d.c` | the T113's 2D accelerator, as far as the i7's screen program uses it: copying one picture onto another |
| `qemu/hw/arm/t113_wifi.c` | the Hi's Wi-Fi chip (AIC8800DC on SDIO) at the level its driver talks to it |
| `qemu/hw/arm/t113_rtl8189fs.c` | the K3's Wi-Fi chip (RTL8189FS on SDIO): registers, firmware download, and the air its driver expects |
| `qemu/hw/arm/gd32h737.c` | the GD32H737 (Cortex-M7) of the K3's and the Creator 5's mainboards, on top of the GD32F303 model |
| `qemu/hw/misc/scribbler_wifi_ap.c` | the access points the Wi-Fi models offer: an open network and a WPA2 one, with the four-way handshake |
| `qemu/hw/misc/scribbler_rtl8821cu.c` | the Creator 5's Wi-Fi module (RTL8821CU on USB) |
| `qemu/hw/misc/scribbler_uvc.c`, `scribbler_usb2_hub.c`, `scribbler_composite.c` | the USB webcam that shows the simulated printer; a USB 2.0 hub; the experimental camera-and-card-reader device |
| `qemu/hw/misc/scribbler_board_bound.h`, `scribbler_cpu_time.h`, `scribbler_darwin.h` | parts of the time control: a board short of this computer, its processor time on each system, macOS's waits |
| `qemu/hw/misc/scribbler_jpeg.c` | a baseline JPEG decoder for the T113's video engine |
| `qemu/hw/arm/gd32f303.c` | the printers' microcontrollers: GD32F303 (KE, K1 and Hi mainboards and tool heads) and GD32E230 (K1 bed) - clocks, GPIO, ADC, USART, timers; Creality's boot loader protocol where the printer asks for it |
| `qemu/hw/arm/printer_boards.c` | the simulated printer on the chips' pins, from a description made from the printer's hardware file: axes, end and limit switches, stepper drivers' serial lines, heaters, thermistors and a chamber, fans with their speed signals, CR-Touch and attached probes, strain gauges and load cells (HX711, CS1237), accelerometers (ADXL345, LIS2DW, LSM6DSO) and the resonances they measure, the filament cutter's lever, the tool changers' docks, the bed's shape |
| `qemu/hw/arm/usb_adapter.c` | a USB serial adapter a user plugs into any printer's USB socket (CH340, CDC ACM, FT232R or CP2102) with an RS-485 line of filament units behind it, and a tap of the line |
| `patches/qemu-11.1.3.patch` | the changes to QEMU's own files: see "Changes to QEMU itself" |

### The XBurst2 CPU

The `XBurst2` CPU is QEMU's MIPS32 release 5 core with a 64-bit FPU and MSA, plus what this
chip does differently, each found by running Creality's code:

- MSA instructions work whatever `Status.FR` says (the boot-logo program uses them with FR = 0);
- `wait` ends on a pending interrupt even with interrupts disabled (its idle loop relies on it);
- an interrupt is not taken between `ei` and the instruction after it (its interrupt exit is `ei; eret`);
- the second-level cache is described in `Config2` in Ingenic's layout (the program and the
  kernel both read it).
- `tlbinv`/`tlbinvf` exist (Creality's kernel empties the TLB with them without asking).

Its identification registers and cache sizes are as read from a Nebula Pad (`docs/board-cpu.txt`).
The chip's TLB has 288 entries (32 and a 256-entry FTLB); the model has 288 plain ones, or
4096 with the less faithful tweak `mips_big_tlb` (off unless chosen; `Config1` and `Config4`
then say 4096, `SCRIBBLER_MIPS_JTLB=N` in the emulator's environment).

What it changes, measured (2026-12-07; fast heating on, no bed mesh, chips simulated, the
host otherwise quiet; means of three runs on a K1C with firmware 1.3.3.5; a difference
counts only where it is larger than the spread between runs of the same setting):

| | 288 entries (off) | 4096 entries (`mips_big_tlb` on) |
| --- | --- | --- |
| loads spread over 32 MiB, one page each (`tools/speedcheck/cbench.c` spread) | 1.68 M/cpu-s | 14.5 M/cpu-s: 8.6 times |
| start to Klipper ready | 39.0 s | 39.6 s: no measurable difference |
| `G28` and `SHAPER_CALIBRATE` | 526 s | 520 s: no measurable difference |
| a two-layer 20 mm square (`scribbler run-test`), and its time factor | 270 s, 1.25 | 274 s, 1.19: no measurable difference |
| Creator 5 (OCFS) first start, the network steps (off: two runs; on: one run) | 1411 s, 1437 s | 1417 s: no measurable difference |

The printers' own work - Klipper, Moonraker, the screen, the first start's installers -
is not held back by TLB refills; programs that walk large data are.

This CPU is translated position-independently (QEMU's `CF_PCREL`, added to the MIPS target
by the patch): a translated block serves its code at every virtual address the page is mapped
at. The firmware starts programs all the time, each with its libraries at new random
addresses, and without this QEMU's translation cache (1 GB) filled and was thrown away every
two minutes. `-global mips-cpu.pcrel=off` gives the old behaviour.

Register layouts come from Ingenic's GPL kernel and U-Boot sources and from the traces made for
nocry (`tools/rtos-analysis`, `tools/nocryboot-analysis` there). Where the hardware's behaviour
was inferred from what the software waits for, the source file notes it.

## Changes to QEMU itself

The machine models are new files; `patches/qemu-11.1.3.patch` is what had to change in
QEMU 11.1.3's own code for them, 94 files. Each change was made because Creality's firmware
ran into it, and is commented where it stands. They are this project's own; nothing here
has been offered to QEMU.

**Faults met in QEMU's code**

- *ARM, `SEV`/`WFE`* (`target/arm/tcg/op_helper.c`): a processor going to sleep in `WFE`
  could miss the `SEV` that was to wake it, because the wake-up was sent without the lock
  the sleeper waits under. Linux executes `SEV` in every `spin_unlock`: the Hi's two cores
  hung for ever, one holding a spinlock asleep with interrupts off. The event is now set
  for all processors and only one that sleeps in `WFE` is woken, under that lock.
- *MIPS, the Cause register* (`target/mips/system/cp0.c`): a guest's write to Cause was not
  under the lock that other threads raise interrupt lines under, so a line raised in
  between was lost. Creality's boot-logo program on the X2000's second core slept for ever
  on a timer interrupt.
- *USB, OHCI* (`hw/usb/hcd-ohci.c`): more than 32 packets on one endpoint in one frame was
  taken for a fault of the guest's and the controller declared dead. Two queued network
  frames at full speed are 48 packets: a USB network adapter died under its first large
  transfer. The rest now waits for the next frame.
- *USB, DWC2* (`hw/usb/hcd-dwc2.c`; the K1 family's and the Raspberry Pi's controller): a device asking a suspended
  port to wake up - a hub that got a stick plugged in, after Linux had put the empty hub and
  the port to sleep - raised the port interrupt with no change bit set, which no driver can
  acknowledge: an interrupt storm, and the stick never found. It now drives resume and raises
  the wake-up interrupt as the hardware does, and the suspension ends when the driver ends
  the resume (the suspend and resume bits could never be cleared once set). And a channel
  the driver had disabled, or whose device was pulled out, kept its packet for another try:
  carried out later, its data went by DMA into a buffer the kernel had freed (seen as a
  kernel oops in an unrelated program after plugging sticks in and out). Such packets are
  now dropped, and taken back from the device where they were in flight.
  The model also said its core had no high-speed PHY, so Linux set itself up for full speed
  only (unlike the real chip); it now reports the UTMI+ PHY a high-speed core has. Transfers
  of up to 1536 bytes were cut into packets of the guest's packet size: a device of this
  computer (usb-host) keeps its own, and a USB 3 stick seen at full speed answered a 64-byte
  request with a 512-byte packet - overflow, babble, the stick reset three times a second,
  nothing read. Such INs are now asked of the device in its own packet size and the rest is
  handed out on the next ones. Split transactions (a full-speed device behind a high-speed
  hub's transaction translator) were not there at all; control, bulk and interrupt splits
  are done now (not isochronous). The channel interrupt in GINTSTS stayed set after the
  driver masked the channel in HAINTMSK, because QEMU only looked at the mask when a channel's
  own bit changed; on the hardware it simply follows HAINT and HAINTMSK. Raspberry Pi's own
  driver, dwc_otg, masks every channel its FIQ handler leaves to the normal interrupt, so the
  USB interrupt stayed up, and Linux's BCM2835 interrupt driver serves it before every other
  interrupt of the GPU: storms of the FIQ handler (DietPi on a Zero 2 W with a USB controller
  board: three times as many as the driver's own interrupts).
- *USB mass storage* (`hw/usb/dev-storage.c`): when a SCSI command gave less data than the
  host's command block asked for, the stick padded the WHOLE packet the controller offered,
  not just up to the asked length. The DWC2 driver rounds an IN up to whole packets - 512
  bytes at high speed - so 512 bytes went by DMA into the kernel's 96-byte sense buffer, and
  the K1's kernel oopsed in an unrelated program (epoll in ubusd or udevd) a second after a
  stick was plugged in. It now pads only up to the asked length.
- *Allwinner SD host* (`hw/sd/allwinner-sdhost.c`): no answer from a card is reported as a
  timeout as well (loaders tell that from a bad answer); the DMA part's reset bit clears
  itself; "SDIO interrupt" was raised at the end of every DMA transfer and is now the card's
  own line (a new input, which the Wi-Fi chip drives).
- *Allwinner I2C* (`hw/i2c/allwinner-i2c.c`): the soft-reset bit stayed set, and every later
  write was ignored. It resets the transfer and clears itself, as Allwinner's driver expects.
- *Allwinner timer* (`hw/timer/allwinner-a10-pit.c`): the reload bit clears itself once the
  count is loaded; loaders wait for that.
- *The GMAC's PHY* (`hw/net/npcm_gmac.c`, also made buildable apart from the board it came
  with): after auto-negotiation the other end was said to offer nothing; it now offers 10 and
  100 Mbit/s, both duplexes.
- *16550 UART* (`hw/char/serial.c`, `serial-mm.c`): a byte the other end could not take yet
  was dropped after four tries, and while it waited the guest's further bytes overwrote the
  oldest in a 16-byte transmit FIFO (Ingenic's driver writes more at a time). A pad's line to a
  chip is a Unix socket that ~280 one-byte writes fill when the reader is a few ms late, and
  SimpleAF's firmware transfer to the K1's mainboard chip lost bytes in the middle. Opt-in per
  UART (`serial_mm_set_lossless`, set by the boards on their chips' and units' lines, not on
  consoles): the byte waits however long, and the transmit FIFO is 64 bytes.

**Speed**

- *ARM, the domain access register and the process ID* (`target/arm/helper.c`, `ptw.c`,
  `cpu.h`, `accel/tcg/cputlb.c`): Linux for ARMv7 without LPAE switches the user domain's
  access off and on around every system call, and writes CONTEXTIDR at every change of
  process; QEMU emptied all its address caches each time. Now what the caches hold is
  tracked: a domain gaining access costs nothing, one losing it takes out only its few
  pages, and a change of process leaves the kernel's cache alone while it holds global
  pages only. `SCRIBBLER_DACR_STATS=1` counts the cases.
- *ARM, finding the next block* (`target/arm/tcg/translate.c`, `hflags.c`,
  `accel/tcg/cpu-exec.c`, `tcg/tcg-op.c`): a jump through a register - every return from a
  function - and every call to another page went through a helper that looks the next
  translated block up, tens of millions of times a second. The look in the processor's jump
  cache is now in the translated code itself. `SCRIBBLER_TB_INLINE=0` switches it off,
  `SCRIBBLER_TB_VERIFY=1` checks every prediction it makes.
- *MIPS, position-independent translation* (`target/mips/tcg/translate.c` and others; see
  "The XBurst2 CPU" above).
- *MIPS, the guest's TLB* (`target/mips/tcg/system/tlb_helper.c`): its 288 entries were
  searched one by one for every address; now through an index. `SCRIBBLER_TLB_INDEX=0` gives the
  search back, `SCRIBBLER_TLB_CHECK=1` compares the two.
- *Emptying the translation cache* (`tcg/region.c`, `util/qht.c`, `accel/tcg/tb-maint.c`):
  it is done with every processor stopped, and freeing the trees and the hash table of a
  full cache took 100 ms of that. They are replaced by new ones and freed elsewhere.
- *SD cards* (`hw/sd/sd.c`): a multi-block transfer was handed over a byte at a call; now a
  block at a call.
- *An idle controller chip* (`accel/tcg/tcg-accel-ops-rr.c`, `icount-common.c`,
  `tcg-accel-ops-icount.c`, `util/qemu-timer.c`, `util/qemu-thread-posix.c`, `system/cpus.c`):
  with `-icount`, a processor waiting for its next timer handed over to the main loop, which
  set a timer of its own, woke at it and handed back - three threads woken and the big lock
  passed twice at every timer - and every run of the timers woke the main loop twice and the
  monitor's thread besides, none of which had anything to do. Now the processor's thread
  sleeps to its next timer itself, and only timer lists with a timer due are told. An idle
  Snapmaker U1's head chip went from 18 % of a host core to 3.6 %, its main chip from 24 % to
  8 %. On Linux the processor's thread waits on its condition variable; on Windows and macOS,
  where such a wait ends late, on an event that every kick of the processor sets and a timer
  that ends when asked (`hw/misc/scribbler_vcpu_wait.h`: a high-resolution waitable timer; a
  kqueue timer and user event). `SCRIBBLER_VCPU_SLEEP=0` gives the old way, on all three.

**Added**

- *Slowed time* (`system/cpu-timers.c`, `util/qemu-timer.c`): the machine's clock can pass
  slower than the host's by a factor that may change while it runs and that several
  emulators share through a file (`SCRIBBLER_SLOW`, `SCRIBBLER_CLOCK_FILE`) - a printer is several
  emulators with deadlines to keep against each other. The file must be the same one for
  all of them for as long as any runs.
- *The XBurst2 CPU* (`target/mips/cpu-defs.c.inc` and others; described above).
- `tcg_gen_goto_ptr` for a front end that has found the next block itself, a variant of the
  TLB flush that keeps chosen jump-cache entries, and the build entries for the new files.

## Network

The pad has no network hardware but its Wi-Fi chip, so that is the adapter: what the emulated
chip "receives over the air" is whatever network QEMU is given. Nothing given means QEMU's
built-in NAT (like VMware's NAT): the pad gets 10.0.2.15 by DHCP, reaches the internet through
the host, and is reached through forwarded ports. Any `-nic` option attaches to the chip:

    ./run.sh nebula,rotate=90 board.img -nic user,hostfwd=tcp:127.0.0.1:8080-:80    # the pad's web page on localhost:8080
    ./run.sh nebula,rotate=90 board.img -nic bridge,br=br0                          # on the LAN, like VMware's bridged mode
                                                                                    # (needs a bridge and QEMU's bridge helper)
    ./run.sh nebula,rotate=90 board.img -nic none                                   # no network behind "scribbler-open"

Ports can also be forwarded while it runs, in the monitor: `hostfwd_add tcp:127.0.0.1:8080-:80`.
Mind that a joined pad talks to Creality's servers as a real one does.

To put the pad on the LAN as a separate machine, with its real ports, without making the
host's network card a bridge: a macvtap interface on top of the card (root for the set-up
only). The pad uses the MAC address stored in its image - `/info` on its web server, or the
"nvram mac" line of its console, shows it - and the interface must have the same one:

    sudo ip link add link eth0 name padtap0 address <the pad's MAC> type macvtap mode bridge
    sudo ip link set padtap0 up
    sudo chown $USER /dev/tap$(cat /sys/class/net/padtap0/ifindex)
    ./run-machine.sh board.img printer.cfg fw-folder -nic tap,fd=3,mac=<the pad's MAC> 3<>/dev/tap$(cat /sys/class/net/padtap0/ifindex)

The router then gives the pad an address, and other machines reach its web page (port 80) and
Creality Print can add it by that address. The host itself cannot talk to a macvtap guest
directly; for that add `sudo ip link add link eth0 name padmv0 type macvlan mode bridge`,
bring it up and `sudo ip route add <the pad's address>/32 dev padmv0`.

## Sending jobs without the touchscreen

`tools/creality-lan.py` speaks the protocol Creality Print uses on the local network (a
WebSocket on port 9999 and an upload on port 80; written down in
`docs/creality-lan-protocol.md`):

    tools/creality-lan.py <pad's address> status
    tools/creality-lan.py <pad's address> send part.gcode        # upload and print
    tools/creality-lan.py <pad's address> watch                  # progress, as it changes
    tools/creality-lan.py <pad's address> gcode 'G28'

It works the same against a real printer.

`scribbler lan ID ...` and the printer window's Job menu do the same for an emulated printer,
through whichever service it really has: Moonraker (port 7125) first, else Creality's service on
9999. While a printer runs, the launcher asks every so often what answers (`scribbler status ID`,
`"services"`): the job service, and the web page - Mainsail first, then Fluidd, then Creality's -
recognised by its page, on the printer's port 80, 4409 (SimpleAF's Mainsail) or 4408. Ports 80,
9999, 4408 and 7125 are at `net_port` and the three after it; 4409, added later, has a port of
its own (`net_more`), given at a printer's next start, so the others keep theirs.

## The printer's mainboard

The Ender-3 V3 KE's mainboard (CR4NS200320C13) carries a GD32F303RET6 that runs Klipper's
microcontroller firmware and talks to the pad over a serial line. `qemu-system-arm -M printer-boards,desc=<file>`
is that chip running **Creality's own firmware binary**, unchanged: the file
`/usr/share/klipper/fw/F005/mcu0_*.bin` of the printer's image. Around it the board is simulated
at the level of its pins: step and direction pulses move axes that press end switches; heater pins
warm a nozzle and a bed whose thermistors the chip's ADC reads; the stepper drivers answer on
their one-wire serial lines; the CR-Touch takes its servo pulses and gives its signal; an HX711
reports the force on the nozzle when it is driven into the bed.

Heaters simulated: the hot ends (`[extruder]` to `[extruder3]`), the bed (`[heater_bed]`), and
any `[heater_generic NAME]` (and `[heater_chamber NAME]` with a `heater_pin`) on a chip's pins
with a thermistor on an analogue input - Klipper's built-in thermistor types or a `[thermistor]`
of the configuration. One whose name contains "chamber" heats the chamber's air (a 200 W element,
assumed); any other heats its own small lump (40 W, assumed). The chamber is simulated as
air that the bed, the hot ends and chamber heaters warm, that loses heat through the walls and
faster while the chamber's fans run; every chamber sensor (`[temperature_sensor ...chamber...]`,
a chamber `[temperature_fan]`, a chamber heater's own) reads it. The K2 Pro's and K2 Plus's
`chamber_heater` heats; the K3's `[heater_chamber]` names no heater pin and is not simulated.

**The temperatures shown are the printer's.** The simulator answers every thermistor on Klipper's
EPCOS 100K curve against 4.7 kOhm (or the description's own table); the firmware may read it through
a table of its own - Creality's `temp_offset_flag` with `adc_temp_list` -> `actual_temp_list` (the
SPARKX i7's bed: "60" is the thermistor at 71.7 °C; the Hi's bed), or a `[thermistor]` curve that
is not that one (the K2s', the K3's and the i7's hot end, the U1's). The launcher, the printer's
window (its status bar and Graphs) and `scribbler status ID` show what the printer shows:
`printer.shown` - Klipper's own figures, asked through Moonraker where it answers (`"from":
"klipper"`), else worked out from the configuration the last start read and the same curves and
table (`"from": "configuration"`; the stock K1 family, the KE and the CR-10 SE have no Moonraker -
their thermistors are standard, and the figure is the thermistor's). `printer.hotend`, `.bed`,
`.chamber` and `.heaters` stay the temperatures at the thermistors; the windows give that one in
brackets, "(71.7 °C at the thermistor)", where the two differ by 1.5 °C or more (Klipper's own
figure also lags a heater that climbs fast), and "computed" where the printer's figure was worked out.

`run-machine.sh` starts the emulators and joins the serial lines (the pad's UART1, 230400 baud).
The mainboard's clock is the count of executed instructions held to real time
(`-icount shift=3,sleep=on,align=on`), 120.0 MHz as Klipper measures it. What passes on the line is
recorded (`tap.log` in the run directory); `tools/klipper-proto.py decode` prints it as Klipper
messages, and the same tool can talk to the mainboard without a pad. The simulated printer's
state is the machine's `state` property (QMP `qom-get /machine state` on `mcu-qmp.sock`):

    x=110.000 y=79.000 z=4.060 e=-10.001 hotend=181.6 bed=60.6 hotend_on=0 bed_on=1 x_stop=0 y_stop=0 touch=down gauge=87903

### Watching it print

![The simulated printer with a finished 3DBenchy on its bed](docs/printer-view.png)

*A 3DBenchy sliced with OrcaSlicer's Ender-3 V3 KE profile, sent to the emulated pad with
`tools/creality-lan.py` and printed by Creality's firmware on the emulated mainboard: 240
layers, 46 minutes.*

![The pad's own screen: the uploaded files and the print history](docs/pad-ui.png)

*Creality's interface on the emulated pad afterwards: the files sent over the network, and
the history - the finished Benchy, and above the test square the first attempt, which ended
after six minutes when the mainboard's emulator still lost serial bytes.*

    VIEW=1 ./run-machine.sh <eMMC image> <printer.cfg> <firmware folder>    # then open http://127.0.0.1:8125/

shows the printer in 3D in a browser (WebGL 2, nothing loaded from the network): the frame,
the bed sliding in Y, the head moving in X and Z, and the plastic as it is laid down - each
straight stretch a strand as high as its layer and as wide as the filament that went into
it, so too much or too little extrusion shows. Drag to turn, shift-drag to move, wheel to
zoom; buttons for the usual views, for the part alone, for colouring by height, and a slider
that takes layers off from the top. It is drawn from the step pulses the firmware gives the
motors, so it shows what the printer would do, not what the G-code asked for. The mainboard's
emulator reports the positions on its second serial port (`motion.sock` in the run directory,
250 lines a second while something moves: milliseconds, X, Y, Z, E, nozzle and bed
temperature); `tools/printer-view.py` draws them and can be attached and restarted at any
time. Tried with homing, bed levelling and a three-layer test square sent with
`tools/creality-lan.py`, which came out as three layers and exactly the file's 116.4 mm of
filament.

The first 12 KiB of the real chip's flash hold Creality's boot loader, which is not in the
printer's image; the model starts the application the way that loader does.

## Reading a real printer's chips

`tools/gd32dump` runs on a real Creality printer and reads a GD32 chip's whole flash through
Creality's own serial boot loader, the loader included. Afterwards the chip is exactly as
it was. It was tested on a K1 mainboard: [docs/gd32dump.md](docs/gd32dump.md).
How the loader works: [docs/gd32-bootloader.md](docs/gd32-bootloader.md).

## Licence

GPL-2.0-or-later, as QEMU (`LICENSE`).

Firmware is not part of this project and not in this repository. Creality's is downloaded from
Creality's servers when a printer is created; Sovol's SV08 image is published by Sovol on Google
Drive only and has to be downloaded by the user. Snapmaker's U1 update is fetched from Snapmaker's
public server and checked against the SHA-256 this program expects. FlashForge publishes no
firmware to download: a Creator 5 is created from its owner's eMMC image. Firmware built by others
belongs to its own project: the U1's Extended Firmware (GPL-3.0-or-later) and AFC's build of it are
fetched by their recipes from those projects' tagged releases, by SHA-256; OpenCreator from
Scratch's package from its releases, likewise; SimpleAF and its Kalico builds for the Ender-3 V3
SE are downloaded by the user, and SimpleAF on the K1 family is cloned by the printer itself.
