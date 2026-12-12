# Changelog

What changed in each release of scribbler, newest first.

## Unreleased

- **Fix: an emulated Octopus (STM32F446) on USB got moves before it had room for them** when its emulator fell a few milliseconds behind: "Move queue overflow" at 180-220 mm/s with a phase correction's finer step timing. Its USB data now reaches the chip when the chip's own time gets there, as the STM32F103's USB and the serial lines already did. The AT32F415's USB (the Snapmaker U1's heads) gets the same.
- **Simulated chips run Klipper v0.14:** they understand v0.14's new forms of `query_analog_in` (temperature readings sent in batches) and of I2C (`i2c_transfer`) alongside the old ones, so a simulated Octopus no longer stops at configuration under v0.14. Each chip uses the form its own firmware's dictionary has, as the real firmware of each version does. Not yet modelled: v0.14's `trigger_analog`, which an eddy probe's or a load cell's homing uses (docs/simulated-chip-families.md, "When Klipper changes a command").
- **Live view in your browser (T113 printers: Hi, Ender-3 V4, K2 family, K3, SPARKX i7 and i8):** a new tweak, off unless chosen (`scribbler set ID browser_live_view=on`, or Settings in the printer window), shows the printer's own WebRTC camera page (port 8000, also in the window's Network menu) in a browser on this computer. It's less faithful: scribbler changes the addresses in the printer's answer to a forwarded port on 127.0.0.1, so the video comes over TCP, which works with internet access off too. It also takes the H.264 formats numbered below 96 out of the browser's offer: current Chrome sends one, and the printer's webrtc_local crashes on it, on a real printer as well. Without the tweak the page still loads but shows no picture, because the emulator's network gives the browser no way to the printer's video (docs/fidelity.md, Cameras). The MJPEG views, Fluidd and Mainsail work either way.

## 0.1.29 - 2026-12-11

- **Hardware updates:** when scribbler improves a model, printers you made earlier are offered the fix instead of keeping the old description for good, and nothing changes until you say so. The launcher shows "Hardware update available" on those printers with what changes in plain words (for example, "Camera: now powered the way the real K2's is, so it's found after every restart"), and one click applies it. Your own changes to the hardware stay; where the update touches something you changed, it says so and keeps yours. The previous file is kept, so Undo puts it back. On the command line: `scribbler hw ID update` (`--dry-run` to see it, `--check` for scripts, `--undo`). This brings this release's camera and accelerometer fixes to printers made before them. Starts no longer change a printer's hardware file by themselves.
- **Accelerometers that never answered now work:**
  - Ender-3 V3 KE, CR-10 SE and Ender-3 V3 SE kit: the ADXL345 on the Nebula Pad's cable. The KE's input shaping (`SHAPER_CALIBRATE` and the screen's vibration test) and the CR-10 SE's Y measurement work. While the sensor is read, the printer's time may slow down for a while ("printer's computer busy"), so measurements stay correct.
  - Sovol SV08: the ADXL345 on its tool head's chip. Sovol's Auto-Calibrate and Belt test, from the knob, work with the chips emulated or simulated.
  - Generic Klipper printers with an EBB36: its ADXL345, by software SPI as in BTT's sample configuration or by the chip's SPI2 as in Klipper's.
- **Cameras:**
  - K2 and K2 Pro: the chamber camera is found after every restart, not only at the first start.
  - K1C and K1 Max: Creality's camera program no longer stops early in some boots. The emulated video unit now works beside the printer's processors, as the real one does.
  - T113 printers (Hi, Ender-3 V4, K2, K2 Pro, K3, SPARKX i7 and i8): the camera sends properly compressed H.264, so a 50-layer timelapse is about 1.6 MB instead of 61 MB.
  - Checked and working: timelapse on the SV08 and Plus 4, the cameras of the SPARKX i7 and i8, and the Ender-3 V4's self-check camera item.
- **Fix:** on a busy computer a lagging controller chip on USB or CAN no longer gets moves before it has room for them ("Move queue overflow" during input shaping). Its incoming data now waits until the chip has caught up, as on the serial lines.
- **Known issues:**
  - A T113 printer's own WebRTC live view page (port 8000) can't show a picture in a browser on this computer, because the emulator's network gives the browser no way to the printer's video. Their MJPEG views, Fluidd and Mainsail work. An opt-in setting for this is in progress.
  - The K3's request to crop its camera's picture fails harmlessly; what its real camera does with it isn't known.
  - A K1 with SimpleAF lists its camera twice in Fluidd and Mainsail.

## 0.1.28 - 2026-12-11

- **QIDI Plus 4: a simulated touch screen, now the default for new printers.** `screen=simulated` runs our own model of the TJC panel instead of its firmware: QIDI's program draws every page, answers the printer and takes taps exactly as the emulated panel does (all 139 pages, every reply, 219 taps compared), and QIDI's screen updater works through it. It takes a few per cent of a core instead of about half of one. `screen=emulated` runs the panel's own firmware for full fidelity, and printers made earlier keep their setting. In Settings (under "Faster, less faithful"), the New printer dialog, and `create`/`set`. What differs: the screen during an update is our own progress bar, and a picture too big for the panel draws nothing instead of overrunning its memory.
- **Built-in cameras are fitted** on the K1C, K1 Max, Hi, K2, Sovol SV08 and QIDI Plus 4, as parts of their hardware (`scribbler hw ID disable cam` takes one out; `scribbler fault ID set cam_camera=pulled` unplugs it):
  - K1C and K1 Max: Creality's camera service runs, with live view and timelapse; the K1 Max's first-start self-check now completes.
  - Hi: the self-check's camera check passes, and timelapse works. K2: the camera works on a printer's first start (after a restart it isn't found yet).
  - SV08: crowsnest streams it to Mainsail. Plus 4: Fluidd shows it.
- **T113 printers (Hi, Ender-3 V4, K2, K2 Pro, K3, SPARKX i7 and i8):**
  - The configuration memory (EEPROM) is kept between starts.
  - The SD/MMC and DMA controllers behave as on the chip, so a current mainline kernel boots with the real device tree, and the chip's temperature sensor reads a temperature that follows load.
  - Hi, Ender-3 V4, K2, K2 Pro: the window follows the screen's backlight, dimming with its brightness setting and going dark while the screen sleeps. Stock firmware runs these screens at 60 %, so their windows look dimmer than before.
- **`scribbler touch`** takes X and Y as the window shows the screen, on every model (the K2 family, K3 and Creator 5: 800 x 480). `--frame 480x800` keeps older scripts working.
- **`scribbler board`** keeps the chip running in real time, so a Klipper host of your own no longer reports "Timer too close" during homing.
- **Building from source:** `build.sh` brings an existing QEMU tree up to every part of the patch, so `--clean` isn't needed after an update.
- **Experiments:** [microklippy](https://github.com/destinal/microklippy) passed its second phase: it prints a real slicer file on scribbler's boards with the same steps as Klipper, shaping and pressure advance included (`docs/experiments/microklippy.md`).
- **Known issues:** on the K2 the camera is found on the printer's first start only; on the K1 family Creality's camera program sometimes stops early in a boot (replugging the camera brings it back).

## 0.1.27 - 2026-12-11

- **`scribbler board ID [CHIP]`:** runs one controller chip of a printer by itself, simulated or emulated as the printer has it, with its serial line on a socket (`--socket PATH`) or a local port (`--port N`, the default on Windows). Any Klipper host on your computer can then talk to it as to a board on USB or a UART: your own Klippy, test scripts, or microklippy. Emulated USB chips are relayed too, and a chip's reset is followed. `scribbler board ID stop` ends it; `list` and `status` show it, and the printer won't start while it runs.
- **Experiments:** `docs/experiments/` describes projects that use scribbler as a test bench. The first is [microklippy](https://github.com/destinal/microklippy), a Klipper host in Rust without Python, checked command for command against Klipper on scribbler's boards.
- **Fixes in the emulator:**
  - **Hi, Ender-3 V4, K2, K2 Pro, K3, SPARKX i7 and i8:** a reboot from inside the printer (including after an update or a factory reset) restarts it, instead of hanging at "Restarting system". A printer whose watchdog is no longer fed resets after 16 s, as the real board does, and the clock keeps its time through a reset.
  - **K1 family (both firmware lines), Ender-3 V3 KE, CR-10 SE, Ender-5 Max, Ender-3 V3 SE:** a power-off from inside switches the printer off, as the real board does, instead of leaving a halted printer shown as running. The Creator 5, SV08 and CB1 boards have no software power-off, so they stay on, as real ones do.
  - **K1 family and Nebula Pad printers:** the configuration memory (EEPROM) is kept between starts, so after a power cut mid-print the screen offers to resume, as on a real printer.
- **Fixes:**
  - `create ... run=simulated` (or `emulated`) now takes effect on generic Klipper printers; it was ignored. `create` also takes `--unproven`, as `set` does.
  - Model descriptions corrected: the K2 Pro's chamber heater, the SPARKX i7's CFS mini, the QIDI Plus 4's sensors, what was tested on the Ender-5 Max, and the list of models that start with simulated chips.
- **Install note:** the emulators and the `scribbler` command must be from the same release: an older emulator refuses the new EEPROM option.
- **Known issues:** the T113 printers' EEPROM is still erased at every start; Moonraker's reboot button on stock T113 firmware fails, as on a real printer (no `sudo` in Creality's image).

## 0.1.26 - 2026-12-10

0.1.25 was not released separately: its Windows package did not build. 0.1.26 carries that fix and everything of 0.1.25.

- **QIDI Plus 4** (new, works): QIDI's enclosed CoreXY printer on its Rockchip RK3328 board, made from QIDI's own eMMC image, which you download yourself (see Known issues). QIDI publishes no firmware for the two controller chips, so you build Klipper v0.12.0-65 (the image's own version) for them with `tools/build-klipper-generic.sh plus4-mainboard` and `plus4-toolhead`. Tested: Klipper ready, homing, Z_TILT_ADJUST on its two Z motors, the filament width sensor, and a print through QIDI's own PRINT_START (nozzle wipe, 9 x 9 bed mesh) to the end. A new Plus 4's mainboard chip is simulated and can run emulated (`scribbler hw ID run U_1 emulated`); the tool head's chip is emulated. The network comes in on a USB Ethernet adapter, not the board's own socket; there is no Wi-Fi, HDMI or sound.
- **The Plus 4's touch screen:** the TJC panel is emulated with its own processor, running the panel firmware and QIDI's screen program, and the printer's own software drives it, as on the real printer. It appears in the printer's window and responds to taps. You supply QIDI's screen program (`QD_Plus4_UI`, from QIDI's updates) next to the image; without it, or with `screen=off`, the printer runs without a screen and you use it through Fluidd.
  - The screen starts registered, as a real Plus 4's comes from the factory.
  - Screen updates work: QIDI's own uploader, including the offline update from a USB stick, puts its 20.5 MB program into the panel in about 4 minutes, and the panel keeps it across restarts.
  - **Screen version** (new setting, on by default, less faithful and marked so): QIDI's June 2024 image and screen program 2.1.3 disagree about the version, so every Plus 4 showed a "UI version doesn't match firmware" box. By default the screen is now told the version its program expects, and the box goes away. Change it in the New printer dialog, in Settings, or with `scribbler set ID screen_version=NUMBER|program|off`. `off` shows what a real Plus 4 with these versions shows.
  - While the printer's software keeps it up to date, the panel takes about two-thirds of a core of your computer (63-73 % measured); `screen=off` saves that.
- **The Plus 4 has scribbler's adb service** (on by default, as on the other printers): `scribbler adb ID`, the adb tab in the printer's window, or your own `adb connect 127.0.0.1:PORT`. A reboot or power-off from inside the printer (Fluidd's buttons, `systemctl`) now works: the printer reboots, or switches off as it does when you stop it. scribbler doesn't model the board's own display output (the touch screen is the separate panel), so the kernel is told there is none; the printer's disk is not changed.
- **Creality Ender-5 Max (F004)** (new, works): a Nebula Pad printer with three controller chips, made from Creality's update 1.2.0.24, which is downloaded and checked like the other Creality models. The recipe `e5max-stock` goes through the first-start pages and the whole self-check from the screen (heating, the bed tilt calibration on its four load cells, 8 x 8 auto leveling, input shaping), and a print completes. None of Creality's updates has a program for the leveling board under the bed, so that chip is simulated until a firmware flashes one into it. The recipe `e5max-simpleaf` installs SimpleAF, which puts Kalico into all three chips, and the leveling board then runs emulated. A new Ender-5 Max starts with its mainboard and tool head emulated (see below).
- **Raspberry Pi 3 Model B** as the computer of a Klipper printer of your own (`generic-pi3b`, works), alongside the BTT CB1. Tested with MainsailOS 3.0.2 and a BTT Octopus v1.1: Klipper ready, homing, heating and a print to the end. An ADXL345 on the Pi's own SPI0, read through Klipper's Linux process, measures 3200 readings a second, and SHAPER_CALIBRATE on X works. Not modelled yet: the header's UART, GPIO inputs, Wi-Fi and HDMI.
- **Klipper printers of your own, from the New printer dialog:** "Klipper printer on a BTT CB1" (or the Pi 3B) asks for your card image, your printer.cfg and the Klipper firmware you built for each `[mcu]`. Each firmware is read as soon as you choose it, so the dialog tells you which board it is for and how Klipper finds it (USB, or CAN with its uuid), or what is wrong with it. A Hardware row shows what scribbler recognised in your printer.cfg before the printer is made.
- **Emulated STM32F4 chips:** an STM32F401 or STM32F446 can now run its own Klipper program instead of being simulated. A BTT Octopus v1.1 runs your Klipper build on its USB port, and a new one starts emulated. The BigTreeTech SKR Mini E3 V3.0 is in the parts library, with its four drivers on one serial line, each answering at its own address; Klipper's example configuration for it imports with every part placed, though no printer has been run on it yet.
- **Operating system as a choice:** the New printer dialog's "Firmware" row is now "Operating system". It lists the maker's versions found on your computer (or the one that will be downloaded), the printer's other firmware lines and variants (the K1C's CFS-C line, the Creator 5's OpenCreator from Scratch), and card images for your own Klipper printers. The tested version is the default and is named ("Tested with firmware version 1.3.3.5."); a version scribbler hasn't tested says so. On the command line: `scribbler os MODEL` and `create NAME MODEL os=ID`.
- **Ender-3 V3 SE with SimpleAF:** its chip runs simulated through a whole print, so new ones start simulated. SimpleAF's load cell Z offset works on simulated and emulated chips: put a weight on the bed for LOAD_CELL_CALIBRATE with `scribbler control ID bed_weight=GRAMS` or "Weight on the bed" in the Bed panel. The gauge's 80 counts per gram is an assumption, not a measurement.
- **Every printer runs from its own hardware file.** A printer made by an earlier version gets one at its next start: its model's template where that is exactly the same machine, otherwise a draft made from its own printer.cfg, with every difference listed. The old files are kept beside it, and one line says what happened. Printers are now titled by their model ("K1C", "Ender-3 V3 KE") rather than "Creality printer, from cfg-now/printer.cfg". Removed with the old way: the Hardware page's Legacy view and "Move to template…", `scribbler hw ID unadopt` (use `hw ID undo` and `hw ID history`), `scribbler describe` (use `hw import` and `hw ID json`), and `hw import --format 1`. **Going in the next release:** the setting `hardware=stock` and parts fitted the old way in machine.json; a printer that still has either tells you once.
- **The Hardware page** is a new editor: the template and your changes at the top, with the configuration check and any changes waiting for a restart ("Restart now"); a toolbar (Add, Remove, Replace, Undo, History, Run the chips, Config lines); the parts as a tree by board and connector, or by what they do; and tabs for parts, connectors and pins, buses, and the configuration check with its fixes. Add takes you through what, where and a check, with kits as well as single parts. Values that are guessed, inferred or taken from printer.cfg are marked as such, and a file drafted from printer.cfg has a Review sheet that starts with what is least certain.
- **Kits and parts:** the K1 Series CFS Upgrade Kit is a kit whose parts you can move, change or remove afterwards (`scribbler hw ID add-kit creality/k1-cfs-kit`, `boxes=0..4`, `remove-kit`), and it gives exactly the printer the old `cfs_kit=on` gave. The Mods pane's add-ons, the Wi-Fi module and the Creator 5's USB Ethernet adapter are parts too: disable the Wi-Fi module and the printer has no Wi-Fi. A BTT Eddy can be a part plugged into the host board's USB, the same as `attach ID btt-eddy`.
- **Hardware file commands:** `hw ID replace PART TYPE` puts a part of another type in its place; `hw ID board ROLE TYPE` swaps a board; `hw ID export-config [PART …|--all]` prints the printer.cfg lines your parts need (scribbler never writes printer.cfg). The file is checked strictly, with the line, the path and the nearest known name for each mistake, and JSON Schemas for editors are in `host/core/schema`. Older files still start, with their findings as warnings. The configuration check now compares a driver's address with printer.cfg's `uart_address`. A start names any parts that aren't simulated, and keeps quiet about a stock template's own fans. `docs/hardware-file.md` is a reference for the whole format.
- **`scribbler hw import printer.cfg`** now writes a hardware file draft, which you go through with `hw ID review`, `confirm` and `accept`. It reads much more: chips on USB and CAN, chamber heaters and fans, probes (including a BTT Eddy), the K2's extruder drive, an ADXL345 on a Raspberry Pi, the QIDI Plus 4's sensors, and drivers' addresses. A thermistor type the library doesn't have is now asked about rather than quietly taken as an NTC 100k.
- **More faults:** a "Cables and networks" group and a "Storage" group. Put noise on a chip's serial line or cut it; pull a chip's USB cable or make it flaky; pull an attached adapter or the Ethernet cable; take the Wi-Fi network away (each Wi-Fi chip notices as its real one does); give the printer's storage or a USB stick read errors, write errors, slowness, a full disk or damaged data. Damaged data changes the disk image, so a snapshot is taken first (ticked by default). All of them end at power-off. For a stuck-on heater, the watch now waits as long as the temperature still rises (up to 15 minutes) before it writes "no reaction".
- **A blocked filament** in a filament box slot: tick "Blocked" in the window's box controls, or `scribbler control ID cfs1a=clog`. The filament stops just past the printer's filament sensor and the box's buffer fills up, as with a blocked hot end.
- **Simulated plastic** (Tweaks tab, off by default): scribbler records every print and builds the part along the head's true path in the simulation, ringing included. The 3D view draws it, coloured by how far its outer walls are from the commanded path (blue inward, red outward), with Exaggerate up to x50 and a tag saying it is a simulation. Export it as PLY, 3MF or STL; the Vibration pane's "Unrolled wall" lays the outer wall flat to measure the ripples. The last 5 recordings are kept. On the command line: `scribbler plastic ID start|stop|status|export|ringing|wall|keep`. It is only as close as the resonance profile: on a ringing tower on an emulated K1C, a 43 / 52 Hz profile gave walls ringing at 43.01 and 51.74 Hz (`docs/fidelity.md`).
- **Switch a chip between emulated and simulated while the printer runs** (`scribbler hw ID run CHIP|all emulated|simulated --now`, or "Switch now" on the Hardware page). Klipper loses the chip until it is restarted; `--restart-klipper` does that for you. **Restart Klipper** is one action wherever Klipper has lost a chip, and it now gets through without a network too: through Moonraker, Creality's service, or the printer's adb link.
- **Creality's chip boot loader behaves as the real one** (read out of a real K1 mainboard), for emulated and simulated chips. As on the real printers, FIRMWARE_RESTART now waits the loader's 16 s (K1 family, Nebula Pad printers, Hi, K2 and K3 families). The new tweak **Fast firmware restart** (off by default, less faithful) skips that wait: on a K1C, FIRMWARE_RESTART to Klipper ready took 17-22 s instead of 24-32 s.
- **Resonance and phase work** (for FieldShaper and the like): the emulated TMC2209 and TMC2240 track their electrical phase, so DUMP_TMC shows it. Resonance profiles can plant disturbances of known size and phase and set the accelerometer's timing. `scribbler vib ID start --export` writes every step, every sample and Klipper's own plan on one clock, and `tools/fsx.py` reads it and checks it. `scribbler shaper-ab` shows cross-axis leakage. A new tweak, "Exact-instant accelerometers", is off by default and marked less faithful.
- **Your own system on a K1 or Nebula Pad printer:** "Boot image" in Settings (or `set ID boot_image=FILE`) starts a uImage of your own, such as a rescue system, with the printer's disk still attached; the window and the launcher's list show that it isn't the printer's own system. `scribbler touch ID X Y --hold SECONDS` holds a finger on the screen from power-on. The K1's mainboard chip has its debug port (SWD) wired to the board, as on the real printer, and Creality's chips have their real flash size. `set ID outside=off` keeps a printer from reaching anything beyond your computer. A K1 Max's Ethernet works under Ingenic's newer driver too. The K1 family's and Nebula Pad's disk images now have the board's real eMMC size; older ones grow once at their next start.
- **A disk image of your choice:** `set ID disk=FILE` (Settings: "Disk image") makes any image of the right kind the printer's disk, used in place like a virtual machine's disk. "Keep this image unchanged" throws each run's changes away, and "Copy into folder…" makes it the printer's own.
- **gd32dump** (`tools/gd32dump`, in C and in Python): reads the whole flash of a GD32 controller chip on a real Creality printer through Creality's boot loader, and leaves the chip as it was. The C tool was tested on a K1 mainboard; the Python one only against a stand-in loader so far.
- **The window:** "Clear the bed" clears it for the whole printer, webcams and other windows included (also `scribbler clear-bed ID`). The red chip banner has a Dismiss button. See-through parts are readable in dark mode. The sound button no longer changes size and shifts the layout every time the printer beeps, and its speaker stays visible while it is lit in a dark theme. Settings no longer saves a value you only tabbed through.
- **Faster:** the Ingenic boards (Nebula Pad, K1 family, Creator 5) handle their devices more efficiently. An Ender-3 V3 SE with a CFS adapter on its USB port takes 5-11 % less CPU; a stock KE at rest shows no change.
- **Also:** the Creality Hi's two Z motors are modelled, so Z_TILT_ADJUST levels a tilted bed; downloads follow `NO_PROXY`; the launcher writes in its log when and how it was closed; on the Nebula Pad, scribbler's adb uses the serial line no Creality printer uses (ttyS5; existing printers move at their next start).
- **Fixes:**
  - **Input shaping on simulated chips could come out wrong, in every release since 0.1.20.** A K1C with simulated chips found 31 to 47 Hz in four sweeps out of five, where its emulated chips find 52.4 Hz, because Klipper lost some of the accelerometer's readings on a busy computer. It now finds 52.4 Hz in five sweeps out of five. If you calibrated input shaping on simulated chips, measure it again.
  - **Snapmaker U1, broken in 0.1.24:** a new U1 couldn't finish its first-start calibration: after cleaning the first nozzle it missed its dock. Fixed, with emulated and simulated chips.
  - **K2 and K2 Pro, broken in 0.1.24:** a new one couldn't finish its self-check: the cutter calibration stopped with "Endstop x still triggered after retract". Fixed, with emulated and simulated chips.
  - **Ender-5 Max and K3:** new printers start with emulated chips. With simulated chips, one Ender-5 Max self-check in three left the bed mesh 1.8 to 3.2 mm too high (the two on this release's build were right, which is too few to rely on), and a K3's self-check can't finish its nozzle offset calibration (homing, a mesh and a print work). Existing printers keep their setting, and simulated can still be chosen.
  - Ender-3 V3 KE with a simulated chip: the first-start self-check failed at the Z offset ("level sensor data transmission anomaly"). The K1 family's simulated chips now home Z without retrying at lower speeds.
  - Nebula Pad printers (KE, CR-10 SE, Ender-3 V3 SE, Ender-5 Max): their chips' serial lines now run at the real baud rate. With simulated chips, prints and input shaping tests could stop with "Move queue overflow", most often on a busy computer.
  - On a busy computer, a long run of moves (such as SHAPER_CALIBRATE) could leave a motor on a Creality chip milliseconds behind Klipper's plan for the rest of the run, or end a resonance test with "Move queue overflow". Time now slows down before Klipper's queued steps run out.
  - On a busy computer, the chips could start before the printer's update script reached their boot loader, so a new firmware or SimpleAF's first start updated nothing.
  - Simulated chips behind Creality's boot loader (K1 family, Nebula Pad, T113 printers) were flashed again at every start.
  - **Wi-Fi on the K1C and K1 Max with the CFS-C firmware, and on the Snapmaker U1:** the printer sometimes failed to join its network, on the first-start pages or after a restart, and tried again only 30 seconds or more later. The emulated Wi-Fi chip reported a join faster than a real one can, and these printers' newer Wi-Fi driver threw the report away. It now joins at the first try. The Hi's, K2's and other T113 printers' Wi-Fi chip now also takes a realistic moment to report a join (nothing failed there).
  - **Setup recipes:** the Hi's recipe no longer stops at the self-check's "No camera detected" notice, which closes by itself; and a step waiting for a log line that ends in a space or tab no longer misses it now and then (the Hi's Wi-Fi step, the network page of the KE, CR-10 SE and Ender-5 Max, the K3's Wi-Fi steps).
  - Ports: two printers started for the first time at the same moment could get the same ports, and the second failed with "Could not set up host forwarding rule". A port that something else is using is now replaced at the start, and the start says so. Printers' adb ports stay out of the range adb searches for Android emulators, so `adb devices` no longer lists a printer as "emulator-5554 offline" and a plain `adb shell` works.
  - A Creality chip program flashed back over a longer one is recognised as the original again.
- **Known issues:**
  - Allwinner T113 printers (Hi, K2, K2 Pro, K3, Ender-3 V4, SPARKX i7 and i8): a reboot from inside the printer stops at "Restarting system". Stop and start the printer from scribbler instead.
  - QIDI Plus 4: QIDI's own automount script sometimes misses a USB stick that is already in when the printer starts. Unplug it and plug it in again.
  - QIDI Plus 4: QIDI's eMMC image can't be downloaded automatically. Download it from the Google Drive folder linked from QIDI's wiki (wiki.qidi3d.com/en/Memo/flash-emmc), unpack it with 7z and put the .img in the firmware folder, as `scribbler create` explains. The screen program and the chips' Klipper are yours to supply too (see above).
  - QIDI Plus 4: the touch screen's touch controller speaks the protocol of a common kind of chip, which may not be the real panel's.
  - Ender-5 Max: Creality's own update script finds no firmware file for the chips' boot loaders, so it never updates them. What the factory puts on the chips is not known; Creality's programs from the update stand in for it.
  - Ender-5 Max: fast heating faster than 5x can end the self-check, because the screen's own check ("hotbed power corrupt") stops it when the bed warms up too quickly.

## 0.1.24 - 2026-12-08

- **Set up a printer, step by step.** A first-run wizard opens while you have no printers (later: File > "Set up a printer, step by step…"). It checks your computer, shows which printers will run on it, downloads the firmware with its progress, builds a golden printer from the model's recipe and creates your printer from it. Downloads resume after a dropped connection, go through a proxy (HTTPS_PROXY / ALL_PROXY, or the system's on Windows and macOS) and can be cancelled. On the command line: `scribbler doctor`, `fetch MODEL` and `setup`. The New printer dialog now gives the real download source and size.
- **Faults:** make a printer's parts fail: thermistors (open, shorted, stuck, intermittent, off the block), heaters (dead, weak, stuck on), fans, end switches and probes, motors (skipped steps, belt slip), filament (runout, clog) and a power cut. A fault can start now or at a time, height, layer or Klipper log line. It acts on the emulated hardware only, so the firmware finds out through its own sensors. Use the window's Faults menu, `scribbler fault ID …`, or fault plans; `run-test --fault/--expect` reports whether the firmware caught it and how fast.
- **Logic analyzer:** `scribbler capture` (or Machine > Logic analyzer) records a printer's pins, Klipper's serial lines, the stepper drivers' messages and ADC readings on the printer's own clock, and exports them for PulseView (.sr) and GTKWave (.vcd), with every Klipper message decoded. A ring mode keeps the last seconds and saves itself when Klipper shuts down or a chip crashes. `scribbler capture decoder --install` adds a Klipper decoder to PulseView and sigrok-cli.
- **Debug a chip with gdb:** `scribbler chips ID debug CHIP` (or Debug… in the Chips view and on the crash banner) starts a gdb server for an emulated chip on 127.0.0.1 while it runs. Halting it stops the chip's clock, as a real probe does.
- **A notification when a chip is flashed,** by the printer's own updater or by scribbler: once per new program, with its version, size and what it replaced. Preferences can turn the desktop part off.
- **Generic Klipper printers (first stage):** `create NAME generic-cb1 CARD.img cfg=printer.cfg fw.mcu=…` builds a printer of your own on a BigTreeTech CB1 from your card image, printer.cfg and boards' Klipper firmware. Simulated STM32F446 (Octopus v1.1) and STM32G0B1 (EBB36 v1.2, on CAN) chips. A Voron 2.4 homes, levels its gantry and prints. `scribbler hw import printer.cfg` drafts a machine file from any printer.cfg.
- **Simulated chips with your firmware's dictionary:** `dict=` takes a simulated chip's command dictionary from a firmware file you choose.
- **Printers that follow printer.cfg move to their model's template** at their next start, but only when the result is identical byte for byte. `scribbler hw ID unadopt` undoes it exactly. Printers that differ stay as they are; the Hardware page's "Move to template…" shows what differs first.
- **Creator 5 tool holders:** a holder's position is now hardware, and a tool in its holder is an obstacle, so a pickup aimed wrong fails as on the printer. "Carriage by hand" (or `control ID hand=…`) pushes the carriage for OpenCreator's holder calibration. The Hardware page shows where each holder is and where the firmware thinks it is. Snapmaker U1: a carriage off a dock's X is stopped by the dock.
- **Fixes in the emulator:**
  - CoreXY printers: the X and Y end switches follow every step of either motor. A switch on another chip could stay pressed after the carriage left it, and every G28 then failed with "Endstop y still triggered after retract".
  - An accelerometer on another chip than the motors (the K1's nozzle board, the Hi's boards) now feels each step when it happens. It used to see them 4 ms late (1.25 ms on the K3); on a K1C, Klipper now sees it about 1 ms behind. `SCRIBBLER_ACCEL_SYNC=0` brings back the old way.
  - Windows and macOS: an idle chip's emulator sleeps until its next timer, as on Linux, so a printer at rest takes about as much CPU as on Linux (an OCFS Creator 5's four chips: about 1 CPU, was about 1.5). `SCRIBBLER_VCPU_SLEEP=0` brings back the old way.
- **Light and dark:** the menu bar and top toolbar follow the chosen theme under KDE's Breeze. In light mode the 3D view, the frame around the printer's screen, the terminals and the plots are light too.
- **Wording:** the window, command line, error messages and README read as natural English.

## 0.1.23 - 2026-12-07

- **A chip that crashes is shown, explained and written down.** When one of a printer's controller chips locks up or keeps resetting, the printer's window shows a red banner saying which chip, what happened and why (for example "its program is only partly written", with where it stopped and how much of the program is there), with Flash again..., Show chips, Copy details and the crash report. The printer turns red in the list and on the Overview, one desktop notification appears (Linux, macOS, Windows), and Klipper's "Unable to connect" or "Lost communication with MCU" gets a line under it naming the crash. A crash report goes into the printer's `crash-reports` folder. The chip stays stopped exactly as a real one would: nothing is reset or flashed unless you click. When Klipper shuts down a chip that still runs, an amber banner says so.
- **Flash again...** picks a program from the chip's flash history (the crash's suggestion first), the factory program or another file; Boot loader instead hands it to the printer's own updater. `scribbler chips ID use-file CHIP FILE [--now]` does the same from the command line.
- **The command line:** `list` marks a printer whose chip crashed, `status` says it, `messages` adds a line under Klipper's that the crash explains, and `wait` and `run-test` stop at once (run-test ends with `chip-crashed`, exit status 2).
- **Export printer report** (Machine menu, the launcher's Printer menu; `scribbler report ID [FILE.zip] [--list]`): one zip for a bug report - versions, the hardware file, settings, logs, chip states and crash reports - with every file shown before it is saved and private details taken out (home folder, user and computer names, tokens, Wi-Fi, serial numbers, MAC and IP addresses, e-mail).
- **Emulator:** a chip that locks up keeps its registers, fault registers, stack frame and the code where it stopped, and each reset keeps its cause and time; RP2040 chips report lockups too. Creator 5: a mainboard program the flasher wrote only in part keeps its `.partial` mark after the chip's reset (it used to be dropped, and the half program counted as whole); a flash cut off part way is no longer kept as a new entry in the chip's flash history.
- **Also:** the Creator 5 with OpenCreator from Scratch shows Klipper's log (OCFS writes it to its own folder); the printer's state reads "Klipper stopped" when Klipper is in error, also while Moonraker still keeps the last print's state.

## 0.1.22 - 2026-12-07

A fix release on top of 0.1.21.

- **Creator 5 and Creator 5 Pro:** the start's line about the saved calibration (extruder.json) compared the saved figures with themselves, so it always said they were as the configuration has them. It now compares them with the configuration's own figures and names each one that differs. The printer itself was not affected: it used the saved figures either way.
- **Thermistors:** where the firmware reads a hot end or bed through a table of its own (`[thermistor NAME]`, as Creality's firmware sets on the Hi, SPARKX i7 and i8, K2, K2 Pro, K3 and Ender-3 V4), the emulated sensor follows that table instead of a built-in curve, on every printer.
- **Board corrections reach adopted printers:** a fix to a board file now reaches printers that took the board before the fix, at their next start; it is noted in the printer's history, and a board you edited by hand is kept. First case: the SPARKX i7 tool head's hot-end fan, which kept running. `scribbler hw ID` names the revision each board runs.
- **Release pages** now start with their version's notes from CHANGELOG.md.

## 0.1.21 - 2026-12-07

- **Printers:** every printer has a template now. The Ender-3 V4, the SPARKX i8 (on the i7's boards and on its own board), the Sovol SV08, the Snapmaker U1, the K3 and the K1C on the CFS-C line joined the others, each seen on a printer: started, homed, meshed, printed, and taken back to its configuration byte for byte. A variant of a model is made on its base model's template.
- **Accelerometers in the window:** the Vibration pane (the recorder, live graphs of the head and the sensors, a summary), Compare input shapers (A/B; `scribbler shaper-ab`), and the resonance profile chosen from a file on the Tweaks tab and in the launcher's Settings. Each accelerometer's readings are kept beside a recording as the firmware took them. The LIS2DW no longer reports false overflows. `docs/accelerometers.md` covers every printer's sensors.
- **Speed**, measured against 0.1.20's emulators on the same computer: a stock K1C starts to Klipper ready 11 % faster (44.9 s to 39.9 s) and runs G28 plus SHAPER_CALIBRATE 2.3 % faster (583 s to 570 s); a Creator 5 (OCFS) starts from a snapshot 4.5 % faster (73.6 s to 70.3 s). Print times are unchanged. The X2000E/X2600 take TLB exceptions and returns from them more directly, and QEMU's TLB and jump cache keep more of what they hold.
- **Opt-in, less faithful:** a bigger TLB in the board's processor (`mips_big_tlb`).
- **Also:** the 3D view's See through fades the whole machine except the nozzle and the bed's surface; printer windows say "scribbler" in the title bar; the configuration check lists a joint's mm per turn that is read from the configuration at each start, instead of comparing it.

## 0.1.20 - 2026-12-06

- **Creator 5 and Creator 5 Pro:** the mainboard chip (GD32H737) no longer holds the printer at 5 %. Its emulator lost the time of each wake-up while the chip was stopped or asleep (an erased chip at OCFS's first start, its ROM loader, firmware that sleeps between timers) and fell further and further behind, worst on Windows and macOS; it now makes up its idle time as every other GD32 does. A chip that falls behind is now shown as "a chip fell behind", apart from "your computer is busy".
- **Time under load:** the board's emulator gives a beat every millisecond, and the chips slow time within 8 ms of it stopping (the U1's "Timer too close" on a frozen board is gone). A board short of the host slows time; a busy board slows it only when Klipper is late. Input shaping on a K1C is about 30 % faster than before.
- **Accelerometers:** modes of resonance integrated exactly, with the sensors' own noise; proven on the K1C, the Hi (two sensors on two chips) and the K3's knock homing. Opt-in: a resonance profile of your own, and noiseless sensors. Tools: the vibration recorder (`scribbler vib`), `tools/resonance-fit.py`, `tools/shaper-ab.py`.
- **Also:** the X2000E/X2600 are faster at calls between functions (about 1.9x); recipes for the Snapmaker U1 on AFC's firmware, with and without a Creality CFS; `scribbler version`; the speed test after each release watches through the chips' flashing.

## 0.1.19 - 2026-12-06

- **Windows:** printers no longer drop to 5 % while something moves. The board's watch read the emulator's CPU time in Windows' 15.6 ms ticks, so half its readings on a busy board were 0 and asked for the full slow-down (confirmed on GitHub's Windows machine with 0.1.18: 0 in about half the busy readings, none on Linux); it now reads the process's cycle count.
- **Every system:** an idle printer no longer counts as "moving" for 18 s in every 36 (a 32-bit wrap of the chips' last step), and Klipper's shutdown or a chip's reset closes what the chips had open.
- **Speed:** the X2000E/X2600 (K1 family, Creator 5) are faster: a change of process keeps the kernel's translations (about 2x for processes talking to each other), and floating point runs on the host's FPU when the result is certain (about 1.9x).
- **Printers:** the K1 family's chip supply and mainboard-chip reset are modelled (Creality's `mcu_reset.sh` and master-server's recovery work); the Ender-3 V3 SE with SimpleAF; AFC's external buffer in attached boxes; the OCFS 0.1.0 package is downloaded for a Creator 5 when none is given.
- **Also:** a whole-printer speed test runs on GitHub's Windows, Linux and macOS machines after each release.

## 0.1.18 - 2026-12-06

- **Creality K3:** it runs with all its chips simulated, and new K3s get simulated chips by default: its mainboard chip (GD32H737 with Creality's motor control) and its tool head chip (the accelerometer, IMU homing, the extruder drive behind it). Commands the K3's Klipper does not send are listed where simulated is chosen.

## 0.1.17 - 2026-12-06

0.1.16 was not released separately: its Windows package did not build. 0.1.17 carries that fix and everything of 0.1.16.

- **Filament from an attached box reaches a head** (`scribbler attach ID cfs feeds=t0 [tube=MM]`): the box's outlet routed into a head through a tube, the head's own filament sensor and extruder, run-outs, live re-routing, the head colours in the view, and a "Filament path..." button in the window.
- **Speed (from 0.1.16):** faster emulated processors: cross-page linking and the kernel domain mark on ARM, a QEMU TLB that grows when full (all boards), the floating-point state checked at run time (32-bit ARM), and one-look-up SWL/SWR stores on the Ingenic boards. The T113, H616 and RK3562 boards use 4 KiB target pages, which fixes code that could run in its replaced form.
- **Printers (from 0.1.16):** the K3's mainboard chip can run simulated. A Creator 5 can be made from an OpenCreator from Scratch package, and its own boot stage can run (`spl=run`). Templates for printers with nothing to read, the K1 Max on the CFS-C line, the SPARKX i7's firmware commands, the Creator 5's saved calibration and its mainboard chip's loader.
- **Also (from 0.1.16):** scribbler finds itself after an update installed while it runs.

## 0.1.15 - 2026-12-05

- **Templates:** a correction to a template reaches the printers made from it; calibration figures are read from the printer's configuration; `adopt --dry-run` writes nothing of the printer's.
- **Heated beds:** a Creality mains bed is 800 W, and M190 no longer stalls short of its target.
- **Temperatures** are shown as the printer shows them; the thermistor's own reading is a detail.
- **Chips:** a half-flashed chip (a power cut in the middle of an upload) or a chip whose program is broken behaves as it would in the real printer, a dead chip, instead of ending its emulator.
- **CR-10 SE:** the piezo sensor behind the nozzle rests at half scale, so a stray reading no longer counts as a touch.
- **T113 printers:** the serial ports' receive FIFOs are as the SoC has them, so a chip's version is read whole.

## 0.1.14 - 2026-12-05

- **Quitting:** closing the launcher with printers running asks what becomes of them: leave them running, stop them and quit, or cancel, with "Do this every time"; Preferences has the same choice. Printers outlive the launcher: ending it by a signal, or stopping the desktop's service it runs in, no longer switches them off.
- **SPARKX i7:** a hardware template, and the recipe `sparkx-stock` (its first-start pages and self-check).
- **Simulated chips:** the Snapmaker U1 is proven with all five chips simulated (its main chip, the heads' accelerometer stream, programs from the DFU loader).

## 0.1.13 - 2026-12-05

- **Appearance:** Follow the system, Light or Dark, in Preferences, with `--appearance` or with `SCRIBBLER_APPEARANCE`.
- **Hardware templates** for the Hi, the K2 and the K2 Pro (stand-in chips, closed-loop motors, the cutter, the wiper).
- **Fix:** the Creator 5's mainboard chip starts again after its boot loader.

## 0.1.12 - 2026-12-05

0.1.9 to 0.1.11 were not released separately; their changes are here. They made the window build again with Qt 6.2, MSVC, GCC 11 and Apple's clang.

- **Creator 5 and Creator 5 Pro work:** the Pro proven on OpenCreator, the plain Creator 5 from a Pro's image. FlashForge's start-up names the model chosen; the built-in camera sits where the real one does and answers with its own USB id; OpenCreator's camera works without FlashForge's streamer; changes to the printer's disk are settings, off unless chosen.
- **Simulated chips** (each chip either emulated, running its own firmware, or simulated, a faster model of it): proven on the K1, K1 Max and K1 SE, the K1C and K1 Max on the CFS-C line, the Sovol SV08 (on USB and on CAN), the Creator 5 and Creator 5 Pro, the Hi, the K2 and the K2 Pro; the Snapmaker U1's tool heads home on their coil, change tools and print. A BTT Eddy can be simulated (`attach ID btt-eddy kind=simulated`). A chip that has a simulated model can be chosen on any printer.
- **Hardware:** printers from parts. The Hardware page shows the printer's hardware file as a tree and a pin table, with Add part and Take out; parts and chips can be disabled and stay in the file; edits are kept with a history. The configuration check compares printer.cfg with the hardware file and never writes it. Templates for the Ender-3 V3 KE, the K1C, K1, K1 SE, K1 Max, CR-10 SE, Creator 5 and Creator 5 Pro.
- **Chips' programs:** the T113 printers' chips take a new program from the printer's own update, and the K1 CFS-C firmware's chips from `check_fw.py`; every program a chip is flashed with is kept. `scribbler chips ID` and the window's Chips view show each chip's program and state, with Reset, Power cycle, Boot loader and Run this one. The Nebula Pad printers' chips start in Creality's loader and take a new program.
- **A bed that is not flat:** twist, corners, a bump, waviness, growth when warm and a probe's scatter, with a panel for the bed's shape.
- **Window:** a new manager frame with an Overview page, a Settings page, the Screen tab as the printer's window, logs with search through the whole log (up to 8 MB), graphs over the whole run, views that can be put anywhere, the screen's turn as a visible choice. A printer's window can be closed and reopened from the command line. adb is on for a new printer unless it is made with `adb=off`; adb and the serial root shell are two boxes in the New printer dialog.
- **Speed:** time is slowed for a busy board only while it is late. Seen on a K1C with SimpleAF: idle, it is no longer slowed (it had been 29 % of the time), and its load-cell probing G28 273 s to 65 s, PROBE 51 s to 11 s, a 3 x 3 mesh 560 s to 132 s; a Creator 5 Pro with its camera streaming, G28 159 s to 48 s. The HX711 gauges convert on their own clocks: a K1 Max's 7 x 7 mesh went from 1312 s to 867 s.
- **Recipes:** `ke-stock`, `k2-stock` (with the K2 Pro), `cr10se-stock`; `k1c-stock` completes the whole self-check. The K1C and K1 SE are listed as working.
- **Experimental, off by default:** `usb_composite`, the camera and the USB socket as one device (Creator 5; the K1 family and the Nebula Pad under SimpleAF).
- **Also:** the webcam with `identity=creality` is taken by the KE's camera service too; Tweaks no longer edit the printer's printer.cfg.

## 0.1.8 - 2026-12-04

- **FlashForge Creator 5 and Creator 5 Pro** (new, "untested" in the New printer dialog), contributed by a community member and reviewed: the Ingenic X2600 board and its four controller chips (GD32H737 mainboard, Nations N32G455 eBoard and heater board, N32G430 level board). Made from a printer's own eMMC (a folder of `dd` dumps, or an image) plus the chips' Klipper/Kalico firmware; nothing of FlashForge's is in the packages. It runs OpenCreator (Kalico): homing, the four-tool changer with its docks and tool lock, FlashForge's eddy probes and the bed mesh, tool-offset calibration, heaters, fans, chamber, the accelerometer (input shaping), the door and lid switches, the buzzer, Wi-Fi, the built-in camera (with a Fluidd/Mainsail camera entry), and the screen with touch. How it was reviewed: `docs/creator5-provenance.md`.
- **Snapmaker U1:** its own firmware updater works. A screen-driven update re-flashes the five chips through their ROM update mode and boots the new A/B slot, so the community's Extended Firmware (and back to stock) installs from a USB stick as on a real U1.
- **Skip the first-start pages and calibration** (a tweak, off by default; U1, K1C, K1 SE): a new printer starts at its home screen.
- **Attachments:** bed probes (BLTouch, CR-Touch, inductive, Tap); a virtual webcam (`scribbler attach ID webcam`), its pictures drawn from the 3D view; a BTT Eddy (USB) on an emulated RP2040 running its own Klipper (`scribbler attach ID btt-eddy`). A file that is no disk image (a firmware `.bin`, a `.gcode`) goes onto a USB stick of its own.
- **Speed under a busy computer:** the stall watch tells a stopped chip from a busy computer, and the board's watch counts only real work, so printers no longer sit at "speed 5 %" because the PC is busy. Klipper's homing deadline watch is fairer with several chips (U1 G28 85 s to 71 s). The status bar shows the printer's speed against real time.
- **Fixes:** a running printer is never stopped by a status check; `[heater_generic]` and `[heater_chamber]` heat; an unwired thermistor reads as unplugged, not as a short.
- **Window:** the Klipper log talks to Klipper's own socket from this computer and follows Moonraker when it is up; the job line and web links wait for Moonraker after a slow boot; a switch per controller chip on the Tweaks tab.
- **Simulated controller chips** (experimental): the KE and CR-10 SE, Kalico's load cell probe, input shaping on the K1 family.
- **Recipes:** `sv08-stock`.

## 0.1.7 - 2026-12-03

- **K1 family and Nebula Pad printers: USB at the real boards' speed.** The socket now has a USB 2.0 hub, as the real boards do. Sticks plugged in no longer crash the printer's device handling, and a real USB stick of this computer now reads correctly. `scribbler set ID usb_hub=usb1` gives the old full-speed arrangement.
- **The window's USB tab:** every row says what is being done to it, columns can be resized, a greyed button always says why, and "Allow access..." asks for your password through the desktop's own prompt (Linux) when a device of this computer belongs to root.
- **USB-to-CAN:** `scribbler attach ID usb-can` puts a candleLight-style adapter on a printer whose kernel has gs_usb (the K1 Max and K1C on the CFS-C firmware, the SV08, the Snapmaker U1), with a test peer (`scribbler can`). On the U1, `attach ID can-connector` makes its own CAN connector a bus.
- **A Klipper toolhead board on CAN:** `scribbler attach ID klipper-toolhead`, upstream Klipper on an emulated STM32F103; the printer's Klipper finds it by `canbus_uuid`.
- **USB-serial and USB-CAN adapters are full-speed devices**, as the real chips are.
- **The printer's screen fills the window** by default (View menu for a fixed scale).

## 0.1.6 - 2026-12-03

- **macOS:** printers no longer run slow. The emulators' waits were being stretched by macOS (measured: 82 % of real time when started by the app, far worse from a shell); they now keep real time. Help > "Measure this computer's timing..." shows it on your Mac.
- **Linux AppImage:** the emulators use the package's own libraries. Before, they needed glib, pixman and libslirp from the system and did not start without them.
- **USB sticks:** plug an image file, a folder or a new blank stick into a printer, from the printer window's new USB tab or with `scribbler usb`. This computer's own USB devices can be given to a printer (`scribbler usb ID pc`; Linux only so far).
- **Adapters and filament units on any printer:** `scribbler attach ID usb-rs485`, then `attach ID cfs`: a USB-to-RS485 adapter and a Creality CFS on the printer's USB socket.
- **Snapmaker U1:** build plate, tool heads, docks, filament and mains in the printer window ("At the printer").
- **Simulated controller chips (experimental, off by default):** `scribbler set ID chips=simulated` on a K1C.

## 0.1.5 - 2026-12-03

- **Developer access without building anything:** the packages carry adb daemons for the printers' processors, and the New printer dialog has "Developer access" (adb and a root shell); `scribbler create ... adb=on`.
- **Printers' storage is read and written by scribbler's own ext4 code,** so debugfs is no longer needed; on Windows, developer access works for every printer.
- **Windows**, for printers that ran slow there: the emulators' waits end when asked, Windows 11's throttling is declined, the emulators' TCP lines have no delay, and the window asks for fine timers while a printer's screen is shown. `scribbler timing` measures this computer's waits.
- **Snapmaker U1:** firmware built by others from Snapmaker's (an update file given to `create`, or an update installed on a printer), with a note when a file was not built by Snapmaker; the SSH port; the recipe `u1-extended` (the community's Extended Firmware).
- **Logs:** a switched-off printer's klippy.log (also the U1's) and moonraker.log are read from its storage.
- **Fixes:** the window builds on Windows again; uploads follow a G-code folder that is a link into another partition.

## 0.1.4 - 2026-12-03

- **Snapmaker U1, a printer that works:** made from Snapmaker's update file. Its RK3562 board boots the printer's own system, with its screen and touch, Wi-Fi and adb; its five controller chips (Artery AT32F403A and AT32F415) run their own firmware to Klipper ready; it homes and heats, the carriage fetches and returns its four tool heads from their docks, and the feeders turn. The recipe `u1-stock` takes it through its first-start pages and Device Calibration.
- **Printer sounds:** the window plays the printers' buzzers (a speaker button per printer, Preferences "Printer sounds"); `scribbler sound ID`, `scribbler set ID sound=on|off`.
- **K1 Max:** `network=both`, Ethernet and Wi-Fi at once. The recipe `k1max-cfsc-stock` takes the K1 Max on the CFS-C firmware through its first start.
- **adb:** on the K1 family's CFS-C firmware from the first start, and over a spare serial port on the K3, the SPARKX i8's board and the U1.
- **Creality's LAN service** on the K1 family and Creality OS.
- **Window:** it says so where a printer's screen is not emulated yet, and finds the command line tool from where it is installed; the 3D view shows whole tool heads in docks and tubes that follow.

## 0.1.3 - 2026-12-02

- **macOS:** the package (Apple silicon) is back in tagged releases.
- **K1 family:** its firmware is fetched from Creality; the firmware line and the boot loader can be chosen.
- **Fix:** a first start of the launcher makes the folder for the printers before taking its lock.

## 0.1.2 - 2026-12-02

The first release under the name scribbler, for Linux and Windows (the macOS package was held back while it was fixed).

- **Printers:** Creality's Ender-3 V3 KE, CR-10 SE, K1, K1 Max, K1C (also on the CFS-C firmware line, with its kit), K1 SE, Hi, K2, K2 Pro, K3, SPARKX i7, SPARKX i8 (on the i7's board, and on its own board as far as its interface) and Ender-3 V4, and the Sovol SV08 (with its knob screen, or the optional HDMI touch screen). Each runs its own firmware: the printer's Linux board in QEMU, and its controller chips in emulators of their own, running Klipper.
- **Filament units:** Creality's CFS boxes (also as the K1's upgrade kit), the K3's feed unit, the CFS lite and CFS mini on the i7; spools carry Creality's tags, read by the box's own program.
- **The manager:** a native window to make printers, run them and touch their screens; a 3D view of each printer as itself, with strands in their filament's colour and purges; a Job menu, a G-code line, Console, Shell and adb tabs, and a Files tab; Wi-Fi and Ethernet with the printer's web page forwarded; Mainsail or Fluidd as the printer's web page; a Tweaks tab with fast heating.
- **Time:** when the computer cannot keep up, time slows by itself for the whole printer, and the window explains why on hover.
- **Recipes** take a printer made from your own firmware through its first start, as a golden printer.

## Earlier versions

This project was called nocry-vm until December 2026. Releases made under that name were removed.
