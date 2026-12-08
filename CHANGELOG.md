# Changelog

What changed in each release of scribbler, newest first.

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
