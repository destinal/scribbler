# How faithful is each part of a printer? The four levels

scribbler runs a printer's own software: the vendor's Linux system with its Klipper, Moonraker
and screen program. Around that software, each piece of hardware is reproduced at one of four
levels. Each level trades faithfulness for this computer's processor time. This page explains
what each level is, how each is checked, and how to choose.

| Level | What runs | Faithful to | Cost | How it is checked |
|---|---|---|---|---|
| 1. Emulated | the device's real firmware, on an emulated processor | everything the firmware does | highest | it is the firmware itself |
| 2. Simulated | our engine, speaking Klipper's protocol with the firmware build's own dictionary | what Klipper sees of the chip | about a quarter of level 1 | against level 1 on the same printer |
| 3. Behavioural model | hand-written code that answers the device's bus | the protocol as read from the vendor's programs | lowest | against our reading of those programs (and level 1 where one exists) |
| 4. Shortcut (tweak) | nothing: the work is skipped and its result given | the result only | none | the result recorded at levels 1-3 |

Two things are the same at every level:

- **The printer's main computer is always level 1.** The Linux board (Creality's Ingenic or
  Allwinner board, the Snapmaker U1's, the FlashForge Creator 5's Ingenic X2600) runs the
  vendor's real system image: kernel, Klipper, Moonraker, the screen program, the
  vendor's services. That is the point of scribbler.
- **The physical world is always a model:** motors and belts, the bed and the frame, heaters
  and thermistors, fans, filament, the camera's view. Every level drives the same physical
  models, so a simulated chip moves the same carriage that an emulated one moves.

## 1. Emulated: the real firmware

The device's own firmware binary runs instruction by instruction on an emulated processor
(QEMU), with emulated peripherals: timers, UARTs, SPI, ADCs, GPIO, DMA, USB, CAN.

- **Faithful to:** everything the firmware does, including its timing, its quirks and its
  bugs. A firmware update installs and runs as on the real device, and a vendor's own
  additions (Creality's prtouch, FlashForge's motor commands) work without being modelled.
- **Limits:** it is only as faithful as the peripheral models. A peripheral the firmware
  uses in a way we did not model shows up as a fault in emulation, not on the real device.
- **The debug port's pins** are the debug port's after every reset, as on the chip: PA13,
  PA14, PA15, PB3 and PB4 on a GD32F303 or STM32F103, PA13 and PA14 on a GD32E230. A program
  that uses them as outputs must hand them over first (the F303's AFIO SWJ_CFG; the E230's
  pin modes), or they do not drive - the fan or motor on them does nothing, as on the real
  printer. The chip's log says so ("the program set PB3 as an output, but the pin is still
  the debug port's").
- **Cost:** the most processor time. Controller firmware rarely sleeps, so an emulated chip
  costs time even while the printer is idle. As measured on a SimpleAF K1C, three emulated
  chips take 22-32 % of one core together.
- **Where:** every printer's main computer; every controller chip by default; filament
  units and add-ons that can run their own program (see the table below).

## 2. Simulated: a generic Klipper chip

No firmware runs. Our engine (`qemu/hw/arm/klipper_sim.c.inc`) stands in for a controller
chip running Klipper or Kalico: it speaks Klipper's chip protocol and does what that firmware
does (steps, endstops, ADC reports, PWM, trsync, SPI and UART buses) on the same pins and
physical models as level 1.

- **Tied to the real build:** a simulated chip reads the data dictionary out of the
  printer's own firmware file. It reports that build's commands, constants, buffer sizes
  and version, so Klipper sees the chip it expects. Another build's dictionary can be chosen
  by hand (`hw ID run CHIP simulated dict=FILE`): opt-in, shown in the window and `status`
  ("simulated with the dictionary from FILE"), checked up front for the chip's family (and on
  the Creator 5 and K3 for the board the model is of). FlashForge's own Creator 5 firmware is
  refused: the engine's Creator 5 models are of OpenCreator's Kalico builds, recognised by
  their build constants, so with FlashForge's dictionaries the mainboard's steps would not move
  the axes and the eddy detectors would be missing. A chip whose own program holds no
  dictionary (written only in part: the dictionary sits after the code) is refused at once,
  not at the start.
- **Faithful to:** what Klipper sees of the chip. **Not faithful to:** the firmware's
  internals. Firmware bugs are absent, a firmware update is not installed, and vendor
  additions must be written into the engine and checked. A command the engine has no model
  of stops the chip with an error naming the command; set that chip back to emulated.
- **Cost:** about a quarter of level 1. The same SimpleAF K1C's three chips take 6-9 % of
  one core simulated (6.1 % idle, 9.4 % on the first layer), against 21.6 % and 32.3 %
  emulated. The main computer takes 81-101 % of a core in both cases.
- **How it is checked:** each printer model is proven against level 1 on the same printer:
  homing, moves to the commanded place, probing and a bed mesh, and a print. For example,
  simulated and emulated chips print the same test square to within 0.01 mm. The replay
  tool (`tools/simchip-replay.py`) compares the messages each chip sends.
- **The Snapmaker U1's main chip** (an AT32F403A on the board's UART) keeps its USB port as
  the firmware sets it up: Klipper's USB-to-CAN bridge, which the printer's start script looks
  for and reads the firmware's version from. Frames sent through the bridge are echoed as the
  firmware echoes them. Not modelled: the chip's own node on that CAN bus (nothing on a U1
  talks to it), and what the power-loss watch writes to the chip's flash when the mains
  fail. The first head's accelerometer is the LIS2DW12; Snapmaker's alternative sensor
  (`query_sc7a20`) has no model and stops the head with that name.
- **The K3's mainboard chip** (a GD32H737 that drives X, Y and Z itself with GigaDevice's
  motor library) is simulated as a perfect current loop: each step moves the rotor one
  microstep. Its motors' stall flag, which homes X and Y against the frame, is the
  firmware's measure and threshold, but calculated from the true current and speed
  (current x Km x the shaft's speed, 0 while the frame holds the axis). The firmware has
  its own estimate of the motor's back-EMF (a sliding-mode observer), with its noise and
  lag. **So sensorless homing can be more reliable on the simulated chip than on the
  printer:** a homing that the real printer would get wrong or stop early, the simulated
  chip gets right. The flag's 10 ms filter and the firmware's conditions for publishing it
  are kept. Not modelled, and named where simulated is chosen for a K3: the nozzle offset
  calibration's eddy scans (`eddy_xy_start_scan`, `eddy_xy_stop_line`, `eddy_xy_stop_scan`;
  XYZ_OFFSET_CALC) - **use emulated chips for XYZ offset calibration**; also
  `query_current` and `send_current`, a `mclib_config_stallthrs_add` other than 0,
  `z_align`, `uart`, thermocouples, `spi_shutdown` and `debug_write`. None of these is sent
  in homing, a bed mesh or a print.
- **The K3's tool head chip** (a GD32F303) is modelled from its firmware's own code: its
  LSM6DSOE accelerometer and gyroscope are read through the board's model of the sensor,
  transfer by transfer, and packed as the firmware packs them; the recording of an IMU
  homing (the mainboard's wire low: the sensor's queue held; high: stopped and drained into
  a ring of the last 256 measurements) and `transparent_send` with its sequence number,
  statuses and frame check. Approximations: the firmware's SPI transfers take a fixed
  time a byte (5.14 us read, 5.22 us written, from the emulated chip's own figures), and the
  pin's interrupt writes to the sensor at the edge itself (the firmware 10 us later).
  A word of one kind beyond five before the fifth of the other, which the firmware writes
  past its buffer, is dropped; bytes past that buffer in the last `lsm6dsoe_data` of a
  stream are 0. Neither happens with Klipper's settings. Not modelled, and named where
  simulated is chosen: its software UART (`uart_send`, `config_uart_bus`, ...), `z_align`,
  thermocouples, `spi_shutdown` and `debug_write`; the K3's Klipper sent none of them in
  homing, a bed mesh or a print.
- **Where:** the Hardware dial's "Simulated" switches the chips of proven models
  (`host/core/src/simchips.rs`, `PROVEN`). By hand: `scribbler set ID chips=simulated`, or
  `chip.NAME=simulated` for one chip; any mix runs. It takes effect from the next start.

## 3. Behavioural model: a dedicated model per device

Hand-written code for one particular device answers its bus the way the device's firmware
would. It is written from studying the vendor's programs on both ends: the device's own
firmware and the printer's side that talks to it.

- **Differences from level 2:** there is no generic engine and no firmware dictionary. Each
  model is bespoke and speaks the vendor's own protocol, not Klipper's. Every number not
  read from those programs is marked "chosen" in the code.
- **Faithful to:** the protocol and behaviour as we read them. Usually it is checked only
  against that reading. Where the device also has a level 1 mode, the two can be compared.
- **Cost:** the lowest of the three.
- **Where:** Creality's filament units (the CFS, the CFS lite, the K3's feed unit), the
  closed-loop motor boards and belt modules of the Hi and K2 family, and the attachable
  probes (BLTouch, CR-Touch, Cartographer, Beacon, BTT Eddy Duo), and the QIDI Plus 4's touch
  screen panel. Most units choose their level: `cfs_emulation=model|firmware`,
  `feed_unit_emulation=model|firmware`, `attach ID cfs kind=model|firmware`, or the Plus 4's
  `screen=simulated|emulated`.

## 4. Shortcut: a tweak

The work is not modelled at all. It is skipped, and its result is given as the earlier levels
would have produced it. This is the least faithful level, so every shortcut is a tweak:
visible in the window's Tweaks tab and in `scribbler tweaks ID`, **off unless chosen**,
labelled as less faithful, listed under "Tweaks on" in the status, and switchable for tests.

| Tweak | What it skips | What it gives |
|---|---|---|
| `fast_heat` | waiting for heaters at full power | heating up to 20x faster, the real physics near the target |
| `skip_setup` | the first-start pages and the device calibration | the state they leave, with the calibration values measured on the simulated printer |
| `heat_soak` off | SimpleAF's heat soak | (a SimpleAF setting, live) |
| `usb_composite` (experimental) | the USB hub on the Creator 5's camera port | the camera and the USB socket as one device; about 30 % of a core saved while the camera streams |
| `accel_ideal` | the accelerometers' datasheet noise and zero-g offsets | the model's motion alone, in whole counts within the chip's range |
| `fast_restart` | the 16 s Creality's boot loader in the controller chips waits for a handshake after a reset the chip's own firmware asked for (FIRMWARE_RESTART) | the firmware started at once after such a reset; a real printer waits every time. Power-on and resets from outside are unchanged |
| `browser_live_view` | the network between a browser on this computer and the printer's WebRTC page (port 8000, the T113 printers) | the printer's ICE-TCP candidate forwarded to 127.0.0.1 and named so in its answer, the others left out; the browser's H.264 formats numbered below 96, which crash webrtc_local, left out of its offer (Cameras) |
| `mips_big_tlb` | most TLB refills of the board's Ingenic MIPS processor (X2000E, X2600): its 288-entry TLB | a TLB of 4096 entries, reported in Config1/Config4, which Linux reads at boot; the kernel sees another processor. Programs that touch many pages: 8.6 times; boot, input shaping, prints, the Creator 5's first start: no measurable gain (README) |

Three settings change files on the printer's disk. Each is **off unless chosen**, says so in
its label, names the files in its description, and is listed under "Tweaks on" while on:

| Setting | Printer | Files on the printer's disk |
|---|---|---|
| `skip_setup` | Snapmaker U1; K1C, K1 SE; Ender-3 V3 KE | U1: `/oem/printer_data/config/gui_config.json` and `snapmaker/{extruder_base_position,bed_mesh_default,input_shaper}.json`; K1C, K1 SE, KE: `/usr/data/creality/userdata/config/system_config.json` (and a file system on a blank `/usr/data`). Once, when it is switched on. On the KE scribbler then runs the printer's own Auto Z offset once (a minute or two), which the printer saves in its printer.cfg itself; the mesh is not made (its slicer profile probes one before every print). |
| `keep_machine` | Creator 5 (Pro) | the `MACHINE=` line of `/usr/prog/app_startup.sh` (the file as it was kept as `app_startup.sh.scribbler-orig`). Before each start, where it names another model. |
| `camera_conf` | Creator 5 (Pro) | `/usr/prog/mjpg-streamer` made (empty) and `streamer: ustreamer` in `/usr/data/opencreator/klipper/config/camera.conf`. Before each start, where the eMMC has no FlashForge mjpg_streamer. |

A Creator 5 created before the last two became settings keeps them on (this is recorded in its
settings at its next start, so it is visible) until they are switched off. adb is the one change to the disk that is on by default: every new printer gets it unless created
with `adb=off`, it can only be chosen when the printer is created, and it is listed under "Tweaks
on". It puts nocry-adbd and what starts it at boot on the printer's disk (`/usr/bin/nocry-adbd`
with its own init script on Creality's printers and the U1 - there also Snapmaker's debug
switch `/oem/.debug` -, `/usr/local/sbin/nocry-adbd` with a systemd unit on the SV08 and the QIDI Plus 4); on a Creator 5 that includes one line in
its early hook `/usr/prog/module/driver.sh`, put back before a start where an installer rewrote
the file.

One setting is less faithful **and on by default**, at the owner's choice: `screen_version` on the QIDI Plus 4.
The touch screen is told another version number than the printer's software reports. At its start QIDI's xindi
tells the screen its version (`logo.version.val=101` on the June 2024 image), and QIDI's screen program 2.1.3
(UI 213) shows "UI version doesn't match firmware" unless that is 20103. By default scribbler replaces the number
in that one instruction on the serial line with the number the screen program expects (read from the program),
so no notice shows; nothing on the printer's disk or in xindi changes. `screen_version=off` gives the screen
xindi's own number, as on a real Plus 4 with these versions (the notice shows; it blocks nothing). It is shown in
the Settings page (marked "differs" and counted) and in the New printer dialog.

Apart from these, the shortcuts never touch the emulated printer's own configuration: scribbler keeps the
guest vanilla (it changes nothing on the printer's disk except putting down nocry-adbd), so
people can develop against the real system. A shortcut that would need to run code inside
Klipper is **not** shipped as a tweak for that reason. Instead, the instant input-shaping and
bed-mesh code (`host/core/src/instant/`, with recorded per-model results) is a loadable
component a user loads with their own Klipper hook; `docs/klipper-hooking.md` covers it and
the `scribbler freeze` / `thaw` command that lets an external tool attach to Klipper safely.

## Which level is each part at?

| Part | Level 1 | Level 2 | Level 3 |
|---|---|---|---|
| Main computer (every printer) | always | - | - |
| Controller chips: K1, K1C, K1 SE, K1 Max, the K1C and K1 Max on the CFS-C line, Ender-3 V3 KE, CR-10 SE (and SimpleAF on the K1C), Hi, K2, K2 Pro, Snapmaker U1 (all five chips), Ender-3 V3 SE with SimpleAF | default | proven | - |
| Controller chips: K3 (both chips) | default | can be chosen; homing, a mesh and a print work. The first-start self-check can't finish: the nozzle offset calibration's eddy sensor scans are not modelled | - |
| Controller chips: Ender-5 Max (mainboard and tool head) | default | can be chosen; the self-check and a print work, but in one of three self-checks the bed mesh came out 1.8 to 3.2 mm too high (a lift after a probe's touch was cut short) | - |
| Controller chips: Ender-3 V4, SPARKX i7 / i8 | default | the engine handles them; not yet proven | - |
| Ender-5 Max leveling board (GD32E230 under the bed, four load cells) | with Creality's firmware: - (no program for it is published). Once a firmware has flashed one through its loader (SimpleAF's Kalico build `bed0_110_G21-bed0_105_000.bin`): possible, as for any chip (seen with the recipe e5max-simpleaf: Kalico ready, load cell calibration, G28, PROBE) | with Creality's firmware the only level: speaks by the dictionary of the K1 bed board's build that the printer's update carries | - |
| Controller chips: Sovol SV08, FlashForge Creator 5 | default | in progress | - |
| Klipper CAN toolhead board (STM32F103) | default | in progress | - |
| BTT Eddy (USB, RP2040) | default | planned | - |
| Generic printers' boards: BTT SKR Pico (RP2040; on USB, or on a Raspberry Pi's header UART), the K1 mainboard on its own (GD32F303 behind Creality's loader) | default | the SKR Pico on USB (the engine's RP2040, as the BTT Eddy's) or on a Raspberry Pi's header UART (seen: Klipper ready and a print on a Zero 2 W) | - |
| Wi-Fi chips of the Raspberry Pi 3B (BCM43438) and Zero 2 W (43436P, 43436S) | - | - | only level: the BCM43430 model answers Linux's brcmfmac on the Arasan controller as the chip's firmware would; Bluetooth is not modelled |
| CFS (Hi, K2 family), CFS lite (SPARKX i7), K3 feed unit | `firmware` | - (not Klipper) | `model` |
| CFS mini (SPARKX i7) | only level | - | - |
| Hi / K2 closed-loop motor boards, belt modules | - | - | only level |
| Attachable probes other than the BTT Eddy | - | - | only level |
| Cameras (built in, or attached with `scribbler attach ID webcam`) | - | - | only level: a USB camera (UVC) whose picture is scribbler's drawing of the printer |
| QIDI Plus 4 touch screen (TJC X2 panel) | `screen=emulated`: the panel's firmware runs QIDI's screen program; the most faithful, about one core | - | `screen=simulated`, the default for new printers: our model of the panel runs the screen program, a few per cent of a core; the same screens and replies as the emulated panel in our tests (page and tap tours, a replayed session, a download), its own progress bar while a program downloads |
| Video unit of the X2000E (JPEG decoder, H.264 encoder) | the decoder: the real JPEG decoding | - | the encoder: lossless pictures of its own kind, not the real unit's |

What the simulated machine is made of - which motor is on which pin, where a switch sits, how
big the bed is - comes from the printer's hardware file (`machines/ID/hardware.json`;
[hardware-file.md](hardware-file.md)), at every level. A stock model's template was checked
against the machine that model's own `printer.cfg` describes, and each template keeps the
description it gives as a reference in the tests. A printer of your own is as right as the file
drafted from its `printer.cfg`, which lists what it was unsure of. Only values the firmware sets
itself (microsteps, calibration results, its own thermistor tables) are still taken from
`printer.cfg` at a start.

Level 2 covers only chips running Klipper or Kalico: the engine speaks Klipper's protocol.
Devices with a vendor protocol get a level 3 model instead.

### What the accelerometers ride on

The resonances the emulated accelerometers measure, and so what Klipper's and the vendors'
input shaping find, are the model's (README, "Resonances: what the accelerometers feel").
Its default frequencies are **guesses**, not measurements of any printer:

| Printer | Default frequencies | Status |
|---|---|---|
| every printer with an accelerometer, unless listed below | 52 Hz in X, 43 Hz in Y, damping 0.07, one mode on each axis the sensor feels | guessed (the model as it was before 2026-12-06) |
| FlashForge Creator 5, Creator 5 Pro | 50 Hz in X, 40 Hz in Y (`resonance_hz`) | guessed (marks: "guessed") |

So a self-check's input-shaping result (the SPARKX i7's zv 52.4 / 43.2, the CR-10 SE's mzv
53.4) shows how faithfully the measurement and Klipper's arithmetic run. It says nothing
about that printer's real frame.

Checked on 2026-12-06 on emulated chips: Klipper's own measurement finds the model's frequencies,
on one chip and across two. On the K1C (ADXL345) the PSD peaks at 52.0 Hz in X and 42.9 Hz in
Y. On the Hi, X comes through the tool head's LIS2DW and Y through the bed's, each on its own
chip: 51.7 Hz and 42.9 Hz. A test profile at 48 / 43 / 120 Hz came back from Klipper's raw
recordings, fitted by `tools/resonance-fit.py`, at 47.9 / 42.97 / 119.65 Hz. Klipper's
recommended ei at 52.4 Hz for a 43 Hz mode is its own choice (about 1.22 times the peak), not a
shift. With the shaper Klipper chose, the K1C's residual vibration after moves was 5.2 % of
what it was without one (`tools/shaper-ab.py`, two repeats). The K3's knock homing found every
knock, with the same positions as before the change.

Observed there, not yet explained: the Hi's firmware asks its LIS2DW for 1600 measurements a second.
It reads one per poll, so Klipper gets about 392 a second, and the chip's queue is full about 15
times a second (Klipper's "overflows"). The PSDs still come out right. Klipper's sample times
are then estimates, so the lag it sees between the motors and a sensor on another chip varies
(2.5 to 13 ms, set at 4). Whether a real Hi does the same still needs to be checked against a
real Hi's klippy.log.

A profile measured on a real printer (`tools/resonance-fit.py` on Klipper's raw recordings)
replaces the guess. A user can opt in with `resonance=FILE`. A shipped model gets one only with
its source named, marked "measured". The noise and offsets are the datasheets' figures
(ADXL345, LIS2DW12 AN5038, LSM6DSO), on by default.

### Simulated plastic

`scribbler plastic` (README, "Simulated plastic") shows the part as the resonance model would
print it. The steps, the extruder's steps and their times are the emulated firmware's, exactly.
The swing of the head is the model's, so the ringing on the walls is only as true as the
profile above, and the default profiles are guesses. What it does not simulate yet: the
melt (each bead is a rounded tube as wide as the filament used gives and as tall as the layer,
not a squashed melt), the
nozzle's lag and pressure in the hotend, cooling, sag on overhangs, the motors' own ripple
(VFA) and the belt's teeth. Outer walls are found from the beads' layout, not from the
slicer's comments.

Checked on 2026-12-07 on an emulated K1C (ringing tower, five acceleration bands): the ringing
measured on the walls came out at 43.01 and 51.74 Hz for a profile of 43 and 52 Hz, and
decayed as the profile's damping says (52.5 against 52.9 ms, 43.0 against 43.7 ms). This
checks the chain from the model to the part, not a real printer.

### The chips' boot loaders

A printer's system re-programs its controller chips through a loader in each chip. No
loader's own code is run (none is in any firmware package): each is a level 3 model that
sits in front of the chip, whether the chip itself is emulated or simulated.

| Loader | Where | What it does |
|---|---|---|
| Creality's serial loader (K1 family, Hi, K2, ...) | `chip_loaders.c.inc` (CrLoader), `gd32f303.c`, the machine's `bootloader=on` | the K1 mainboard's loader as disassembled ([gd32-bootloader.md](gd32-bootloader.md)): at every reset a 16 s window for the handshake, then the program by itself; version, page size, a new program written page by page over the old one (`mcu_util -u`, SimpleAF), start with SP + 8 and no reset. The other chips' loaders are taken to be the same, with their own IDs |
| The ROM's USB DFU loader (Snapmaker U1) | `usb_chip_link.c`, played on the board's side | BOOT0 at power-up, DfuSe download |
| The GD32H737's ROM loader on its USART (FlashForge Creator 5 mainboard) | `chip_loaders.c.inc` (RomIsp), `gd32h737.c`, `x2600.c` | BOOT0 and reset from the X2600's pins; the commands of ST's AN3155: erase, write, read back, go |
| FlashForge's boot stage (Creator 5 eBoard, heaterBoard, levelBoard) | `chip_loaders.c.inc` (FfStage), `n32g4xx.c` | "Ready", `A` to start, `C` and frames to take a new application |
| Creality's SD-card loader (Ender-3 V3 SE, C13 mainboard) | `printer_boards.c` (the chip's `"board": "e3v3se"`) | nothing itself: only its hand-over is played (below) |

What a loader writes is kept in the printer's folder (`chip-flash/<chip>.bin`) and is the
chip's program from then on. An emulated chip runs it at once. A simulated chip has no
program to run: it keeps the file, and when it next starts (the loader's jump, a reset) it
uses the new program's dictionary. The U1's chips do the same through the ROM's DFU
loader: the main chip's USB port (Klipper's USB-to-CAN bridge, whose product string names the
firmware's version to Snapmaker's updater) and a tool head's are rebuilt from the new
program. Any other chip on USB or CAN, and a program without a Klipper dictionary, are the
exceptions: the chip carries on as before, its status says a new
program was flashed, and the dictionary is taken at the printer's next whole start. Kalico's
`c5_reset_bootloader` sends a simulated Creator 5 board back to its boot stage as it does an
emulated one, so all four chips can be flashed on a running printer.

**The K1 family's chip supply.** The X2000E switches the supply of the three controller chips
with PB28 and drives the mainboard chip's NRST with PA07 (Creality's mcu_reset.sh, the CFS-C
firmware's check_fw.py at each klippy start). Both pins go to the chips' emulators through the
file `world.lines` (`x2000.c` writes, `gd32f303.c` checks every 20 ms; a shorter pulse is counted,
not missed). PB28 low: the three chips lose power - processor off, pins released, serial line
silent in both directions, RAM lost, flash kept; high: they cold-start, Creality's loader
answering first. PA07 low holds the mainboard chip in reset. Emulated and simulated chips alike.
Inferred, not observed on a board: that PB28 feeds all three chips (check_fw.py expects all three loaders after
one pulse) and that the supply is on while nothing drives PB28. The scripts were read in
1.3.3.5 (K1, K1C, K1 Max), 1.3.3.46 (K1 SE) and the CFS-C X2000E 1.1.0.27 builds (20251225,
20260428, 20260703); the K1 SE's 1.3.3.38, .39 and other 1.3.3.4x builds were not checked. The
model is the board's wiring, not the firmware's, so it is the same for them: whatever those
builds switch reaches the chips only through PB28 and PA07. The chips' options
(supply-net, reset-line) come from the board (boards.json) at every start, so printers created
before this change have them too.
Not modelled in any loader: read or write protection, option bytes, the time erasing and
writing take. `docs/creator5-provenance.md` ("the chips' loaders") has the Creator 5's sources
and which details are our own choices.

**The Ender-3 V3 SE's mainboard (C13)** has a 28 KiB loader of Creality's at the start of its
flash that takes an update from the SD card, and the program at 0x08007000. No copy of that
loader is available, and the printer's firmware carries no program for the chip either: the
program (pellcorp's Kalico for SimpleAF, `e3v3se.bin`) comes from a file the user supplies at
`create`. The emulator puts it at 0x08007000 and copies its stack pointer and entry to the start
of the flash, so the chip starts it after each reset, as the loader does when the card holds no
update. Not run: the loader itself, its check of the card, an update from the card (there is no
card slot), and the brief time it takes. Unlike Creality's other GD32F303 boards this chip is a whole
F303 (`gd32_whole`): Kalico's build (an STM32F103 build) sets the chip's clock itself, and the chip
runs at the 72 MHz it sets (HXTAL 8 MHz, PLL x9; the dictionary's CLOCK_FREQ is 72000000), not at
Creality's 120 MHz.

### A chip that crashes

An emulated chip that locks up - a fault inside its fault handler, or a fault the processor
cannot take - stops as a real Cortex-M does (level 1: the program's own fault), and stays
stopped until it is reset or its power is cycled; a chip whose program or board resets it again
and again keeps doing so. scribbler only watches: once a second it reads what the emulator
reports (`chip-ctl`, and `chip-fault`: the lockup's registers, the vector table, the last
resets and their causes) and explains it - the window's banner, the Chips view, the list, a
report in the printer's folder (README: When a chip crashes). Nothing recovers, resets,
re-flashes or restarts a chip automatically; the explanation is scribbler's, from the registers,
the program's bytes and the chip's flash history, and the report says what it was based on.
Not watched: simulated chips (they run no program of their own) and an RP2040 (its
emulator reports no fault registers). An emulator build from before the fault registers gives
only the PC: the diagnosis says so and relies on the program file alone.

### Faults set on a part

A fault (README: Faults) changes what the physical model gives the chips, at the place a real
fault would: the thermistor's reading at the analogue input (open: the pull-up alone, full
scale; short: near zero; stuck: frozen; off the block: the air beside the block, following it
slowly and cooler), the heater's power in the thermal model (none, a share, or full whatever
the pin says), the end switch's or the probe's line, a driver's DIAG line, the steps a carriage
follows, the filament the extruder moves, and the whole printer's power. So the firmware - level
1 or level 2 alike - finds out by its own checks, and its reaction is its own. Times in the
emulator (now, after a time, at a height, comes and goes) are the printer's own clock, exact;
layer, progress and log triggers are scribbler's, from Moonraker and Klipper's log, about half
a second late at most, and each is written down with how late it was. Not modelled: a fan's
cooling (a stalled fan only stops its speed signal), a filament motion sensor, piezo and pad
probes and probes fitted with `attach`, a thermal fuse (a heater stuck on heats up to where its
losses equal its power), a brown-out (a power cut is clean: the mains signal, the hold-up time,
every emulator stopped at one moment; the storage keeps what reached it, the storage chip's own
write cache is not modelled).

What the firmware does after such a fault is its own, and scribbler keeps it. One example: on a
K1C (firmware 1.3.3.5) with its nozzle heater stuck on during G28, Klipper shuts down at the
nozzle's max_temp while the nozzle probe waits for the nozzle to cool, and then stops responding:
its log, its API and FIRMWARE_RESTART get no further. Without the G28, the same shutdown leaves
Klipper responsive. Switching the printer off and on brings it back.

Cables, networks and storage (the second stage) act where the real fault would, below the
printer's software:
- **A chip's serial line**: in scribbler's relay between the board's UART and the chip, the
  same for emulated and simulated chips. Noise flips one bit of a byte, one byte in N either
  way, at moments drawn from the seed; it does not model a framing error (a byte lost, or one
  more) nor a UART's own error flags. A cut drops every byte; the chip runs on.
- **A chip's USB cable**: the board's USB port goes empty, as when the plug is pulled (the
  host controller sees the device leave and, on return, a new device to enumerate); the chip
  keeps running on its own supply, as a tool head with its own power would. A loose plug does
  this for a moment now and then (on the printer's clock).
- **An adapter** (attach): out of the USB socket, it loses its power and settings; back in,
  it is a new device.
- **Ethernet**: the network chip's link goes down (QEMU's link state; the driver sees the
  PHY's link drop).
- **Wi-Fi**: scribbler's access points go off the air. Each Wi-Fi chip finds out as its real one
  does: the full-MAC chips (BCM43430, AIC8800) report the link lost after 4 s without beacons;
  with the soft-MAC chips (RTL8189FS, RTL8821CU) the driver finds out itself (its beacons and
  probe answers stop), and the access point has forgotten the printer when it returns (data
  from it is answered with a deauthentication, reason 7). Not modelled: a weak signal, a
  network that comes back with another password, roaming.
- **Storage**: a block filter under every drive (`scribbler-faults`) fails reads or writes of
  chosen sectors (the same every time, from the seed), refuses all writes, slows a stick's
  answers, or flips a bit in what is read. With no fault set it passes every request through
  (two checks more per request). An SD card or eMMC reports a failed
  read as "ECC failed" in its status and the host controller as a data CRC error, a failed
  write as "error"; "slow" keeps the card in its programming state after each write (QEMU's card
  answers at once otherwise). The SPI NAND reports an uncorrectable ECC error, a failed program
  or erase in its status. Not modelled: a card that stops answering commands altogether, an
  eMMC's wear-levelling, a stick pulled out mid-write.

### The main computer's boot stage (Creator 5)

The Ingenic X2000 boards (the K1 family, the Ender-3 V3 KE's Nebula Pad) run their whole boot
chain from the boot ROM's hand-over: the SPL and U-Boot on the eMMC, then Linux. The Creator 5's X2600 does not by
default: scribbler plays its SPL's part (`x2600.c`): it reads the `ota` partition's slot,
loads that kernel and gives it the command line, the clocks and the console the SPL would
leave. The setting `spl` chooses:

| `spl` | What starts Linux |
|---|---|
| `played` (the default) | scribbler, doing the SPL's work in its place |
| `run` | the board's boot ROM hands over to the SPL on the eMMC (Ingenic's U-Boot 2013.07 SPL at 0x4400, run from memory at 0x80001000). It sets the PLLs and clocks, reads the SoC id from the efuse, trains the memory, reads `ota` and loads the kernel itself; its lines (`CPM_CPCCR:...`, `SOC: X2600H`, `DDR3: X2600H-DDR3L`) are on the console. A kernel slot it cannot boot stops the start, as on the printer: there is no fallback to the other slot |

`scribbler set ID spl=run`, from the next start (not in the window yet). Linux sees the same
in both: the command line (with the SPL's blanks), the clocks (APLL 1152 MHz, MPLL 1800 MHz,
the memory at 900 MHz, AHB0 360, AHB2 300, APB 150 MHz) and the memory. The efuse, the memory
controller's training and the PLLs respond as the SPL expects: training completes
("trained OK"), it is not skipped. Where the real chip differs, a comment in `x2600.c` notes
it.

**The Creator 5 has 512 MiB**, confirmed from a real Creator 5's /proc/meminfo (owner, 2026-12-05:
MemTotal 483964 kB, HighTotal 262144 kB): 236 MiB low and 256 MiB high at 0x30000000, the
SPL's X2600H-DDR3L set. The efuse's SoC id (the machine's `socid` property) follows the
machine's memory: 0x38200 (an X2600H with DDR3, the SPL's 512 MiB set) with 512 MiB, 0x18000
(an X2600E, its 256 MiB set) with 256 MiB or less.

### The main computer's display (QIDI Plus 4)

scribbler does not model the RK3328's own display hardware (its VOP and HDMI); the Plus 4's
touch screen is a separate panel on a serial line, which is modelled. So the kernel is told
there is no display: at each start, the device tree handed to the kernel has the
`compatible` of `/display-subsystem` taken out, and Linux's rockchip-drm then never starts.
Only that copy, in the printer's folder, is changed; the device tree on the printer's disk
stays as QIDI made it (boards.json `"kernel": {"absent": [...]}`, `extlinux::boot_files`).

Without that, Linux's display driver tried to bind the missing hardware, failed (the VOP's
power domain never answers), and kept a freed device. At every reboot and power-off the
kernel then crashed in `rockchip_drm_platform_shutdown` and stopped there, so the printer
never came back. A real board binds its display and doesn't crash. The difference shows only
in the kernel log, which has no `rockchip-drm` errors at boot, and in `/sys/class/drm`,
which has no card.

### Restarting and switching off from inside

A printer restarts or switches itself off the way its board does: the same register writes end
the same way.

- **Allwinner T113 (Hi, Ender-3 V4, K2, K2 Pro, K3, SPARKX i7 and i8):** a reboot from inside
  (`reboot`, Creality's `sync && reboot -f` after an update or a factory reset) goes through
  PSCI to the secure firmware, OP-TEE, which restarts the chip with its secure watchdog in the
  CPUS domain (0x07020800). That register block isn't in the public manual: scribbler resets
  the board on exactly the sequence OP-TEE writes (the control register 0x203, then a restart
  with the key 0x0d14). Mainline Linux takes the same route, as its device tree leaves the timer
  block's watchdog to the firmware. That watchdog (0x020500a0) is modelled as the manual has it:
  Creality's kernel arms it for 16 s and its procd feeds it every 5 s, and a printer that stops
  feeding it is reset when those 16 s run out. The RTC keeps its time and registers through a
  reset, as on the chip. Moonraker's `/machine/reboot` fails on these printers' stock firmware
  (it runs `sudo shutdown -r now`, and the image has no sudo), as it does on a real one.
- **Ingenic X2000E (K1 family with both firmware lines, Ender-3 V3 KE, CR-10 SE, Ender-5 Max,
  Ender-3 V3 SE):** a power-off from inside (`poweroff`, or anything else that ends in the
  kernel's power-off) ends in the RTC's power-down bit (HCR.PD), because Ingenic's RTC driver
  is the device tree's system power controller. The board's power then goes, and the printer
  is off as after `scribbler stop`. A real board comes on again only by its wake-up pin or the
  RTC's alarm; neither is modelled.
- **Ingenic X2600 (Creator 5 family):** neither FlashForge's nor OpenCreator's device tree has
  an RTC or any other power controller, so Linux can't switch the board off: `poweroff` ends in
  "reboot: System halted", and the board stays on with its processor stopped. That is what
  scribbler shows: the printer stays "running". What FlashForge's "Auto Power Off" switches on
  a real board is not known.
- **Allwinner H616 (SV08, generic printer on a BTT CB1):** a shutdown goes through PSCI to
  TF-A, which powers the processor cores off and writes nothing to the AXP1530 power chip.
  Neither device tree makes that chip the system power controller, so the board stays powered
  until its switch is turned off. So the printer stays "running" with its board halted, as a real one does.

### Resuming after a power cut

When the power goes, the head stays where it was: the next start begins where the last run's
motion record left it (`head-place.json` in the printer's folder), not back at the start
position. The Z steps come back exactly. On a K1C cut mid-layer, the nozzle was 1.06875 mm
above the bed before the cut and 1.06875 mm after the restart, and Creality's 3 mm lift
(`FORCE_MOVE`) took it to 4.06875 mm.

**A K1-family or KE resume prints higher than it should, by the bed mesh's height at the spot
where the head was cut off. Real printers do the same.** Creality's `CX_RESTORE_GCODE_STATE`
(`gcode_move.py`, seen on firmware 1.3.3.46) homes X and Y, which lifts Z by 3 mm
because Z isn't homed, and loads the default mesh. It then declares the toolhead's raw Z to be
the saved G-code Z plus `variable_safe_z` (3 mm), with no mesh correction. But while printing,
the toolhead had been at the G-code Z *plus* the mesh correction. The move back down goes
through the mesh again, so the correction is added a second time. Here is a K1C cut during the
layer at G-code Z 1.0, with stock Klipper. Its saved mesh averaged 0.070 mm, and upstream
Klipper's ZMesh gives 0.0600 at the cut point (107.6, 101.9) and 0.0621 at the resume point
(118.6, 118.6):

| Step | Klipper's raw Z | True Z |
|---|---|---|
| Printing the layer at G-code 1.0 | 1.0600 (1.0 + mesh) | 1.06875 |
| After the restart (Z unhomed) | 0 | 1.06875 |
| After `G28 X Y` (its `FORCE_MOVE` +3) | 0 | 4.06875 |
| `toolhead.set_position` | 4.0 (1.0 + 3) | 4.06875 |
| Moved down to G-code Z 1.0 | 1.0621 (1.0 + mesh) | 1.1309 |

What's left of that layer is laid at 1.130 instead of 1.069, and the next layer at 1.330
instead of 1.269: 0.061 mm high, which is the mesh at the cut point to within one microstep
(0.00078 mm). microklippy runs the same arithmetic and lands at the same +0.0625. A negative
mesh value would push the nozzle into the part instead. Above `fade_end` (50 mm on the K1C)
the error is the mesh's fade target, which defaults to its average. The KE's restore has the
same steps, plus its timelapse move (`z_toolhead_moved`). A simulated KE's mesh is flat, so
the error doesn't show there.

Not modelled: the steppers' phase when the power comes back. A TMC2209 that loses its supply
starts again from its reset microstep position. The first time Klipper enables the motor, the
rotor turns to the nearest position for that phase, which can be up to two full steps (half an
electrical cycle) either way. On the K1C's Z (8 mm lead, 64:20 gearing, 200 steps) a full
step is 0.0125 mm, so a real bed can come back up to ±0.025 mm off. With the motor off, a
loaded rotor may also settle into its nearest detent, up to ±0.00625 mm away. scribbler's
drivers have no phase: their MSCNT always reads 0, and the head comes back to the exact
microstep. X and Y are homed again by the resume, so only Z matters here. One more small
difference: the motion record keeps three decimals and the start truncates to whole
microsteps, so a Z that falls between two printed values can come back one microstep
(0.00078 mm on the K1C) lower.

### The configuration memory (Ingenic X2000E and Allwinner T113 printers)

The K1 family's and the Nebula Pad's BL24C16 (2 KB on I2C2), and the T113 boards' BL24C16F
(the Hi, the Ender-3 V4, the K2 family and the K3 on I2C1, the SPARKX i7 and i8 on I2C3), are
kept in the printer's folder (`eeprom.bin`) and written back at the end of each of the system's
writes, as the chip commits a page. A power cut at any moment keeps what the real chip would
keep. Creality's Klipper keeps its power-loss record there: the job's file position, saved
every few seconds during a print. After a power cut the screen offers to resume, and the job
goes on from that position. A new printer's memory is erased, as a new chip's is. (On the T113
printers Klipper writes the record only once the screen's power-loss recovery is switched on;
it is off on a new Hi.)

### The T113 board's storage controllers, DMA and temperature

- **SD/MMC controllers:** the T113's take the addresses in their DMA descriptors in 32-bit
  words, and a command the card doesn't answer raises "command done" with its timeout; the
  model does both, so a mainline kernel works with the D1/T113 settings (`sun20i-d1-mmc`,
  `sun20i-d1-emmc`). Allwinner's own driver and Creality's U-Boot read the version register to
  choose the addressing: it reads V5.3 on the SD and SDIO controllers and V4.5.2 on the eMMC's,
  the lowest versions with word addresses. The chip's manual doesn't give the real values, and
  the eMMC controller's later extras (its own CMD23, the crypto engine) aren't modelled.
- **DMA controller:** present on every T113 board, as on the chip, not only on those that start
  from SPI-NAND. Only the SPI-NAND controller's request line moves data; a channel on another
  device's line waits, as when the request never comes.
- **Thermal sensor:** measures as the manual describes (period, data, calibration, alarm and
  shutdown thresholds, interrupts). The temperature follows the emulated cores' load: about
  42 °C idle, up to 62 °C with both cores busy, changing over half a minute or so. It stays
  below the 70 °C at which Creality's device trees start to slow the processor. It is the
  emulated load, not your computer's, and an emulated core is busier than a real one, so it
  reads on the warm side.

### The screen's backlight (Allwinner T113 printers)

The Hi, the Ender-3 V4 and the K2 family dim their screen with a PWM channel and switch it off
with a pin, as the boards are wired: channel 5 and PF0 (on the K2 family the light is on
while the channel's line is low). The window shows the picture as bright as the channel's duty,
and black while the pin is off. So the screen's brightness setting, Creality's
`brightness.sh`, and the screen going to sleep after its idle time show in the window as on the
printer (the stock Hi and K2 set 60 %, so their window is dimmer than before). Scaling the
picture stands in for the panel's light. The K3 and the SPARKX boards (other channels and
pins) aren't modelled yet: their window is always lit.

### Cameras

A printer whose real model has a camera has it fitted when it is made: a part of its hardware file
(`camera/uvc`; `scribbler hw ID disable cam` takes it out, as any part). It is a USB camera of
the UVC class in the place on the printer's USB where the real one is, and it answers what the
maker's software asks of it (Creality's camera module: its firmware string; FlashForge's: its
name and USB id). Its picture is the 3D view's drawing of the printer, from where the camera sits,
and only while something reads it. Pulling its plug is a fault like any cable's (`fault ID set
cam_camera=pulled`): the system loses the video device, and the maker's software reacts as it does
to a real one.

- **The K1C and K1 Max** (both firmware lines): Creality's cam_app decodes the camera's MJPEG with
  the X2000E's video unit and encodes H.264 with it for the live view in Creality's apps, the
  timelapse and the AI. The decoder is the real JPEG decoding. The encoder is not the real unit's:
  its IDR pictures are Intra 16x16 with their residual (a picture like a real encoder's), and
  its P pictures send the macroblocks that changed as raw samples and skip the rest. Any H.264
  decoder reads them; the bit rate is higher than the real unit's while something moves. The unit
  works beside the processors, as the real one does: a picture is done on a thread of the
  emulator's own while the guest runs on, and its interrupt comes when that is finished and not
  before the real unit's time (a 720p JPEG picture about 5 ms, an H.264 one about 8 ms).
- **The Creality T113 printers**: their cam_app takes the camera's own H.264, so their camera sends it
  (UVC's frame-based format). It is not a real camera's encoder, which searches for motion: each
  changed macroblock is coded again as Intra 16x16 with its residual (QP 28, Baseline, CAVLC) and
  the rest skipped. An IDR picture is about 40 kB at 1280x720 (a K2's chamber; a real camera's
  are some tens of kB), at most 120 kB, and a P picture while things move at most 40 kB (what does
  not fit waits for the next picture): some 150 kbit/s while a K2 prints, and a 50-layer
  timelapse of 1.6 MB rather than 61 MB. The K1's video unit codes its IDR pictures the same way
  at the QP its driver asks for (11-43 kB seen), so its timelapse was already of a real size.
  The K2's and K3's chamber camera is on the OTG port (bus 3 on the K2, as its hotplug script
  wants), and on the Hi and Ender-3 V4 the camera has power while PG18 says so, as the firmware
  switches it. The K2's OTG port becomes a host only on a rising edge of PG7, its ID and VBUS
  line: the kernel arms that pin's interrupt 3 s after the port's driver starts, and then a high
  PG7 means host, a low one device (or the role is forced by reading the port's usb_host file,
  which master-server does only at a first start, before the camera's maker is known, or for one
  maker's camera, CCX2F3299). So on a real K2, PG7 must rise after the kernel is up. What raises
  it there is not known; in scribbler the K2's camera gets its 5 V when usb_host_5v.sh switches
  the USB power on at boot (PG18 driven low, about 13 s in) and PG7 follows it, so the port is a
  host and the camera found at every start (`power` PG18:driven-low:PG7).
- **The K3's "graphic cut"** is not modelled. When its camera offers 1920x1080, 25_AppMultiMedia
  takes the `crop` of its factory configuration (left 220, top 0, 1600 x 1080) and runs
  `cam_util set_cut_param 1020 540 1600 1080` (the middle of the window and its size), which
  cam_util sends as an 8-byte SET_CUR to selector 2 of the camera's extension unit. Our camera
  answers to the K1 module's name (JHTG-66K1) and stalls that request, so the K3 logs "set
  graphic_cut_param error: -1" and streams the whole picture; the failure stops nothing. A
  faithful answer would need the K3's own module: the image carries no camera firmware or maker
  name for it (cam_util knows about thirty), and what a module does with the window (crop and
  scale back to 1920 x 1080, or send 1600 x 1080) is in the module's firmware, not the printer's.
  The K2's auto_uvc.sh asks for a cut only from two makers' modules (CCX1F4013, CCX2F4013), so it
  never asks ours.
- **The Sovol SV08 and the QIDI Plus 4**: a plain UVC camera (their real modules' ids are not known);
  crowsnest (SV08) and webcamd (Plus 4) stream it.
- **WebRTC in a browser on this computer: only with a tweak.** The T113 printers' own live view
  page (webrtc_local's "Video On Demand" on port 8000, forwarded with `ports=8000`) loads, and
  the printer answers the browser's offer, but by default no picture ever comes. WebRTC sends its
  video over a path the two ends find for themselves (ICE), and in the emulator's user network
  there is none. The printer offers only its own addresses, 10.0.3.15 (and 10.0.2.15 with adb), on
  ports it picks at random for each call; those addresses exist only inside the emulator, so
  nothing on this computer can reach them, and a port forward can't be set up ahead of time. The
  other way round, the printer trying the browser's addresses, is stopped by `outside=off`: QEMU's
  user network (libslirp with `restrict=on`) drops every UDP packet the printer sends, replies to a
  forwarded port included. With `outside=on` it could only work with a browser that shows its real
  addresses: Chrome hides them behind random `.local` names unless the page has camera permission,
  and the printer's ICE library (libnice) can't resolve those. On a real network the browser
  reaches the printer's own address directly, which is why it works there.

  `browser_live_view=on` (the tweak "Live view in your browser", off unless chosen) makes it work,
  with `outside=off` or on. scribbler serves the page's port itself and passes the HTTP through,
  changing two things in each call. In the printer's answer, its ICE-TCP candidate (`TCP ...
  tcptype passive`) is forwarded to a port on 127.0.0.1 as the call is answered (QEMU's
  `hostfwd_add`), the answer names that address and port, and the candidates nothing here can reach
  are left out; the browser connects over TCP, so no UDP is needed. In the browser's offer, H.264
  payload types below 96 are left out: webrtc_local takes the offer's last H.264 format, and its
  RTP library treats a number below 96 as one of RFC 3551's fixed types, finds no packetizer, and
  crashes on a null pointer as the call starts (procd restarts it). Current Chrome numbers its last
  H.264 format 39 (H.264 4d001f, packetization mode 0), so the same firmware on a real printer
  crashes the same way with this Chrome; that is the firmware's own bug, and with the tweak off it
  shows here too. Neither change happens on a real network. Measured on an Ender-3 V4: headless
  Chrome shows the camera's 1280 x 720 picture, about 15 frames a second, with `outside=off` and
  `outside=on`. The page itself waits for the browser's ICE gathering to finish before it calls,
  about 40 s with the Google STUN server it names. The pages that show MJPEG (mjpg_streamer,
  ustreamer, crowsnest; Fluidd and Mainsail, the K1's port 8080) work without it, as they use
  plain HTTP.
- **The places** of the cameras are measured where a picture of the real printer was found
  (the Creator 5); the others are guesses, said in `scribbler attach ID`.

### OpenAMS: a Cortex Bridge and its AMS units

The bridge is OpenAMS's lab firmware as its own software sees it (runtime mux v4, one Klipper MCU
per AMS speaking contract C1); the AMS units are models, not Bambu's firmware. The dictionaries are
our own, built from C1. What the model does and what was chosen:
- **The path (chosen lengths):** 1000 mm of tube from each AMS to a splitter, 150 mm on to Bambu's
  buffer, 450 mm from it to the head; 25 mm on to the gears, a cutter blade 10 mm above them, 65 mm
  from the gears to the nozzle. The buffer's slider has 20 mm of travel and rests at its middle; its
  reading goes to the bridge, which relays it to every AMS (OpenAMS's `[fps] source_oams:`). OpenAMS's
  own calibration measures this path as 1633 mm (1862 clicks). One filament at a time past the
  splitter: another AMS's stops there, and its load ends stalled.
- **Speeds (chosen):** 250 mm/s at full speed, 30 mm/s once the buffer starts to compress, 250 mm/s
  back; a load stands with the buffer 90 % compressed until the host confirms the arrival. The
  follower keeps the buffer at its middle. Stalls are seen after 2 s; a load that stands 10 s
  without the arrival ends with ARRIVAL_ACK_TIMEOUT.
- **Spools:** 330 m each (a 1 kg spool of 1.75 mm PLA); what leaves the AMS comes off it, and a
  spool that runs out releases its end, which the extruder draws through the tube. Once that end is
  past the AMS's hub, the AMS can load another bay behind it. Its hub sensor clears then, as OpenAMS's
  run-out watch expects (it stops the follower and coasts the rest out); a follower the host leaves
  on is reported starved (`follower_starved`) only 200 mm later (chosen). OpenAMS's own "not
  feeding" guard (added 2026-12-03) pauses during that coast, because the encoder no longer moves:
  RESUME goes on, and the next bay of the group is loaded.
- **A cable pulled, the 24 V off:** the AMS is reported unreachable (`ams_link_status`), its
  operation in flight fails and nothing moves; its Klipper session goes on, since the virtual MCU
  is the bridge's.
- **The air and the dryers (first-order models, chosen constants):** 70 C above the room at full
  power, five minutes to most of it; the vents open near the target and close for the sealed
  cooldown; the air dries towards 2 g/m3 while the vents are open and the room's moisture comes back
  over hours. Faults are the person's (`amsN_heater=overheat`, `amsN_fan=stalled`); a door open
  withholds the heat. A dry outlives a Klipper restart and a restart of the printer.
- **Kept over a restart:** where each filament is (also a run-out end in the tube), what is left on
  each spool, the buffer, the air and a dry in progress (the machine's `openams-state.txt`).
- **Parts of the hardware file:** the bridge, Bambu's buffer, the splitter and each AMS are parts
  (`hw ID add-kit openams/cortex-bridge`), the chain is their cables (the buffer's AMS port, then
  each AMS's OUT port), and the tube lengths are theirs to set. Each AMS's serial number is made up
  in the shape of the model's and written into its part when it is added; its uid (/dev/oams/<uid>)
  follows from it, so re-plugging or renaming keeps oams.cfg working.
- **Plugged in while the printer runs:** the bridge itself, and AMS units added to or taken from the
  end of the chain, as on a real printer (the roster changes, OpenAMS's relay makes or drops the
  port). A unit whose filament is out of it, towards the head, is not taken away live (unload it
  first). A new order of the chain, and changed tube lengths, take effect at the next start.
- **The cutter lever's place** on the generic printer is a guess (struck along -X at the left edge,
  Y 180 to 200); set the real one, and give OpenAMS the same numbers in oams.cfg.
- **Not offered** on printers whose kernel has no CDC-ACM driver (the T113 printers), or whose system
  has no systemd for OpenAMS's relay (the K1 family, the U1, the Creator 5): refused with that
  reason. Only the generic Raspberry Pi 3 printer for now.

### The filament path from an attached box

`scribbler attach ID cfs feeds=t0 [tube=MM]` routes an attached CFS's outlet to one of the
printer's heads, on a printer without boxes of its own (the U1's four heads, or a printer's
single head). This is the arrangement the person chose, not a shortcut: the filament travels.
The box's hub motor pushes it along the tube at the box's speed, and the head's own filament
sensor trips when the tip reaches it. The head's extruder moves it only once it is in the
gears. A retract pulls it back out of the gears, and the box reels it in. Boxes routed to one
head meet at a joiner 150 mm before the head: a second filament stops there (its box's buffer
fills, and the feed ends as blocked) until the first has been pulled back past it. A spool that
runs out releases its filament's end. The extruder then draws the rest through, and the head's
sensor clears when the end passes it.

What was chosen or left out:
- **Lengths (chosen, not measured):** the tube is 1500 mm on the U1 and 1100 mm elsewhere,
  overridable with `tube=`. The model's own numbers also apply: 25 mm from the switch to the
  gears, 65 mm from the gears to the nozzle, 150 mm for the joiner, 200 mm from a slot's inlet
  to the hub, 30 mm of buffer, and 100 mm/s at the hub. What is printed leaves the path at the
  nozzle, so the filament's end stays there: a retract of 65 mm takes it out of the gears.
- **The filament is rigid:** it does not stretch, kink or buckle. The tube has no friction, and
  nothing jams in it on its own (`control cfs1a=jam` jams a slot in the box; `control cfs1a=clog`
  blocks it 10 mm past the head's sensor, before the gears, so the box's buffer fills against it).
- **Tip forming is not modelled:** a filament end has no shape, so there is no stringing and no
  tip that fails to form. On unload, the retract simply takes the filament out of the gears.
- **A cutter on this path, where the head has one:** a struck cutter lever on the head (the hardware
  file's `filament/struck-lever`, struck along any axis) cuts the fed filament each time the head
  pushes it home: the front piece stays in the hot end. Head 0 only (a printer without a nozzle
  changer). A head without a filament switch has nothing that trips on the printer's side. Only the
  box senses where its filament is (its buffer fills against gears that do not turn).
- **A head's sensor follows its box:** once a box is routed to a head, that head's filament
  sensor shows only the box's filament. Filament already in the head (put in by hand, or saved in
  a snapshot) counts as removed. A person would unload the head before connecting the tube.
- **The U1's own feeders:** the U1's rear feeder (its wheels' sensor and motor) is not on the
  box's path. Its wheels still turn with the head's extruder, as before. The joiner and the
  feeder are not drawn in the view.
- **Not modelled:** a firmware box joined with another box into one head: one model has to see both
  filaments, so joining is allowed only for model boxes on one bus. A filament piece left in the
  tube after a run-out is not kept over a restart.

### A buffer in the tube (AFC's external buffer)

`scribbler attach ID buffer on=t0 advance=PIN trailing=PIN` (or `fps=PIN`) puts a buffer into the
tube of a head an attached box feeds. It is meant for AFC's `pin_tool_start: buffer` on a printer
whose head has no sensor before its gears. With filament through it, the buffer takes up the
difference between what the box's hub pushes and what the extruder draws. It is compressed when
the hub pushes against gears that do not turn, and stretched when the extruder pulls. Its two
switches close to ground: advance when it is compressed, trailing when it is stretched. A pressure
sensor instead gives how far it is compressed as a voltage on a converter input.

What was chosen or left out:
- **Who takes the slack first (chosen):** the buffer in the tube takes up the difference before the
  box's own buffer does. Real springs share it by their stiffness, which is unknown here. So in
  a print the buffer in the tube swings over its whole travel, and the box's own buffer gives only
  while the buffer in the tube is stretched.
- **Numbers (chosen):** 40 mm of travel (about a Turtleneck's; `travel=` sets it), placed 100 mm
  before the head. Its switches close within 2 mm of either end. It rests at the middle when no
  filament goes through it, and after a restart.
- **Ideal parts:** the switches do not bounce. The sensor's output is linear and has no noise.
- **Only with our model of the box:** a box that runs its own program does not report where its
  filament is in the tube, so a buffer cannot sit in the tube of a head such a box feeds.

### Tool holders and the hand on the carriage (Creator 5, Snapmaker U1)

A Creator 5's four tool holders are bolted to the frame. Where each one is belongs to the hardware
(the hardware file's `mechanics.changer.docks[].at`; `scribbler hw ID holder N X Y` moves one, as a
bracket replaced or bumped would). Where the firmware believes each holder is belongs to the
firmware: printer.cfg's `[creator5_toolchanger] tN_dock_x/y`, or what its holder calibration
saved. The two can differ, and then the simulated printer does what a real one would:

- **A head in its holder is an obstacle.** The empty carriage cannot pass through it: its face stops
  where it meets the head. The belt's give lets it go a little further, then the motor loses
  steps. A holder believed too far in X therefore costs steps; one believed short leaves the grab
  switch open; one believed more than 1 mm off its line in Y makes the lock miss the head.
- **The switches follow the true place.** Each holder's "head in holder" switch and the carriage's
  grab switch close only where the carriage really is against the head.
- **A hand on the carriage.** OpenCreator's `EXTRUDER_POSITION_CALIBRATE` turns the X and Y motors
  off and asks for the carriage to be pushed by hand into a holder. `control ID hand=holder1` does
  that (to the holder's line, then in until it stops), `hand=X/Y` pushes it to a place and
  `hand=off` lets go. The printer window's "Carriage by hand" does the same, and shows the
  holders, their switches and the firmware's request. A hand is refused while the motors hold.
  It lets go by itself when they come on. Each motor then pulls its rotor to the nearest place its
  field holds it (the field repeats every four full steps, so up to two full steps away), as a
  real stepper does. The carriage moves by that much before the firmware measures, so a
  calibration done by hand finds the holder a little off, as on a real printer.
- **The Hardware page** shows each holder beside the firmware's belief, and what a pickup there will
  do. `hw ID` says the same in lines, and the config check gives it as a note.

A Snapmaker U1 docks its heads the other way round: the carriage goes into the dock. A carriage
more than 1 mm off a dock's X is blocked by the dock: the move stops at the dock's front. With a head
on it, it has room in front of that head's own empty dock, where the printer cleans the nozzle (5 mm
wide, up to 6 mm before the dock's depth; from the printer's macros, 0.7 mm to spare). The
printer window's "Look closely" shows the carriage's pin against the head's socket while the
carriage is near a dock, as a person bends down to look during the screen's dock adjustment.

What is chosen or left out:
- **Numbers (chosen):** a holder's head is 20 mm wide; the grab switch closes within 0.3 mm of the
  head; the lock takes a head within 1 mm of its line; the hand pushes at 150 mm/s. These are the
  simulator's constants, not figures of the hardware file.
- **The U1 by hand:** not modelled. A hand on a U1's carriage is refused. A carriage that goes
  into a dock not deep enough, so that the head falls, is not modelled either.
- **Friction and force:** none. A hand goes where it is pushed until something stops it.

## Time on a busy computer

A printer is several emulators (its main computer and each emulated chip) whose clocks must
agree, as the real parts' do. Their clocks follow this computer's, slowed by one shared factor
(1.00: real time). The factor rises only to make up for what this computer withholds or for a
deadline about to be missed, and drops back automatically; the timing view and `scribbler status`
(`slow`, `slow_for`) show how much and why. Each rule can be switched off for a test by setting
its variable in the environment `scribbler start` runs in:

| Rule | Slows time when | Shown as | Off with |
|---|---|---|---|
| A chip behind | a chip's emulator has fallen behind the clock (most often for a computer busy with other work) | "a chip fell behind" | - |
| A chip stalled | a chip's emulator has not run at all for 8 ms past what this computer does to all of them | "keeping chips in sync" | `SCRIBBLER_STALL_WATCH=0` |
| The main computer stalled | the main computer's emulator has not run at all for 8 ms (the same watch, by the chips) | "keeping chips in sync" | `SCRIBBLER_STALL_BOARD=0` |
| The main computer short of this computer | Klipper runs, the main computer's processors have worked flat out for a second, and this computer gave them less than 90 % of what they would take: by what they lacked, no more | "your computer is busy" | `SCRIBBLER_BOARD_BOUND=0` |
| The main computer busy | the chips find Klipper late (a timed command with less than 60 ms to spare, a homing's renewal late, or - outside a homing or probe - the queued moves reaching less than 0.5 s ahead; with a simulated chip's accelerometer measuring, also Klipper's look at its measurements, due every 0.1 s, coming more than 0.2 s after the last) and its busiest processor is flat out; a program busy on one core while Klipper keeps its lead is not slowed for | "printer's computer busy" | - |
| Klipper's deadlines | a homing's or probe's deadline between chips is near | "keeping chips in sync" | - |
| An accelerometer read too slowly by the main computer | an accelerometer on the main computer's own SPI is measuring and its queue keeps filling, because the emulated computer reads it more slowly than the real one (the Nebula Pad works that bus by hand, bit by bit): 5 % slower each millisecond while 20 or more measurements wait, 2 % faster after 10 ms with 8 or fewer | "printer's computer busy" | `SCRIBBLER_HOST_ACCEL_PACE=0` |
| Klipper's moves running out | a chip's queued moves reach less than 0.5 s ahead while the main computer's busiest processor is flat out, and either the motor is still at speed at the end of them or an accelerometer is measuring (a resonance test stops the motor every half-swing): the less is left, the slower | "keeping chips in sync" | `SCRIBBLER_REACH_GUARD=0` |

`SCRIBBLER_LAG_SLOW` (default 20) is the most any rule slows by (1: no slowing at all). None of these makes the
emulated main computer as fast as the real one: on a computer with room, a main computer that
computes flat out is not slowed, and its programs then take longer than on the printer (how
much longer was not measured: there is no real printer here).

## Choosing

- **Testing firmware, an update, or a fault on the real device:** level 1 for the parts
  involved. Hardware dial: "Emulated".
- **Using a printer day to day, or running many printers on one computer:** level 2 chips
  where proven. Hardware dial: "Simulated". The Plus 4's touch screen simulated (the default
  for new printers).
- **Testing the Plus 4's screen program or its panel firmware:** `screen=emulated`.
- **Long test runs where heating, meshing or calibration is not under test:** level 4
  tweaks. Print dial: "Fast". Say which tweaks were on when reporting a result.
- **Testing what a tweak skips** (heating, probing, meshing, calibration, the first start):
  that tweak off.

The dials are presets for these settings: `print=accurate|balanced|fast` and
`hardware=emulated|mixed|simulated`. A dial reads "custom" once its settings are changed
one by one.
