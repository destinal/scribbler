//! scribbler from the command line. `run` is what a started printer is: it keeps the printer's
//! emulators together until the board is switched off (the window starts printers this way).

use anyhow::{bail, Result};
use scribbler_core::machine::{self, Machine};
use std::path::Path;

mod attach;
mod board;
mod can;
mod chips;
mod chipsview;
mod console;
mod faults;
mod files;
mod hw;
mod hwimport;
mod jobs;
mod recipes;
mod setup;
mod tweaks;
mod usb;

const USAGE: &str = "usage: scribbler <command>
  version                            this program's version (also --version, -V)
  list                               the printers; a running one with a crashed chip (locked up, or resetting over and over) is
                                     marked after its name: \"! chip \"mcu\" crashed: partly written program\"
  doctor [--json] [--quick] [--model M] [--offline]
                                     checks your computer before a first printer: processor, memory, free disk space
                                     in the printers folder, the emulators, timing (a 15 s test; --quick skips it), the
                                     internet (one HEAD request to each server the printers' firmware comes from;
                                     --offline skips it), USB access and, depending on the system, antivirus or
                                     quarantine. Nothing is changed. --model: checks for that printer's disk, memory and
                                     emulator. Saved in <work>/host-check.json. Exits 0 if ready, 1 on a warning, 2 on a
                                     problem that stops printers
  fetch MODEL [--dry-run]            downloads the files a printer of MODEL is created from (what create would
                                     download): the maker's update and, for the Ingenic printers, the family's factory
                                     package, each shown with its source, size and how it's verified. An interrupted
                                     download resumes where it left off (also in create). Proxy: HTTPS_PROXY or ALL_PROXY
                                     (NO_PROXY: hosts to reach directly)
  setup [MODEL] [--golden|--plain] [--name N] [--yes] [--no-speedups]
                                     all the steps to a first printer, asking for anything not given: checks your
                                     computer (doctor --quick), picks the printer, downloads its firmware (fetch),
                                     builds its golden printer with the model's recipe (golden make; --plain skips it
                                     and the printer starts at its first-run setup screens), then creates a printer from
                                     it named N (\"My <model>\"). --yes asks nothing. Prints the equivalent commands at
                                     the end
  models [--all]                     the printer models you can create that have been tested; --all: also the
                                     untested ones, and those the emulator cannot run yet, with the reason
  os MODEL [--json]                  the operating systems a new printer of MODEL can have, the default marked: the
                                     maker's versions on this computer (or the one create downloads), the printer's
                                     other firmware lines, other systems. create's os=ID picks one
  create NAME MODEL [IMAGE] [os=ID] [boot=factory|nocryboot] [shell=on] [adb=off|ADBD] [without=LINK,LINK...] [chips=DIR] [print=P] [hardware=H] [run=R [--unproven]] [skip_setup=on] [screen=simulated|emulated|off] [screen_version=N|off]
                                     create a printer (from MODEL's firmware, or from a copy of the eMMC image IMAGE).
                                     os=ID: its operating system, one of `os MODEL` (the id, or just the version when
                                     only one has it); without it, the default (marked there), as before. A system
                                     of another firmware line makes the printer that line's model.
                                     run=simulated|emulated|mixed: how its controller chips run (simulated on a model
                                     where simulated chips haven't been seen through a print yet needs --unproven, as
                                     with `hw ID run`).
                                     emulated: the chip runs the device's actual firmware in an emulated processor - the
                                     most accurate, about a core of this computer per chip. simulated: our own translation
                                     of the firmware's code into scribbler's engine - fast, only as accurate as our
                                     translation. mixed: the Hardware dial's setting, chips emulated. A model with a hardware
                                     template (the Ender-3 V3 KE, the CR-10 SE, the K1, K1C, K1 SE and K1 Max on their stock
                                     firmware) is made on its own hardware.json and - unless run= says otherwise - with its chips SIMULATED (where the model is proven that way); the
                                     printer's own computer is always emulated. Changed later with `hw ID run`. Other
                                     models: emulated unless run= or hardware= is given, as before.
                                     A printer with several firmware lines has a MODEL for each (see models).
                                     A Klipper printer of your own (generic-cb1): `create NAME generic-cb1 CARD.img
                                     cfg=printer.cfg fw.mcu=klipper.bin fw.NAME=...` (one fw. for each [mcu NAME]).
                                     network=ethernet|wifi|none: its network, if not the model's own. A Raspberry Pi
                                     (generic-pi3b, generic-pi02w) made with network=wifi gets its Wi-Fi set up on the
                                     printer's copy of the card, as Raspberry Pi Imager does (or, on a DietPi card, in
                                     dietpi-wifi.txt): wifi_network=scribbler (WPA2, the default) or scribbler-open.
                                     Its serial console is turned on there too (console=serial0,115200 in cmdline.txt,
                                     as raspi-config does), unless printer.cfg puts a board on the header's UART.
                                     On a DietPi card: first_boot=unattended (DietPi's unattended first start,
                                     AUTO_SETUP_AUTOMATED=1) with dietpi_software=git,python3 (DietPi software it
                                     installs then). usb_driver=dwc2: the USB port on the mainline dwc2 driver, as
                                     MainsailOS sets it (config.txt); for now the recipe pi02w-dietpi sets it, until the
                                     emulator runs DietPi's own dwc_otg driver well.
                                     boot: the boot loader of a new Ingenic printer (the Nebula Pad's and the K1's
                                     families) - factory: Creality's, with the partition table from a factory package
                                     of the family (one you already have, or the Ender-3 V3 KE's or K1's, fetched from
                                     Creality); nocryboot: the nocry project's open loader, fetched from its releases.
                                     For development, on boards that have it (the Hi, K2, i7, K3; the Ingenic printers):
                                     a shell on the spare UART (the socket \"shell\" of the running printer), the adb
                                     daemon put on it (adb connect 127.0.0.1:PORT, see status; no password or key),
                                     start-up links switched off. adb is ON unless adb=off is given, and can only be
                                     chosen here, when the printer is created (`set` refuses it): it installs nocry-adbd on the
                                     printer's disk - the daemon and what starts it at boot - shown under \"Tweaks on\";
                                     adb=off: nothing of ours on the disk. adb=on: the daemon that comes with this program for
                                     the model's processor (nocry-adbd, in the packages' tools folder; `where --tools`
                                     lists them); adb=ADBD: your own build (tools/hi/build-adbd.sh - with --mips
                                     for the Ingenic printers, --aarch64 for the SV08 and U1 - from the nocry
                                     repository's tools/adbd, with zig). The window's \"Developer access\" is adb=on shell=on. A printer that starts from NAND (the K3) gets them in its UBIFS overlay;
                                     adb_via=stick: on the firmware's USB-stick door. On the Ingenic printers adb works
                                     over the serial line right away, and over the printer's own network: Ethernet right
                                     away, Wi-Fi once it is joined on the printer's screen.
                                     On the Snapmaker U1 adb= also turns on Snapmaker's debug mode (/oem/.debug): an IP
                                     address and a status line on the screen, and changes to the system persist (the
                                     daemon lives there); a U1 made without adb= is exactly as the update leaves it.
                                     FlashForge's Creator 5 (Pro) is made from its owner's eMMC, never downloaded:
                                     IMAGE is an eMMC image (tools/c5-disk.py) or a folder of the printer's dd dumps
                                     (mmcblk0-first8M.img, mmcblk0p1.img ... p7), with chips=DIR: a folder with
                                     mainBoardGD.hex, eBoard.hex, heaterBoard.hex, levelBoard.hex (OpenCreator's Kalico
                                     builds or FlashForge's own; without it, FlashForge's from the image if it has
                                     them). adb=on: nocry-adbd on usershare, over its USB network (port 5555); one line
                                     that starts it goes into the printer's early hook (/usr/prog/module/driver.sh) and is
                                     put back before a start where an installer rewrote that file.
                                     keep_machine=on, camera_conf=on (a Creator 5; off unless chosen: each changes files
                                     on the printer's disk before a start - see set).
                                     skip_setup=on (a tweak, less faithful than the printer; off unless chosen): the
                                     printer starts at its home screen, ready - what its first-start pages and device
                                     calibration would leave in its storage is written there in advance (with the results
                                     that calibration measures on the simulated printer). The Snapmaker U1, K1C, K1 SE and Ender-3 V3 KE so far. Shown in the
                                     printer's window and among run-test's speed-ups; set ID skip_setup=off removes it.
                                     It changes files on the printer's disk: the U1's gui_config.json and three result
                                     files under /oem/printer_data/config; the K1C's, K1 SE's and KE's system_config.json
                                     (the KE: its own Auto Z offset then runs once at the next start, a minute or two).
                                     screen=simulated|emulated|off (the QIDI Plus 4: how its touch screen runs; not
                                     given: simulated - see set)
                                     screen_version=N|off (the QIDI Plus 4: the version number its touch screen is told;
                                     not given: the screen program's own - see set)
  where [--tools]                    the folder the printers are kept in; --tools: also the emulators, debugfs and the
                                     adb daemons this program would use, and where it looks for them
  timing [--emulators] [--seconds N]  how precise this computer's timers are and what a message between emulators costs;
                                     --emulators: also two chips' emulators with a small program of ours (no
                                     firmware needed): their clocks against this computer's, how far behind they
                                     run, the resulting slow-down, messages per second. For reports of a slow printer
  start ID [--strict] | stop ID      switch a printer on (it keeps running in the background) or off. --strict: a printer
                                     on its own hardware file does not start while the config check (`hw ID lint`) finds
                                     an unacknowledged problem; without it the check only reports
  window ID close|open               close (hide) or reopen the printer's window in the running launcher;
                                     the printer itself is not affected (running or off)
  status ID                          what it is and what the simulated machine is doing
  board ID [CHIP] [--socket PATH | --port N]
                                     run one controller chip of a printer by itself, without the printer's computer,
                                     for a Klipper host of your own to talk to. CHIP (default: the first) runs
                                     simulated or emulated, as the printer has it, and its serial line is served on a
                                     Unix socket (default: serial.sock in the printer's run folder; --socket PATH) or
                                     on 127.0.0.1:N (--port N; the default on Windows: a free port from 7650). For a
                                     chip whose firmware talks over USB, scribbler acts as the computer at the other
                                     end of the cable and passes on the serial data, as /dev/ttyACM0 would. One
                                     connection at a time: a new one takes over the line. The printer must be off,
                                     and can't be started while its chip runs by itself; list and status show it
  board ID stop                      stop the chip running by itself
  freeze ID [--timeout S] [-- CMD..] pause a running printer's whole virtual clock (board and every chip together) so
                                     you can attach your own tool to Klipper (gdb, Frida ...) without the chips timing
                                     out; with -- CMD it runs CMD then resumes, else it holds the freeze until you press
                                     Enter, run `thaw`, or the safety timeout (default 120 s) resumes it. See docs/klipper-hooking.md
  thaw ID                            resume a frozen printer (its virtual clock advances again)
  vib ID start [FILE] [--export [--head-us N] [--no-klipper]]|stop|status|summary [FILE]|export-summary [INDEX]
                                     the vibration recorder: what the resonance model says the head truly
                                     does (its deviation from the stepped place, um, and its acceleration),
                                     a CSV line per millisecond of the printer's time, from the chip that
                                     steps X; read-only, off unless started. FILE: the printer's folder,
                                     vib/vib-SECONDS.csv. stop and summary write FILE.json: per move and for
                                     the run, deviation RMS and peak, the energy left in the 0.2 s after
                                     each move, its frequency, the printer's and the host's time. Beside
                                     it, each accelerometer's readings as the firmware took them
                                     (FILE-accel-CHIP.csv: time, raw counts, mm/s^2, on the printer's axes);
                                     the summary adds their rate and the noise while the head is still
                                     --export (off unless asked; for phase work, e.g. FieldShaper): beside
                                     FILE, FILE-export.json and each chip's FILE-export-chipN.fsx - every
                                     step pulse with its time, direction and the driver's electrical phase
                                     (MSCNT), every accelerometer sample as made (raw and without noise)
                                     and when the firmware read it, the model's true head every --head-us
                                     (default 1000), each chip's clock - all on the printer's shared clock
                                     (the logic analyzer's); and Klipper's motion_report (its commanded
                                     trajectory and step queues) in FILE-export-klipper.jsonl, unless
                                     --no-klipper. tools/fsx.py reads them; docs/accelerometers.md says how
  plastic ID start [FILE]|stop|status
                                     simulated plastic: records the head's true path (the resonance model's
                                     deviation from the stepped place) and the extruder each millisecond, from
                                     the chip that steps X; read-only (status: what it costs). With the setting
                                     plastic=on (Tweaks), every print is recorded by itself.
                                     FILE: the printer's folder, plastic/plastic-SECONDS.raw
  plastic ID keep [N]                how many recordings are kept (default 5, 0: all); the oldest go when one starts
  plastic ID export FILE.ply|.stl|.3mf [--tier 0|1|2] [--exaggerate N] [--outer] [--layers A-B] [--scale UM] [--raw FILE]
                                     the printed part as recorded: each bead a tube, outer walls along the true
                                     path (tier 2: 2 um detail, 1: 10 um, 0: the commanded path); PLY and 3MF
                                     carry the outward deviation from the steps (um) as a value and colours
  plastic ID ringing [--band N | --bands A-B,C-D,...] [--raw FILE]
                                     the ringing after each corner of the outer walls: frequency, peak, decay
                                     and wavelength per band of N layers (default 10) or the bands given,
                                     against the resonance profile
  plastic ID wall FILE.png [--px-per-mm N] [--scale UM] [--raw FILE]
                                     the outer wall unrolled: along the wall across, layers up, coloured by
                                     the outward deviation (blue in, red out)
  capture ID signals|start|mark TEXT|stop|save-ring|status|list|keep|export|messages
                                     logic analyzer: records the selected signals - Klipper's lines (bytes),
                                     pins (edges), driver datagrams, ADC readings - timestamped on the
                                     printer's clock. Off until started, and free while off.
                                     start [--signals GROUP|SIGNAL,..] [--for S] [--ring S [--on
                                     klipper-shutdown,chip-crash]]: groups line, endstops, drivers, heaters,
                                     fans, motion (the defaults), steps, accel, adc, other, all. stop (or a
                                     saved ring) writes captures/TIME/: capture.sr (PulseView),
                                     capture.vcd (GTKWave), messages.txt (decoded Klipper messages) and
                                     README.txt (how each signal was captured). export CAPTURE [--vcd] [--sr]
                                     [--rate HZ] [--from S --to S] [--all-channels]; messages CAPTURE
                                     [--chip C] [--grep T]
  capture decoder [--install [DIR]|--path]
                                     installs the Klipper protocol decoder for PulseView and sigrok-cli in
                                     your decoder folder
  shaper-ab GOLDEN [--variants none,klipper,custom] [--repeats N] [--set KEY=VALUE]... [--out DIR]
                                     compare input shapers: for each variant and repeat a copy of the golden
                                     printer is made, calibrated (shaping off, SHAPER_CALIBRATE, or yours:
                                     --custom-gcode FILE, --custom-cmd \"CMD {id}\") and given the same moves
                                     (--gcode FILE, else a built-in pattern) with the vibration recorder on,
                                     then deleted (--keep); a table and DIR/report.json (default:
                                     Documents/scribbler/shaper-ab-TIME). --progress json: one JSON line
                                     per step; \"stop-after\" or \"stop-now\" on stdin stops it. One at a time.
                                     --leftovers / --delete-leftovers: copies left behind by a stopped comparison.
                                     The table adds how much of X's motion shows in Y and back (%); --export
                                     also writes each recording's synchronised export (vib --export) and adds
                                     the head's motion at each motor's electrical period (VFA, um)
  fault ID list|set|clear|status|log|plan|plans
                                     simulate hardware faults on the printer's parts (the emulated hardware only, never
                                     Klipper's files): list (this printer's parts and their possible faults); set PART=KIND
                                     [--at now|+30s|z=2.4|layer=5|progress=40%|log=REGEX] [--for 10s|intermittent:200ms/5s]
                                     [--seed N] (nozzle_thermistor=open, =short, =stuck, =intermittent:200ms/5s,
                                     =off_block; nozzle_heater=dead, =weak:40%, =stuck_on; fan0=held; x_endstop=stuck,
                                     =never; probe=stuck, =never; x_motor=skip:2mm, =slip:2%@8000; filament_switch=out;
                                     spool=runout:50mm; nozzle=clog; power=cut:30ms [--for 10s: power returns after 10 s];
                                     cables, networks, storage: mcu_line=noise:2000, =cut; nozzle_usb=pulled,
                                     =flaky:500ms/10s; NAME_adapter=pulled; ethernet=pulled; wifi=gone;
                                     storage=read_errors:1000, =write_errors:1000, =slow:200ms, =full,
                                     =damaged:1000 [--no-snapshot: damaged data without a snapshot first]);
                                     clear [all|N|PART]; status (active, armed, waiting, Klipper's reaction); log (the run's
                                     faults.log); plan FILE.json [--check] (a list of {\"set\", \"at\", \"for\"}; a bare
                                     name means the printer's faults/ folder). Height and time triggers are exact (timed by
                                     the emulator); layer, progress and log triggers are checked about twice a second and the
                                     delay is logged. Faults are cleared at power-off. See README: Faults
  control ID WORDS                   act on the machine by hand: filament0=out, fan0=blocked,
                                     hotend_sensor=open, bed_heater=dead, bed_tilt_x=0.3, bed_bow=-0.2,
                                     the rest of the bed's shape, in mm up to 1.5: bed_twist=, bed_corner_fl= (_fr, _bl, _br),
                                     bed_bump= with bed_bump_x= bed_bump_y= bed_bump_width=, bed_wave= with bed_wave_length=,
                                     bed_warm_bow= bed_warm_gain= bed_warm_temp= (the warm bed), bed_noise= bed_noise_seed=
                                     (a probe that does not repeat), bed=flat (README: A bed that is not flat),
                                     bed_weight=3000 (grams put on the middle of a bed that has load cells under it; 0 takes it off) ...
                                     and to a Snapmaker U1's tool heads and docks (the carriage picks them up and returns them on its own):
                                     tool=0 (that head, 0 to 3, put onto the carriage by hand; tool=none: all in their docks, as at
                                     the start), head2=out (taken away, from its dock or off the carriage; =in: back in its dock),
                                     dock2=jam (its latch neither takes hold nor lets go: a pickup fails; =ok), plate=off (the build
                                     plate taken off the bed, as the offset calibration asks; =on), head2_offset=0.1/-0.05/0.02
                                     (where that head's nozzle sits against the carriage's place, mm in X/Y/Z), filament2=out (=in),
                                     mains=off (the mains cut: during a print the firmware's power-loss watch saves and stops; =on)
                                     and to a FlashForge Creator 5 Pro's door switches: door=open (its front door; =closed),
                                     lid=open (its top lid; =closed); and push a Creator 5's carriage by hand while its X and Y
                                     motors are off, as its holder calibration asks: hand=holder1 (into holder 1 until it
                                     stops), hand=120/80 (to X 120, Y 80 mm), hand=off (let go; also happens when the
                                     motors turn on)
                                     and to its filament boxes: cfs1a=out (box 1, slot A: the spool taken out), =in,
                                     =empty (it runs out), =jam (stuck in the box), =clog (blocked beyond the box: just
                                     past the head's filament sensor, as a finger held there, or a blocked hot end; the
                                     box's buffer fills), =ok; cfs1=off (the box's cable pulled), =on
                                     and to a feed unit (CFS nano): nano_a=out (inlet A: the filament pulled out), =in, =empty,
                                     =jam, =clog (blocked beyond the unit), =ok; nano=off (its cable pulled), =on; a K3's spool tags: tag_a=off (not
                                     read), =on, tag_a=pla/FF0000/80 (another spool), tags=off (the readers' cable pulled), =on
                                     and to OpenAMS's AMS units (hw ID add-kit openams/cortex-bridge): ams1a=pla/E53935/80/bambu:GFA00
                                     (a spool in bay a of ams1: MATERIAL/COLOUR/PERCENT, then bambu:CODE for a Bambu tag),
                                     =petg/00AE42/100 (no tag), =none, =out, =in, =empty (it runs out), =jam (stuck in the
                                     AMS), =clog (blocked past the buffer, before the head), =ok; ams1a_tag=unreadable|ok;
                                     ams2_rh=55, ams2_temp=27, ams2_door=open|closed, ams2_heater=overheat|ok,
                                     ams2_fan=stalled|ok; ams2=off (its 6-pin cable pulled: it and those behind it), =on;
                                     bridge=off (the bridge's 24 V), =on; bridge_usb=out (its USB cable pulled), =in;
                                     buffer=stuck (the buffer's slider sticks), =ok
  ams ID                             OpenAMS's Cortex Bridge and its AMS units: USB and 24 V, the relay, the buffer,
                                     the cutter's cuts, each unit's /dev/oams port and state, each bay's spool and tag
  clear-bed ID                       take the printed part off the bed, as the window's Clear the bed does: every window
                                     (one opened later too) and the printer's webcams show the bed empty; the next
                                     print shows on it
  mods ID                            the parts that can be fitted, and the free pins
  mod ID MOD [key=value ...]         fit a part;  unmod ID MOD  takes it off (on the simulated printer, from the next start;
                                     its printer.cfg lines: hw ID export-config - the printer's configuration is not written)
  set ID key=value ...               settings: name, network (none|wifi|ethernet|both; both: Ethernet and Wi-Fi at once, on
                                     the K1 Max - two networks of the emulator's, 10.0.2.0/24 and 10.0.3.0/24; the
                                     printer's ports here follow the one in use, status's net_via), rotate (how the screen
                                     is mounted: 0|90|180|270 degrees clockwise, null: as built - the Nebula Pad's 0 is a
                                     landscape holder; a running printer's window turns at once), lag_slow (time slows down automatically,
                                     up to this many times, 20; 1: never), slow, busy_slow, probe_slow (floors for a slow computer: throughout,
                                     while an accelerometer measures, while probing on another chip; none unless set),
                                     wifi (the Wi-Fi chip, on boards with a choice: aic8800dc|rtl8189fs|none)
                                     fast_heat (on|off, or 2..100: while Klipper holds a heater - nozzles, bed - at full
                                     power, heating from cold, it heats 20 times faster, or that many; once Klipper backs
                                     the power off near its target the heater is real again, so the approach, the holding
                                     and the PID are as on the printer; cooling is real. PID_CALIBRATE: only its first
                                     heat-up is faster, which Klipper does not use - the result is the real one)
                                     heat_scale (1..10: every heater heats AND cools that many times faster at every power.
                                     Klipper's PID was tuned for the real heater: from about 5 it overshoots and swings (at
                                     10 a K1's nozzle swings 211..227 C around 220), and PID_CALIBRATE gives values for the
                                     faster heater - leave it at 1 when calibrating).
                                     Both take effect at the next start
                                     boot_image, or kernel (FILE|off: a system of your own in place of the one on the
                                     printer's disk, on the K1 family and the Nebula Pad's printers. FILE is a uImage that
                                     unpacks itself and needs nothing passed to it, such as nocry's rescue image; it is
                                     copied into the printer's folder. The disk stays attached as usual and the system can
                                     use it; off: the printer's own system again; status's boot_image),
                                     disk (FILE, while the printer is off: its disk image - eMMC, SD card or flash chip -
                                     as a virtual machine's disk file: the printer's system reads and writes FILE where
                                     it is, nothing is copied. A new printer's is disk.img in its folder. FILE must be an
                                     image of the same kind (the same partitions as the printer's disk now; a flash chip's
                                     of the same size). The chips' flash, the settings and the hardware stay as they are.
                                     One running printer at a time on a file; a missing file stops the start, the setting
                                     kept. Snapshots and copies of the printer get the file's contents in their own folder;
                                     deleting the printer never deletes a file outside its folder. status's disk;
                                     `disk ID copy` makes a copy in the printer's folder its disk),
                                     disk_changes (keep|discard: discard starts each run on a temporary layer over the
                                     disk image, so what the printer writes is thrown away when it stops and the file
                                     stays as it was; keep, the default: written to the file),
                                     ports (N,N...|off: more of the printer's TCP ports on this computer, beside the usual
                                     ones; where each is: status's net_more),
                                     touch_addr (0x5d|0x14, the K1 family: the touch chip's bus address from power-on until
                                     a system resets it; Creality's sets 0x14 itself),
                                     flash_times (typical|max|MICROSECONDS, the K1 family: how long the mainboard chip takes
                                     to erase and program its flash over its debug port - the data sheet's typical times
                                     (47.5 us a word), its longest ones (215 us), or a time per word of your own, for
                                     trying a programming tool; docs/swd.md).
                                     outside (on|off: off cuts the printer off from everything beyond this computer - no
                                     internet, no local network - so nothing on it can fetch or send anything; its web
                                     pages, adb and the other forwarded ports still work from this computer).
                                     All five take effect at the next start
                                     fast_restart (on|off, less faithful, off unless chosen: on printers whose controller
                                     chips start in Creality's boot loader, FIRMWARE_RESTART skips the 16 s the loader
                                     waits for a handshake after a chip resets itself - about 10 s sooner; switching the
                                     printer on keeps the wait, so its firmware update of the chips works as before).
                                     From the next start
                                     browser_live_view (on|off, less faithful, off unless chosen: the Hi, the Ender-3 V4,
                                     the K2 and K3 families, the SPARKX i7 and i8 - shows the camera's WebRTC page
                                     (the printer's port 8000: status's net_more \"8000\") in a browser on this computer.
                                     scribbler changes the addresses in the printer's answer to a forwarded port on
                                     127.0.0.1 (the video over TCP) and takes the H.264 formats numbered below 96 out of
                                     the browser's offer, which crash the printer's webrtc_local - a real network does
                                     neither. Works with outside=off). From the next start
                                     eth_trace (on|off: the K1 family on Ethernet (or both) - a trace of pins, clock gates, MDIO
                                     and the PHY into the printer's folder, eth-trace.log), eth_fault (off|pb28_phy_wedge:
                                     the K1 Max's Ethernet failure on the CFS-C firmware as a what-if - check_fw.py's MCU
                                     power pin PB28 also feeds the RTL8201F, which comes back with its reset line PC05 high
                                     and answers 0 on MDIO, link down for good, until PC05 is pulsed or the driver rebound).
                                     From the next start
                                     usb_hub (the K1 family and the Nebula Pad: the hub on the board in front of the USB
                                     socket - usb2: a USB 2.0 hub, high speed (480 Mb/s), as the board has, the default;
                                     usb1: a USB 1.1 hub, everything on the socket at full speed (12 Mb/s), to reproduce a
                                     slow set-up); the Raspberry Pi Zero 2 W: a hub in its one USB port - usb2 (high
                                     speed) or usb1 (full speed), four sockets for boards and other devices - or none,
                                     the board plugged straight in, the default. From the next start
                                     spl (the Creator 5 and Creator 5 Pro: how Linux is started - played: scribbler
                                     does the boot stage's work in its place (reads the ota slot, loads the kernel, the
                                     command line), the default; run: the board's boot ROM hands over to the boot stage on
                                     the eMMC (Ingenic's U-Boot SPL at 0x4400), which sets the clocks and the memory up
                                     and starts Linux itself, as on the printer; a broken kernel slot then stops the start
                                     as it would the printer's). From the next start
                                     hardware (stock: the machine is described from the stock configuration the printer
                                     was made with and its mods, for another firmware that writes its own printer.cfg
                                     such as SimpleAF; config: from the printer's own printer.cfg, the default)
                                     cfs (filament boxes, on printers that know them: on|off|1..4), cfs_slots (what is
                                     in them: 1A=pla/FF0000/80,1B=unknown,1C=none ...)
                                     cfs_kit (on|off: the K1 Series CFS Upgrade Kit on a K1, K1C, K1 Max or K1 SE - its tool
                                     head with the cutter lever, chute and wiper, its CH340 USB cable with the boxes behind it:
                                     then cfs, cfs_slots and cfs_emulation as for the Hi; for SimpleAF with AFC)
                                     feed_unit (the K3's filament feed unit, CFS nano: on|off), feed_unit_spools (the
                                     inlets with filament: ABCD, or fewer, or none), feed_unit_tags (the spools' tags:
                                     A=pla/FF0000/80,B=none ...; none; off: no board that reads them),
                                     feed_unit_emulation (model: the unit answers as its program would; firmware: the
                                     unit's own program from the printer's firmware, in an emulated chip - the K3's on
                                     RS-485, the SPARKX i7's on CAN),
                                     feed_unit_hardware (300|200: which board and program, with firmware, on a K3),
                                     cfs_emulation (model|firmware: the filament boxes as a model or running their own
                                     program from the printer's firmware, an emulator a box - the CFS of the Hi and the
                                     K2 family from fw/cfs, the SPARKX i7's CFS lite from fw/cfslite), cfs_mini (on|off: a CFS
                                     mini on the SPARKX i7's CAN bus, running its own program - there is no model of
                                     it; it is the box after the others: control ID cfs2a=out ...),
                                     feed_unit_program (package|blank: blank lets the printer write the program),
                                     screen (the SV08's screens, while it is off: knob - the knob LCD, the standard
                                     printer; stock - the same, the image untouched; touch - Sovol's 5-inch HDMI touch
                                     screen alone, with KlipperScreen (a framebuffer stands in for the HDMI display
                                     engine; touch over USB); both - the knob LCD and the touch screen)
                                     screen (the QIDI Plus 4's touch screen: simulated - our model of the panel runs
                                     QIDI's screen program, a few per cent of a core, what new printers start with;
                                     emulated - the panel's own firmware runs in an emulated processor, the most
                                     faithful, about one core of this computer, what printers made earlier keep;
                                     off - no touch screen. The panel keeps its flash file either way, so switching
                                     keeps the screen program, a downloaded one too, and what the program saved in the
                                     panel's EEPROM. From the next start; at create too; status's touch_screen says
                                     what is set, how the running panel runs and what new printers get)
                                     screen_version (the QIDI Plus 4: the version number its touch screen is told in place of
                                     the printer software's. At its start QIDI's xindi tells the screen its version, and the
                                     screen program shows \"UI version doesn't match firmware\" unless that is the number it
                                     expects - QIDI's June 2024 image says 101; QD_Plus4_UI 2.1.3, which shows itself as
                                     UI:213, expects 20103. Not set: the number the screen program expects (read from it;
                                     20103 if it can't be), so no notice - on by default, less faithful than a real Plus 4 with
                                     these two versions; NUMBER: that number; program: back to the default; off: the printer
                                     software's own, as on the printer. Only what the screen is told changes - that one
                                     instruction on its line - never xindi or the printer's disk. No effect with screen=off;
                                     status's screen_version. From the next start; at create too)
                                     heat_soak (on|off: SimpleAF's heat soak in START_PRINT; live): see tweak.
                                     skip_setup (on|off, while the printer is off: marks its first start as done in its
                                     storage, or clears that again as a factory reset does; see create)
                                     keep_machine, camera_conf (on|off; a Creator 5; off unless chosen, shown under
                                     \"Tweaks on\" while on: each changes files on the printer's disk before every start,
                                     while it is off. keep_machine: the MACHINE= line of /usr/prog/app_startup.sh set to
                                     the model the printer was made as (the file as it was kept beside it). camera_conf:
                                     where the eMMC has no FlashForge mjpg_streamer, /usr/prog/mjpg-streamer made and
                                     camera.conf set to ustreamer. Off: only read, and each start reports what differs. A
                                     Creator 5 made before these were settings has both on until switched off.)
                                     chips (simulated|emulated: every controller chip of the printer as our own model of
                                     its Klipper firmware - no emulated processor, far less of this computer - or as its
                                     real firmware in emulation, the default), chip.NAME (the same for one chip: mcu,
                                     nozzle, bed as status lists them; any mix runs). The Creality GD32 chips on the
                                     board's serial ports; seen through a print on the K1C. A simulated chip reports
                                     the dictionary of the printer's own firmware file; it has none of the firmware's
                                     faults, takes no new program, has no processor to overload, and stops with an
                                     error naming the command when Klipper sends one it has no model of (set that chip
                                     back to emulated). chip.NAME=simulated dict=FILE: simulated, speaking by the
                                     dictionary of the firmware file FILE (.bin, .hex, .uf2: a chip program for the same
                                     chip family, checked now) in place of its own program's; a copy is kept in the
                                     printer's folder, its disk and the chip's flash are not changed; emulated, or
                                     simulated without dict=, removes it. From the next start
                                     print=accurate|balanced|fast, hardware=emulated|mixed|simulated: the presets (below)
                                     For tests only, in no window: n32_stage_timeout=N - the boot stage of the Creator 5's
                                     Nations chips starts the application on its own when nothing has contacted it for N seconds
                                     of the chip's time after a reset (0, the default: it waits forever, as modelled).
                                     FlashForge's real boot stage is not known to do this; it is there to try a recovery
                                     under both possibilities. From the next start
  tweaks ID [--json]                 the printer's tweaks: each with its state (read from Klipper or the settings), whether
                                     it can be changed now and why not, what it needs afterwards; a staged Klipper restart
  tweak ID NAME=VALUE ...            change a tweak's saved setting (VALUE default: back to its default) and apply it where
                                     it can be now: fast_heat=on|off|2..100 and heat_scale=1..10 (the emulator, from the
                                     next start), heat_soak=on|off (SimpleAF: SET_PIN PIN=Bed_Warp_Stabilisation, now and
                                     each time Klipper becomes ready).
                                     print=..., hardware=...: a preset dial, as at create
  tweak ID --restart                 run Klipper's staged restart (SAVE_CONFIG where Klipper itself has pending config
                                     changes, else RESTART), not while printing; waits until Klipper is back and reports
                                     whether it came back ready (exit 2 if not)
                                     Presets (create ... print=P hardware=H, or set ID print=P): print=accurate (real
                                     heating and soak), balanced (fast_heat on only), fast (fast_heat on, heat_soak
                                     off); hardware=emulated (filament units on their own firmware
                                     where the printer has one that can: cfs_emulation / feed_unit_emulation=firmware),
                                     mixed (the model's default), simulated (=model, and on the K1C chips=simulated).
                                     A dial shows \"custom\" once any of its settings is changed individually
  log ID [WHICH [LINES]]             klippy, console, launch, pad, a chip's name, wire-<chip>; unit-console (the feed
                                     unit's own program's log) and unit, where it runs its own program
  console ID [shell]                 a terminal on the running printer's serial console - or, with \"shell\", on our root shell
                                     on the board's spare UART (a printer made with shell=on) - here, in this terminal.
                                     Ctrl-] leaves. One terminal at a time on a port: the launcher's Console / Shell tab
                                     or this, whichever came first
  adb ID [COMMAND]                   on a printer made with adb=ADBD: a shell through its adb service in this terminal
                                     (Ctrl-] leaves; it gets this terminal's size), or COMMAND run there: its output,
                                     its errors, its exit status as this program's (not with the older daemon on printers
                                     made before 2026-12, which does not report it). No adb program is needed; your own
                                     `adb connect 127.0.0.1:PORT` works alongside it (status: adb_port; from 5605 up,
                                     never 5554-5585, where adb looks for Android emulators: a printer with a port
                                     there gets a new one at its next start).
                                     On boards with a spare UART for it (all but the K3 and the SPARKX i8's own board) a
                                     printer made with nocry-adbd 0.2.0 or newer has adb on that UART too: available from
                                     the first start, with or without a network, whether Wi-Fi is joined or not. The printer's run
                                     holds the line and serves it on a port of this computer (status: adb_uart_port; for
                                     `adb connect` too). set ID adb_path=auto|serial|network: auto (the default) takes the
                                     line, and the network for push / pull of 256 KiB or more while its adb port answers
                                     as the same daemon - falling back to the line if the network drops during a file. status
                                     says which ways are up (adb_paths). Where the board has one spare UART (the Hi,
                                     Ender-3 V4, SPARKX i7, SV08), adb has it and `console ID shell` is adb's shell
  adb-line ID [reconnect]            the state of the printer's adb line as its run sees it; reconnect: the line is released
                                     and taken again, as by a freshly started run
  ls ID [PATH]                       files on the running printer, through its adb service (a printer made with adb=ADBD):
  push ID [-n] LOCAL... FOLDER       ls: a folder's contents; push: files and folders from this computer into a printer folder;
  pull ID [-n] REMOTE... FOLDER      pull: files and folders from the printer into a folder on this computer. Folders are copied
  rm ID PATH... | mkdir ID PATH...   with their contents; an existing file is replaced (-n: kept); a link to a file is copied as that
  mv ID FROM TO                      file, links to folders are not followed. rm removes folders and their contents without asking
  usb ID                             the USB sticks plugged into the printer's USB socket (remembered with the printer
                                     until unplugged; in `status` too)
  usb ID plug FILE|FOLDER [ro] [raw] [name=LABEL] [size=SIZE] [wait]
                                     plug a stick in: into a running printer now (its firmware sees a stick being put
                                     in), into one that is off at its next start. FILE: a stick image, used directly
                                     (ro: the file stays untouched; what the printer writes is discarded at unplug);
                                     refused while another printer has it. A FILE that is no disk's image (no partition
                                     table or file system at its start: an update's .bin, G-code, a .3mf) goes onto a new
                                     FAT32 stick as its only file instead, read-only, with a note saying so (raw: plugged
                                     in unchanged anyway). FOLDER: its files on a FAT32 stick made here
                                     (long names; a file of 4 GiB or more cannot be on FAT32 and is left out, with a note;
                                     size=: the stick's size, else the folder's plus 1 GiB), rebuilt at each start
                                     wait: until the running printer's Linux has mounted it (asked through adb, 20 s at
                                     most; status 1 if it has not). plug, new and unplug report their progress as they
                                     go, one line per step, on standard error
  usb ID new SIZE [fat32] [name=LABEL]
                                     a new blank FAT32 stick (64M or more), kept in the printer's folder, plugged in
  usb ID unplug SLOT|NAME|PATH       take it out: the printer's Linux is asked to unmount it first (through our adb,
                                     where the printer has it), then the stick is pulled. A FOLDER's stick is then
                                     copied back, as it is when the printer is switched off (not with ro): the stick's
                                     file system is checked first (FAT has no journal to replay) and nothing is copied
                                     from one that is not consistent (exit status 2; its image is kept); files new on
                                     the stick are copied into the folder, files the printer changed replace the
                                     folder's if those are unchanged; where both changed, the printer's is put
                                     beside as \"NAME (from the printer).EXT\"; nothing in the folder is ever deleted
  usb ID pc                          this computer's own USB devices: vendor:product, name, bus and port, speed, what each
                                     is, and whether it can be given to the printer - if not, why (nothing is opened to
                                     find out)
  usb ID plug pc:VENDOR:PRODUCT|pc:BUS.PORT [keep] [--force]
  usb ID unplug pc:...|pcN           give a device of this computer to the running printer (the emulator takes it over;
                                     this computer does not have it meanwhile), and take it back. Given back automatically
                                     when the printer stops; plugged in again at the next start only with keep. Refused
                                     unless --force: keyboards and mice, hubs, a disk with something mounted (the
                                     mount is named) or that the system runs from, a network adapter that is up.
                                     Linux: you need permission on the device's node; for a device you have none on,
                                     the udev rule that grants it is printed, or `usb ID allow` grants it. Windows: only a
                                     device with the WinUSB driver on it (put there with Zadig, for that one device)
                                     can be taken; the list says which driver each has. macOS: storage, keyboards, mice
                                     and some cameras cannot be taken over without root. A real device answers in real
                                     time, a printer running slowed does not: devices with tight timing may misbehave
                                     while the status bar shows a speed below 100 %
  usb ID allow pc:VENDOR:PRODUCT|pc:BUS.PORT [always]
                                     Linux: grants you permission on a device, asking for the password in
                                     the desktop's own dialog (polkit's pkexec) or on this terminal: once - an ACL
                                     for you on its node until it is unplugged (setfacl); always - a udev rule for
                                     its vendor:product in /etc/udev/rules.d/70-scribbler-usb.rules (tee -a, then
                                     udevadm control --reload and udevadm trigger for it: up to three questions).
                                     Refused before anything is asked: what `plug` refuses. Without pkexec the
                                     commands to run as root are printed
  usb ID allowed                     the devices `allow ... always` has allowed
  usb ID forget VENDOR:PRODUCT       removes its rule again (only the lines allow added)
  attach ID                          what is plugged into the printer: its USB socket's sticks and adapters, each adapter's
                                     bus and the units on it, and what the printer's Linux made of each (/dev/ttyUSB0 ...)
  attach ID usb-rs485 [chip=ch340|cdc-acm|ft232r|cp2102] [name=NAME] [baud=230400] [force]
                                     plug a USB-to-RS-485 adapter into the printer's USB socket - any printer: into a
                                     running one now (its Linux sees the cable), else at its next start. Without chip=
                                     the first chip this printer's kernel has a driver for; a chip it has no driver for is
                                     refused, listing the ones it has (force: plugged in anyway). The printer gets only
                                     the hardware: the program on it that talks to the bus is up to you. Every byte on the
                                     line is written to run/NAME.tap (time, > from the printer, < to it, hex)
  attach ID cfs [to=NAME] [kind=model|firmware] [slots=A=pla/FF0000/80,B=none,...] [name=NAME]
            [feeds=t0|none] [tube=MM]
                                     a Creality CFS box on that adapter's bus (up to four): kind=model is our model of
                                     the box (now: the adapter is unplugged and plugged back in), kind=firmware Creality's own
                                     program in an emulated chip (from the next start; the program comes from a Hi's or
                                     K2's firmware package unpacked on this computer). Boxes are numbered after the
                                     printer's own: `control ID cfs1a=out|in|empty|jam|clog|ok`, `cfs1=off|on` and the
                                     status's \"cfs\" are theirs too. feeds=tN: the box's outlet goes through tube= mm of
                                     tube (1500 on the U1, 1100 elsewhere) into that head, whose filament sensor and
                                     extruder then see the box's filament (a printer without boxes of its own; several
                                     boxes into one head only as our model on one bus). Without feeds= (or feeds=none)
                                     the box runs electrically only: what it feeds reaches no tool head. `attach ID NAME
                                     feeds=...` re-routes an attached box. See docs/fidelity.md
  attach ID buffer on=tN (advance=PIN trailing=PIN | fps=PIN) [travel=MM] [name=NAME]
                                     a filament buffer in the tube of a head an attached box (our model) feeds, for AFC's
                                     `pin_tool_start: buffer`: two switches to ground (advance closes when it is pushed
                                     together, trailing when pulled apart) or a pressure sensor's voltage (fps=, a converter
                                     input), on free pins of the printer's chips; travel default 40 mm. From the next
                                     start; `attach ID` shows the lines for AFC's config, which you add yourself
  attach ID usb-can [name=NAME] [bitrate=500000] [force]
                                     plug a USB-to-CAN adapter (a candleLight: gs_usb, 1d50:606f) into the printer's USB
                                     socket: the printer's Linux makes a CAN interface of it (canN; the U1, the SV08 and
                                     the K1 CFS-C line have gs_usb; the stock K1 and the T113 printers have no CAN: refused).
                                     Behind it a CAN bus at bitrate= with scribbler's test peer on it (it acknowledges
                                     every frame). Classic CAN; nothing gets through while the printer's interface runs
                                     at a different bit rate from the bus (error frames, shown in `attach ID`)
  attach ID can-connector [bitrate=500000]
                                     the U1's CAN connector (its main chip's CAN, which the chip bridges to the printer's
                                     own can0) as a bus with the test peer, from the next start
  attach ID klipper-toolhead [to=BUS] [name=NAME] [kind=firmware|simulated]
                                     a Klipper toolhead board on a CAN bus (an adapter's or can-connector): an emulated
                                     STM32F103 running upstream Klipper built for CAN (tools/build-klipper-can.sh RATE
                                     builds it once), with a heater on PA1, a 100k thermistor on PA0 and a fan on PA8;
                                     its canbus_uuid is in `attach ID`. kind=simulated: our model of its Klipper (as
                                     chips=simulated) in place of the emulated chip, the program read for its dictionary
                                     only. From the next start
  attach ID bltouch|crtouch|inductive|tap [on=PORT|CONTROL,SIGNAL|PIN] [x_offset=MM] [y_offset=MM] [z=MM]
            [spread=MM] [drift=MM_PER_C] [name=NAME] [replace|also]
                                     a bed probe on the tool head, beside the nozzle by x_offset/y_offset, wired to the
                                     printer's pins: BLTouch / CR-Touch (servo: control and signal pin), an inductive
                                     sensor (NPN, pulls its pin low over the metal bed), Voron Tap (the nozzle is the
                                     probe: z below 0, its pre-travel). z: the nozzle's height over the bed under the
                                     probe when it triggers (Klipper's z_offset); spread: its scatter (one standard
                                     deviation); drift: an inductive sensor's mm per degree of the bed over 25 C. on=:
                                     a named port (the KE's crtouch-port, the K1 family's nozzle-probe) or free pins as
                                     printer.cfg names them. A printer that has a probe attached refuses another unless
                                     replace (it comes off) or also (a second one); built-in probes stay. From the next
                                     start; `attach ID` shows the printer.cfg lines. Not built yet (asking for one says so):
                                     btt-eddy-duo, cartographer; beacon is not emulated (proprietary firmware)
  attach ID btt-eddy [x_offset=MM] [y_offset=MM] [z=MM] [name=NAME] [kind=firmware|simulated] [replace|also]
                                     a BTT Eddy (USB): a bed probe that is a Klipper chip of its own, an RP2040 in the
                                     printer's USB socket (/dev/serial/by-id/usb-Klipper_rp2040_...-if00) with an LDC1612
                                     reading a coil z= mm over the nozzle's tip (2.5) at x_offset/y_offset (SimpleAF's
                                     Default K1 mount: -23, 0). kind=firmware: an emulated RP2040 running SimpleAF's
                                     btteddy.uf2 (tools/fetch-btt-eddy.sh fetches it once); kind=simulated: our model of
                                     its Klipper, the file read for its dictionary only (eddy-ng's commands are not in
                                     it); not given: follows the printer's `chips` setting. One at a time; needs Klipper
                                     with [probe_eddy_current] and cdc_acm in the printer's kernel. From the next start;
                                     `attach ID` shows the printer.cfg lines
  attach ID webcam [name=NAME] [pos=X,Y,Z] [look=X,Y,Z] [fov=DEG] [res=WxH] [fps=N] [transfer=bulk|iso]
            [on=frame|head|bed] [render=auto|software] [identity=generic|creality|flashforge] [force]
                                     a USB webcam (UVC; MJPEG and YUYV, 640x480 to 1920x1080, fps= and the usual lower
                                     rates; default 1280x720 at 15) that shows scribbler's picture of the printer from
                                     where it is placed: pos and look in mm (X, Y from the bed's front left corner, Z up
                                     from the bed at Z 0; on=head: from the nozzle, on=bed: from the bed's corner), fov: degrees top
                                     to bottom; defaults where the model's own camera is. Pictures are drawn only while
                                     the printer reads the stream (on the GPU where there is one, else in software),
                                     nothing for a camera nobody reads. identity=creality: the K1 family's stock camera
                                     service takes it as Creality's camera; flashforge: named as the Creator 5's camera
                                     (the default there). name= of an attached camera changes it (moved at once); plugged
                                     in at once on a running printer. A Creator 5 (Pro) is made with its own camera, \"cam\"
  can ID BUS send ID#DATA            the test peer sends a frame (cansend's words: 123#DEADBEEF, 12345678#00, 123#R)
  can ID BUS dump [--all] [--seconds N]
                                     the bus's frames as candump prints them, as they come (--all: from the start);
                                     who sent each (printer, peer, a unit or chip by name), and what did not pass and why
  can ID BUS bitrate N               the bus's rate, now and at later starts
  detach ID NAME                     take an adapter (with its units), a port, or one unit away
  attach --list                      what can be attached: adapters, their chips, units; each printer family's kernel drivers
  files ID | upload ID FILE          G-code files on the printer (upload: while it is off)
  gcode ID COMMAND                   a G-code command to the running printer's Klipper (over its network, or through its adb
                                     link where the network doesn't answer), and its answer. FIRMWARE_RESTART tries Moonraker,
                                     Creality's service, then the adb link, and says which took it
  messages ID [--follow]             recent messages to and from Klipper, as a console shows them (through Moonraker);
                                     --follow: then new ones as they arrive, until the printer is off. A line explained by a chip's crash
                                     (\"Lost communication with MCU 'mcu'\") gets \"# scribbler: chip \"mcu\" crashed at ...\"
                                     under it (Klipper's own logs are not changed: `log` shows them raw)
  sound ID [--follow | --json | --wav FILE]
                                     the tones the printer's buzzer has made since it was switched on: when (the
                                     machine's time), which buzzer, pitch, duty, how long; --follow: and new ones as they come;
                                     --wav FILE: as a sound file. The launcher's window plays them on this computer's
                                     sound card (set ID sound=on|off, sound_volume=0..100; not set: per its Preferences)
For scripts and test jobs (exit status: 0 reached/passed, 1 timed out, 2 an error state, 3 could not be done):
  touch ID X Y [--hold SECONDS] [--frame WxH]
                                     a finger on the printer's screen at X, Y (pixels, as its window shows it: 800 x 480
                                     on a K2, 320 x 240 on a Hi, turned with the screen's mount), for a quarter of a
                                     second or as long as --hold says. --frame: X, Y in a W x H frame of your own, scaled
                                     onto the window (480x800: the frame the K2 family, the K3 and the Creator 5 used to
                                     take). A hold started right after `start` is there when the boot loader looks: with
                                     nocryboot and a stored rescue system, `start ID` then `touch ID 240 400 --hold 30`
                                     brings up the rescue system, as holding the real screen at power-on does. In the
                                     window: press and hold the mouse button
  wait ID STATE [--timeout S] [--grace S] [--quiet]
                                     until the printer is: running | ready (Klipper ready) | idle (ready, not printing, no
                                     commands running) | printing | print-done (complete, cancelled or failed; also one that
                                     ended before) | off. Asks Moonraker about once a second; without it (stock K1 family),
                                     Klipper's own socket through our adb every 5 s; else Creality's LAN service.
                                     An error state - Klipper shut down or in error, the printer off - counts once it has
                                     lasted --grace (30 s; Klipper restarts itself at times while starting); a chip that
                                     crashed counts at once (it does not recover on its own). Timeout 1 h;
                                     durations as 90, 90s, 40m, 1h30m. State changes go to standard error
  run-test ID FILE.gcode [--timeout S] [--logs DIR] [--start \"START_PRINT ...\"] [--gcode CMD]...
                                     waits for Klipper idle, runs the --gcode commands (SET_PIN PIN=Bed_Warp_Stabilisation
                                     VALUE=0), uploads the file - with --start in place of its own START_PRINT/PRINT_START line,
                                     or first - starts it, waits until it has ended, collects the logs into DIR (as `logs`,
                                     plus result.json), and prints the result: state (complete, cancelled, error,
                                     klipper-error, chip-crashed, off, timeout, not-ready, refused), seconds, print_seconds,
                                     errors seen (Klipper's error messages, its shutdown reason; a chip's crash first, and
                                     the record as chip_crash: the wait stops at once), the speed-up settings that were on.
                                     --fault \"PART=KIND [--at WHEN] [--for TIME]\"... and --faults PLAN.json set faults
                                     once the print has started (fault ID); --expect WORDS|usual [--within S, 60]: the state
                                     fault-caught (exit 0) when Klipper says them in time, else fault-missed (exit 2)
  logs ID DIR                        klippy.log and moonraker.log (from the printer, else from its storage), the serial
                                     console, every emulator's errors (*.err), motion.log, the start's log, the settings,
                                     the status and Klipper's messages, the run's chip-crash.json and its crash reports,
                                     into DIR, with manifest.json; running or off
  report ID [FILE.zip] [--list]      the printer report: one zip to attach to a bug report - versions, the hardware file
                                     and settings, the logs (each capped), the chips' states and crash reports, Klipper's
                                     messages - with private details taken out (user name and home folder, this
                                     computer's name, tokens and keys, Wi-Fi names and passwords, serial numbers, MAC and
                                     IP addresses, e-mail addresses: only what is listed is looked for). Never the
                                     programs, the disk image, screenshots or G-code files. Without FILE: into Documents,
                                     scribbler-report-ID-DATE.zip. --list: what would go in and what was taken out, nothing
                                     written. Running or off (then from what the last run left)
Snapshots, \"golden printers\" (kept in the work directory's snapshots; copy-on-write where the file system can):
  snapshot ID NAME [--note TEXT] [--took DURATION] [--speedups TEXT]
                                     save the switched-off printer exactly as it is: storage, chips' and units' flash and state,
                                     configuration, firmware copies, settings; with the date, the model, a note, how long it
                                     took to get the printer there (the time each printer made from it saves) and the speed-ups on
  snapshots [--json]                 the snapshots
  create NAME from=SNAPSHOT [key=value ...]
                                     a new printer from a snapshot: its own id and, at its first start, its own ports;
                                     key=value: settings, as `set`
  restore ID SNAPSHOT --yes          put a switched-off printer back as the snapshot (of its model); its name and ports stay
  snapshot-import FOLDER NAME [--note TEXT] [--took DURATION]
                                     a copy of a switched-off printer's folder made by hand, into the snapshots (read only)
  snapshot-delete NAME
Disk image (the printer's eMMC as a file; `set ID disk=FILE` chooses it):
  disk ID                            its disk image: where, its size, whether it is there, whether runs keep their changes
  disk ID copy                       copy the disk image into the printer's folder (copy-on-write where the file system
                                     can, else a whole copy, with 1 GB to spare) and make the copy its disk; the file it
                                     came from is left as it is. While the printer is off
Recipes (scripted setup steps, shipped with this program; a user's own in <work>/recipes/*.json):
  recipe list [--json] | recipe show ID
                                     the recipes: which models, what each starts from, its golden printer's name
  recipe run PRINTER ID [name=value ...] [--hidden] [--verbose]
                                     run a recipe's steps on a printer of yours (screen taps checked against the screen
                                     app's own log, installers over adb, G-code, controls); name=value: its parameters
  golden make ID [--model M] [--as NAME] [--replace] [--keep] [--with-base] [--adbd FILE] [--no-speedups] [--progress json] [name=value ...]
                                     make a golden printer from your own firmware: a new printer (or one from the golden
                                     printer the recipe starts from; --with-base makes that first), the recipe run on it,
                                     a snapshot taken, the printer deleted (--keep: kept). A failed run keeps the printer,
                                     switched off. --adbd: your own adb daemon for a new printer (else the one
                                     that comes with this program, as create's adb=on). Each run's log in <work>/recipe-logs
                                     Recipes for firmware built by others download it themselves: only a fixed release,
                                     pinned in the recipe by its SHA-256 and size (u1-extended: the project's tagged
                                     release; update_file=FILE installs your own file instead, unchanged).
                                     --no-speedups: the recipe's speed-ups (fast heating) left off. --progress json: one
                                     JSON object per line on standard output (the window's runner); while it is being made, the
                                     launcher lists it under \"Being created\"
  golden list                        each recipe's golden printer and whether it has been made
  lan ID [--via creality|moonraker] status | files | send FILE | upload FILE | print NAME | pause | resume | stop |
         gcode CMD | nozzle N | bed N
                                     ask the running printer over its network: through Moonraker where it has it
                                     (as Mainsail would), else Creality's service (as Creality Print would); which
                                     answers is in status's services, with its web page (Mainsail, Fluidd, Creality's).
                                     --via (or $SCRIBBLER_LAN_VIA): that service on a printer with both (the Hi, the K2
                                     family, the K3). Through Creality's, a change's ack says whether the printer
                                     reported it done
  The hardware file - machines/ID/hardware.json (format 3): boards, the parts on their connectors, the mechanics.
  Reference: docs/hardware-file.md. A printer of a model with a template, or drafted from its printer.cfg, runs from it.
  hw ID [check|json|--json]          show the machine: its template and what you changed, boards, chips and how each
                                     runs, every part with its connector or pin, marks, the lock, the config check.
                                     check: the same, exit 1 if the file has an error. json: the printer.json the file
                                     gives. --json: everything the Hardware page shows
  hw import printer.cfg [model=ID] [fw=FOLDER] [fw.CHIP=klipper.bin] [chip.CHIP=FAMILY] [board.CHIP=BOARD]
            [title=TEXT] [--out FILE]
                                     draft a hardware file from a printer's printer.cfg (which is only read). Each
                                     controller chip gets the library board whose connectors match its pins best -
                                     the match and the runner-up are shown - or, if nothing matches well, a bare
                                     chip with its parts on raw pins. A chip's family comes from its firmware
                                     (fw.CHIP=klipper.bin), its USB name, a comment in the file or chip.CHIP=FAMILY;
                                     a chip nobody can identify is left out and listed, the rest is still drafted.
                                     Values the config doesn't state are marked guessed, inferred or from-config,
                                     and sections that couldn't be turned into parts are listed as not read.
                                     model=ID and fw=FOLDER (a known model and its firmware files) add what that
                                     model knows
  hw ID review | confirm N|PATH ...|--all [MARK] | accept
                                     go through a drafted hardware file. review lists what the import wasn't sure
                                     of, least certain first, with the line in hardware.json and the printer.cfg
                                     line it came from. confirm settles an item (by its number or path, or
                                     everything with one mark: --all guessed); changing a marked value with `set`
                                     or `plug` settles it as well. accept ends the draft. None of this is required:
                                     a draft runs as it is, and `hw ID` shows \"Draft: from printer.cfg, not
                                     reviewed\" until you accept it
  hw ID adopt [--dry-run] | moves | run CHIP|all emulated|simulated [dict=FILE] [--unproven] [--now [--restart-klipper] [--during-print]]
                                     adopt: give a printer made by an earlier version its hardware file now (a start
                                     does the same by itself): its model's template where that is the same machine,
                                     byte for byte in printer.json; else a draft from its own printer.cfg; else the
                                     nearer of the two, marked as a draft with what differs listed. --dry-run: show
                                     what it would get and change nothing. moves: how the printer came to its file.
                                     run: how a chip runs - emulated (the device's
                                     actual firmware in an emulated processor: most accurate, about a core per chip) or
                                     simulated (our own translation of the firmware into scribbler's engine: fast, only
                                     as accurate as our translation) - written into
                                     hardware.json in place (comments and layout stay); `set ID chips=...`,
                                     `chip.NAME=...`, `run=simulated|emulated|mixed` and the Hardware dial do the same
                                     on such a printer. From the next whole start, or with --now at once while the
                                     printer runs: the chip's emulator is stopped and one of the other kind started on
                                     the same line with the same flash, the printer's computer keeps running, and
                                     Klipper loses the chip as when a real one is reset (FIRMWARE_RESTART brings it
                                     back; --restart-klipper does that afterwards). Refused while a print runs unless
                                     --during-print (the print stops); chips on USB or CAN: from the next start.
                                     --unproven: simulated on a model
                                     where simulated chips have not been seen through a print yet. dict=FILE (one
                                     chip): simulated with the dictionary of that firmware file, as for set above
  hw ID set PART key=value ... | plug PART WHERE | add NAME = TYPE on WHERE [key=value ...] | remove PART | rename PART NEW
  hw ID disable|enable PART|BOARD|BOARD.CHIP | history | undo | revert STAMP|template | --json
                                     editing a printer's own hardware.json by command, in place: comments, spacing and
                                     order of a hand-written file stay. Nothing is written unless the file then still
                                     reads and the machine can run; each change is kept (hw-history/, the newest 20)
                                     and the config check's line is printed after it. printer.cfg is never touched.
                                     set: a parameter of the part's type (hw ID --json lists them), on=, drives=,
                                     senses=, cfg=\"KLIPPER SECTION\", note=, at=JOINT:POS; key= takes a key out.
                                     plug: to another connector (main.TH0), a raw pin (main.mcu.PA8) or signal by signal
                                     (step=main.mcu.PA1,dir=main.mcu.PA2). add: a part in the one-line form, e.g.
                                     add case_fan = fan/fan on main.mcu.PA8 cfg=\"fan_generic case\". remove: out of
                                     the file (refused while something refers to it). rename: the name, and what refers
                                     to it; Klipper's section stays. disable: kept in the file, not built into the
                                     machine, as if unplugged - a part; or a board or one chip of a board, which takes
                                     its chips and every part on it with it (Klipper then finds no chip there and
                                     reports it); the printer's own computer cannot be disabled. history / undo / revert: the
                                     saves, back one save (again: one further), the file as a save or as the model's
                                     template has it. --json: the machine for a hardware page - boards, chips, parts
                                     with their values and what they may be, what is disabled, the config check
  hw ID replace PART TYPE [key=value ...] | board ROLE TYPE
                                     replace: a part of another type in the same place (a thermistor for another
                                     kind); where it is, what it drives or senses and its section stay, its values the
                                     new type has too are kept, the rest dropped - each said. board: another board in a
                                     board's place; the parts stay on the connectors of the same names, and a board
                                     that has no place for one is refused with the part and its line
  hw ID kits | add-kit KIT [ROLE=BOARD] [as=PREFIX] [boxes=N] [PART.KEY=VALUE ...] [--dry-run] | remove-kit KIT
                                     kits: parts that are fitted together (creality/k1-cfs-kit: the K1 Series CFS
                                     Upgrade Kit - its cutter lever, switch, chute and wiper, the USB cable and the CFS
                                     boxes on it). add-kit copies its parts into the printer's hardware.json, each an
                                     ordinary part afterwards (set, plug, remove...); the printer model's own figures
                                     where the kit has them (the K1 Max's). PART.KEY=VALUE: a part's value or where it
                                     goes (cutter_lever.x=34,46, cutter_switch.on=nozzle.nozzle.PA9 - the kit's other
                                     choices are listed when one is taken); boxes=0..4. remove-kit: its parts out again.
                                     On a printer with its own hardware file, `set ID cfs_kit=on|off`, `cfs=N` and
                                     `cfs_emulation=` change these parts. openams/cortex-bridge (the generic Raspberry Pi 3
                                     printer): a Cortex Bridge in a USB socket, Bambu's buffer, ams=ams-2-pro,ams-ht (up to
                                     four AMS, chained in that order; one AMS 2 Pro by default), a splitter and a cutter
                                     lever. Part by part: `hw ID add openams-bridge`, `hw ID add ams-2-pro` (or ams-1,
                                     ams-ht: at the end of the chain), `hw ID add cutter-lever`. On a running printer the
                                     bridge, and AMS units at the end of its chain, are plugged in and out at once.
                                     `hw ID ams-order ams2,ams1` cables the AMS units again in that order
  hw ID holder N X Y                 a Creator 5's tool holder N has moved to X, Y (bracket replaced or bumped). The
                                     firmware isn't told; `hw ID` shows where it thinks each holder is
  hw ID lint [--strict] [--all] [--json] | ack KEY|N|all | unack KEY|all | fix KEY|N|--all-from-config
                                     the config check, for a printer on its own hardware.json: what printer.cfg (and the
                                     files it includes; read as the printer left it, never written) expects on each chip
                                     pin, against what the hardware file has there. Findings in plain sentences with the
                                     section, file and line, the part concerned, and a key: NO START (Klipper would not
                                     start), WRONG (it would misbehave), DISABLED (a section needs a part the file keeps
                                     with \"enabled\": false), NOTHING (a pin with nothing on it), UNUSED (a part no section
                                     mentions), notes. A driver's microsteps are the one value taken from printer.cfg and
                                     are not judged. ack: the finding is known and meant - its key is kept in the file's
                                     \"ack\" list (written in place) and it is counted, not reported again; unack takes it
                                     back. fix: the HARDWARE FILE takes what printer.cfg says, for a finding with a
                                     one-step cure (a part moved to the pin, a figure, a polarity). The check also runs
                                     at each start and prints one line; it never stops a start unless asked: `start ID
                                     --strict`, or the setting lint=strict (lint=report: back). --strict here: exit 1 on
                                     a NO START or WRONG finding that is not acknowledged; --all: the acknowledged too
  hw ID export-config [PART ...|--all] [--out FILE]
                                     the printer.cfg lines its parts want - their pins,
                                     which way round, a thermistor's sensor_type - made from the config check's table:
                                     every part, or those named. Put them into printer.cfg yourself: scribbler never
                                     writes it. `hw ID lint` then says whether the two agree
  hw ID update [--dry-run|--check|--undo] [--json]
                                     the hardware update: when scribbler improves a printer's template or boards, the
                                     printer is offered the change (a start only says so). No option: applies it (the
                                     printer must be stopped; it takes effect at the next start). --dry-run: shows what
                                     changes, in plain words; --check: exit 100 when an update is available, 0 when up
                                     to date; --undo: puts back the file and lock as the last update found them. Your
                                     own edits stay and are listed
  hw ID update PATH|boards.NAME|all  takes the new value where the update kept yours, or the library's board where you
                                     edited this printer's copy in the lock
  hw ID backups                      the configuration files as they were before an early version of scribbler wrote to
                                     them, kept on this computer (scribbler no longer writes a printer's configuration)
  A printer made by an earlier version (it followed its printer.cfg, or had a format 1 machine file) is given its
  hardware file at its next start, by itself: its model's template where that is the same machine, else a draft
  from its own printer.cfg, with what differs listed. `hw ID moves` tells how a printer came to its file.
  parts [chips|boards|devices|KIND] [ID]
                                     the parts library: chip families, boards, devices (KIND: driver, accel, probe ...);
                                     with an ID, that part's file
  chips ID [status [CHIP]] [--json] | reset CHIP | power-cycle CHIP [--off-ms N] | boot CHIP
                                     the printer's controller chips one by one (the window's Chips view): what each is and
                                     how it is connected, emulated or simulated, the program it runs (file, size, SHA-256,
                                     the version in it, where it came from: the firmware package's own, or flashed on a
                                     date), and while the printer runs its state (running, in its boot loader, without
                                     power, shut down and why), Klipper's view of it, baud, clock, last reset and its
                                     cause, bytes. What cannot be known is shown with the reason. The actions are what a hand at the
                                     board would do, faithfully - Klipper loses the chip and reports it (FIRMWARE_RESTART
                                     brings it back): reset (its reset button), power-cycle (off for a second, on: memory lost;
                                     no power net is modelled, so only this chip goes - what shares its supply on the
                                     real board is listed), boot (reset into its boot loader where it has one that stays).
                                     Each is written to the printer's chip-actions.log. A chip that crashed: its state
                                     says how and why, and \"crash\" the diagnosis and its report (README: When a chip crashes)
  chips ID use CHIP STAMP|factory --now
                                     the chosen program of the chip's history at once, while the printer runs: the chip
                                     is held, its flash replaced, and let go - it starts that program; Klipper loses the
                                     chip and reports it, FIRMWARE_RESTART brings it back on it. For emulated chips, and
                                     simulated ones on a serial line (their model is rebuilt from the program's
                                     dictionary); where a chip cannot (status shows which, beforehand), you get a message
                                     and nothing is changed: without --now the program runs from the printer's next start.
  chips ID use-file CHIP FILE [--now]
                                     a program file that is not in the chip's history (a .bin image or an Intel HEX file)
                                     written into its flash as a programmer on its debug pins would - the printer's own
                                     updater is not run - at once with --now as above, else from the next start; it then
                                     is an entry of the chip's history
  chips ID debug CHIP [--port N] [--wait] [--elf FILE] | debug CHIP off | debug
                                     attach gdb to an emulated chip, like an SWD probe: starts QEMU's gdb server in the
                                     chip's emulator on 127.0.0.1 only (the first free port from 3333, or --port), while
                                     the chip keeps running. Prints the command to paste (gdb FILE.elf -ex \"target remote
                                     127.0.0.1:3333\"), with the program's ELF if scribbler knows one that matches it
                                     (--elf FILE, next to the program file, or next to a file given to use-file).
                                     --wait: reset the chip and hold it until gdb continues. Halting the chip stops its
                                     processor and clock, so Klipper may lose it as on a real board. off: stop the server
                                     (a halted chip runs again). No chip named: the chips being debugged. Simulated chips
                                     are refused. status shows the ports as chip_debug
                                     Every flash of a chip - by the printer's own software, or from use/use-file - shows up
                                     in the printer's chip-flashes.json, the run's log and status (chip_flash), and as a
                                     notification in the launcher
  chips ID history [CHIP] [--json] | use CHIP STAMP|factory | forget CHIP STAMP...|old
                                     the programs flashed into the printer's controller chips (by whatever software on
                                     the printer flashed them: SimpleAF's mcu update, a vendor's, DFU, a loader ...): one
                                     history per chip in the printer's folder, chip-flash/history/CHIP/ (history.json and
                                     a copy of each distinct program), begun at its first flash with the factory's program
                                     (by reference to the firmware package's file); a completed flash is added only if it
                                     differs from the newest entry, which is what the chip runs. use: that entry runs from
                                     the chip's next start (factory: the package's program, as before any flash); itself an
                                     entry if it differs. forget: entries deleted (old: all but the factory's and the
                                     newest; never the newest). use and forget only while the printer is off
  install-update ID FILE            on a Snapmaker U1 that is switched off: install the update file FILE the way an update
                                     on the printer does - both slots' boot and system partitions rewritten, the printer's own
                                     data (settings, calibrations, Wi-Fi, files) kept, the root file system's kept overlay
                                     cleared (adb, on a printer made with it, is put back). For Snapmaker's own updates of
                                     another version and for firmware built from them by others, which expects a printer
                                     that has run Snapmaker's: make the printer (or take one from=u1-stock), then install.
                                     `create NAME snapmaker-u1 FILE` makes a new, empty printer from such a file instead.
                                     The firmware's own updater works too (the screen's Local Update from a USB stick:
                                     `usb ID plug FILE`): it re-flashes the chips through their ROM's USB loader, writes
                                     the other boot slot and restarts, and the printer then starts from that slot.
                                     install-update is the quicker way, with the printer off.
                                     A FILE that was not built by Snapmaker gets a one-line note (\"note: this update
                                     file says it is ... It was not built by Snapmaker; scribbler uses it anyway.\")
                                     and is installed anyway - by create too, which adds that a printer made
                                     straight from such a file may not start; status then has firmware_says.
                                     This is judged by what the file says about itself (the version in its header, its packer,
                                     the version files in its root file system): no proof either way - an update file
                                     carries nothing that could prove who built it.
                                     Where the firmware runs an SSH server, its port 22 is at status's net_more \"22\".
                                     The recipe u1-extended does all this for the community's Extended Firmware
                                     (`golden make u1-extended`, from the golden printer u1-stock)
  delete ID
  run ID                             run the printer: start its emulators and stay running until it is switched off
Printers are kept in $SCRIBBLER_WORK (see `scribbler where`).";

fn pairs(args: &[String]) -> serde_json::Value {
    let mut v = serde_json::json!({});
    for a in args {
        if let Some((k, val)) = a.split_once('=') {
            v[k] = match val.parse::<f64>() {
                Ok(n) if val.parse::<i64>().is_ok() => serde_json::json!(n as i64),
                Ok(n) => serde_json::json!(n),
                Err(_) if val == "null" => serde_json::Value::Null,
                Err(_) => serde_json::json!(val),
            };
        }
    }
    v
}

/// A path as given on the command line, made whole against this shell's folder (the core may
/// run elsewhere: the file must be found from there too).
pub(crate) fn whole_path(p: &str) -> std::path::PathBuf {
    std::path::absolute(p).unwrap_or_else(|_| std::path::PathBuf::from(p))
}

/// `set`'s pairs, where `dict=FILE` after `chip.NAME=simulated` goes with that chip:
/// {"chip.NAME": "simulated dict=/whole/path/FILE"} (`simchips::parse_setting`); and
/// `chip.NAME.dict=FILE` names its file whole too.
fn chip_pairs(args: &[String]) -> Result<serde_json::Value> {
    let mut v = pairs(&args.iter().filter(|a| !a.starts_with("dict=")).cloned().collect::<Vec<_>>());
    for (i, a) in args.iter().enumerate() {
        let Some(file) = a.strip_prefix("dict=") else {
            if let Some((k, f)) =
                a.split_once('=').filter(|(k, f)| k.starts_with("chip.") && k.ends_with(".dict") && !f.is_empty() && *f != "null")
            {
                v[k] = serde_json::json!(whole_path(f).display().to_string());
            }
            continue;
        };
        let whole = whole_path(file).display().to_string();
        match i.checked_sub(1).and_then(|p| args[p].split_once('=')) {
            Some((k, kind)) if k == "chips" || k.starts_with("chip.") => v[k] = serde_json::json!(format!("{kind} dict={whole}")),
            _ => bail!("dict=FILE goes right after the chip it is for: set ID chip.NAME=simulated dict=FILE"),
        }
    }
    Ok(v)
}

fn show(v: &serde_json::Value) {
    println!("{}", serde_json::to_string_pretty(v).unwrap_or_default());
}

fn main() {
    scribbler_core::paths::i_am_the_cli();
    let args: Vec<String> = std::env::args().skip(1).collect();
    if let Err(e) = go(&args) {
        eprintln!("scribbler: {e:#}");
        std::process::exit(1);
    }
}

fn go(args: &[String]) -> Result<()> {
    let cmd = args.first().map(String::as_str).unwrap_or("");
    let id = || -> Result<Machine> {
        match args.get(1) {
            Some(id) => Machine::open(id),
            None => bail!("which printer? (scribbler list)"),
        }
    };
    match cmd {
        "version" | "--version" | "-V" => {
            println!("scribbler {} ({} {})", env!("CARGO_PKG_VERSION"), std::env::consts::OS, std::env::consts::ARCH);
        }
        "list" => {
            for m in machine::list() {
                let running = m.running();
                // a chip of the run that crashed, after the name, with a "!" to grep for
                let mut crash = serde_json::json!({});
                if running {
                    scribbler_core::crash::add_to_summary(&mut crash, &m.run_dir());
                }
                let c = &crash["chip_crash"];
                let note = match c["kind"].as_str() {
                    Some("loop") => {
                        format!("  ! chip \"{}\" {}", c["klipper_name"].as_str().unwrap_or(""), c["short"].as_str().unwrap_or(""))
                    }
                    Some(_) => {
                        format!("  ! chip \"{}\" crashed: {}", c["klipper_name"].as_str().unwrap_or(""), c["short"].as_str().unwrap_or(""))
                    }
                    None => String::new(),
                };
                // (one of its chips running by itself: `board`)
                let board = if running { None } else { scribbler_core::runner::alone::state(&m) };
                let note = match &board {
                    Some(b) => format!(
                        "{note}  (chip \"{}\" running by itself, on {})",
                        b["chip"].as_str().unwrap_or("?"),
                        b["line"].as_str().unwrap_or("?")
                    ),
                    None => note,
                };
                println!(
                    "{:<24} {:<16} {}  {}{note}",
                    m.id,
                    m.model()["name"].as_str().unwrap_or("?"),
                    if running {
                        "running"
                    } else if board.is_some() {
                        "board  "
                    } else {
                        "off    "
                    },
                    m.name()
                );
            }
        }
        "models" => {
            let all = args.iter().any(|a| a == "--all");
            for m in machine::models_listed().as_array().into_iter().flatten() {
                if !all && m["state"] != "works" {
                    continue;
                }
                if m["can_make"] != true {
                    println!(
                        "{:<16} {:<16} {:<9} {}",
                        m["id"].as_str().unwrap_or(""),
                        m["name"].as_str().unwrap_or(""),
                        m["state"].as_str().unwrap_or(""),
                        m["why"].as_str().unwrap_or("")
                    );
                    continue;
                }
                // a printer with several firmware lines: which this one is
                let line = match (m["lines"].is_array(), m["line"].as_str()) {
                    (true, Some(l)) => format!("; firmware line {l}"),
                    _ => String::new(),
                };
                println!(
                    "{:<16} {:<16} {:<9} firmware {}{line}",
                    m["id"].as_str().unwrap_or(""),
                    m["name"].as_str().unwrap_or(""),
                    m["state"].as_str().unwrap_or(""),
                    if m["firmware_at_hand"] == true {
                        "ready"
                    } else if m["can_fetch"] == true {
                        "can be downloaded"
                    } else {
                        "missing"
                    }
                );
            }
        }
        "os" => {
            let Some(model) = args.get(1).filter(|a| !a.starts_with("--")) else { bail!("os MODEL [--json]") };
            let list = scribbler_core::os_choice::choices(model)?;
            if args.iter().any(|a| a == "--json") {
                show(&serde_json::json!(list));
            } else {
                let name = machine::model(model).and_then(|m| m["name"].as_str().map(str::to_string)).unwrap_or_default();
                for l in scribbler_core::os_choice::describe(&name, &list, model) {
                    println!("{l}");
                }
            }
        }
        "timing" => {
            let value = |flag: &str| args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1));
            let secs = value("--seconds").and_then(|s| s.parse().ok()).unwrap_or(10);
            let guest = value("--guest").map(std::path::PathBuf::from);
            scribbler_core::timing::report(args.iter().any(|a| a == "--emulators"), secs, guest.as_deref(), &mut std::io::stdout())?;
        }
        "doctor" => setup::doctor(args)?,
        "fetch" => setup::fetch(args)?,
        "setup" => setup::setup(args)?,
        "where" => {
            println!("{}", scribbler_core::paths::work().display());
            if args.iter().any(|a| a == "--tools") {
                for name in ["qemu-system-mipsel", "qemu-system-arm", "qemu-system-aarch64", "qemu-system-riscv64"] {
                    match scribbler_core::paths::emulator(name) {
                        Ok(p) => println!("emulator {name}: {}", p.display()),
                        Err(e) => println!("emulator {name}: not found ({e})"),
                    }
                }
                println!("debugfs: {}", scribbler_core::paths::tool("debugfs").display());
                for l in scribbler_core::developer::report() {
                    println!("{l}");
                }
            }
        }
        "create" if args.iter().skip(2).any(|a| a.starts_with("from=")) => jobs::create_from(args, pairs)?,
        "create" => {
            let (Some(name), Some(model)) = (args.get(1), args.get(2)) else {
                bail!("create NAME MODEL [IMAGE|DUMPS] [os=ID] [boot=factory|nocryboot] [shell=on] [adb=on|ADBD] [without=LINK,LINK...] [chips=DIR] [run=simulated|emulated|mixed]")
            };
            // --unproven: run=simulated on a model where simulated chips haven't been seen through a print yet
            let unproven = args[3..].iter().any(|a| a == "--unproven");
            let (options, image): (Vec<String>, Vec<String>) =
                args[3..].iter().filter(|a| *a != "--unproven").cloned().partition(|a| a.contains('=') && !Path::new(a).exists());
            let mut chosen = serde_json::json!({});
            // the two dials (print=accurate|balanced|fast, hardware=emulated|mixed|simulated): set once it is made
            let mut dials = serde_json::json!({});
            // run=simulated|emulated|mixed: how the controller chips run (not given: a model with a hardware template gets
            // its chips simulated where that is proven - `hw::netlist::adopt::at_create`; other models as before)
            let mut run = None;
            for o in &options {
                let (k, v) = o.split_once('=').unwrap();
                if k == "run" {
                    run = Some(v.to_string());
                } else if scribbler_core::tweaks::dial_of(k, &serde_json::json!(v)).is_some() {
                    dials[k] = serde_json::json!(v);
                } else {
                    chosen[k] = serde_json::json!(v);
                }
            }
            let id = machine::create_with(name, model, image.first().map(Path::new), &chosen, &|l| println!("{l}"))?;
            scribbler_core::hw::netlist::adopt::at_create_with(&mut Machine::open(&id)?, run.as_deref(), unproven, &|l| println!("{l}"))?;
            if dials.as_object().is_some_and(|d| !d.is_empty()) {
                Machine::open(&id)?.set_settings(&dials)?;
            }
            println!("made: {id}");
        }
        "install-update" => {
            let Some(file) = args.get(2) else { bail!("install-update ID FILE") };
            machine::install_update(&mut id()?, Path::new(file), &|l| println!("{l}"))?;
        }
        "start" => {
            // --strict: a printer on its hardware file is not started while the config check finds a
            // problem that is not acknowledged (`hw ID lint`); for tests and recipes that want certainty
            match args.get(2).map(String::as_str) {
                None => {}
                Some("--strict") => std::env::set_var("SCRIBBLER_LINT", "strict"),
                Some(other) => bail!("start ID [--strict]: not \"{other}\""),
            }
            if let Some(note) = id()?.start()? {
                println!("{note}");
            }
        }
        "window" => {
            // close (hide) or reopen a printer's window in the running launcher; the printer is
            // left as it is (running or off). Nothing to do when no launcher is open.
            let m = id()?;
            match args.get(2).map(String::as_str) {
                Some("close") => scribbler_core::recipe::ask_launcher("--close", &m.id),
                Some("open") => scribbler_core::recipe::ask_launcher("--show", &m.id),
                _ => bail!("window ID close|open"),
            }
        }
        "stop" => id()?.stop()?,
        "pause" => id()?.pause(true)?,
        "resume" => id()?.pause(false)?,
        "freeze" => jobs::freeze(args)?,
        "thaw" => jobs::thaw(args)?,
        "status" => {
            let m = id()?;
            let mut s = m.status();
            // the ways to its adb service, the network one tried now
            s["adb_paths"] = scribbler_core::adb::probe(&m);
            // frozen by `scribbler freeze`: its whole virtual clock is paused until it is thawed
            if let Some(until) = scribbler_core::tools::frozen_until(&m) {
                s["frozen"] = serde_json::json!(true);
                s["frozen_auto_thaw_in"] = serde_json::json!((until - scribbler_core::tools::unix_now()).max(0.0));
            }
            // one of its chips running by itself (`board`)
            if let Some(b) = scribbler_core::runner::alone::state(&m) {
                s["board"] = b;
            }
            // a crashed chip: one line on stderr, above the JSON, for a person
            for c in s["chip_crashes"].as_array().into_iter().flatten() {
                eprintln!("scribbler: {} - see {}", scribbler_core::crash::status_line(c), c["report"].as_str().unwrap_or(""));
            }
            show(&s);
        }
        "hardware" => show(&id()?.hardware()),
        "control" => id()?.control(&args[2..].join(" "))?,
        "clear-bed" => println!("{}", scribbler_core::bedclear::cli(&id()?)?),
        "fault" => faults::run(&id()?, &args[2.min(args.len())..])?,
        "vib" => show(&scribbler_core::vib::cli(&id()?, &args[2..])?),
        "plastic" => {
            // (export, ringing and wall of a recording given with --raw need no printer: `plastic export FILE --raw RAW`)
            match id() {
                Ok(m) => show(&scribbler_core::plastic::cli(Some(&m), &args[2..])?),
                Err(_) if matches!(args.get(1).map(String::as_str), Some("export" | "ringing" | "wall")) => {
                    show(&scribbler_core::plastic::cli(None, &args[1..])?)
                }
                Err(e) => return Err(e),
            }
        }
        "capture" => {
            // (decoder, and export or messages of a capture's folder, need no printer)
            let (m, rest) = match id() {
                Ok(m) => (Some(m), &args[2..]),
                Err(_) if matches!(args.get(1).map(String::as_str), Some("decoder" | "export" | "messages")) => (None, &args[1..]),
                Err(e) => return Err(e),
            };
            show(&scribbler_core::capture::cli(m.as_ref(), rest)?)
        }
        "shaper-ab" => {
            let code = scribbler_core::shaper_ab::cli(&args[1..])?;
            use std::io::Write;
            let _ = std::io::stdout().flush();
            std::process::exit(code);
        }
        "mods" => show(&id()?.mods()),
        "mod" => {
            let Some(m) = args.get(2) else { bail!("mod ID MOD [key=value ...]") };
            id()?.set_mod(m, true, pairs(&args[3..]))?;
        }
        "unmod" => {
            let Some(m) = args.get(2) else { bail!("unmod ID MOD") };
            id()?.set_mod(m, false, serde_json::Value::Null)?;
        }
        "set" => id()?.set_settings(&chip_pairs(&args[2..])?)?,
        "tweaks" => tweaks::list(args)?,
        "tweak" => tweaks::set(args, pairs)?,
        "log" => println!(
            "{}",
            id()?.log(args.get(2).map(String::as_str).unwrap_or("klippy"), args.get(3).and_then(|n| n.parse().ok()).unwrap_or(60))
        ),
        "files" => show(&id()?.files()),
        "upload" => {
            let Some(f) = args.get(2) else { bail!("upload ID FILE") };
            println!("stored as {}", id()?.upload(Path::new(f))?);
        }
        "gcode" => {
            if args.len() < 3 {
                bail!("gcode ID COMMAND")
            }
            show(&id()?.gcode(&args[2..].join(" "))?);
        }
        "messages" => jobs::messages(&id()?.id, args.iter().any(|a| a == "--follow"))?,
        "report" => jobs::report(&id()?, &args[2.min(args.len())..])?,
        "lan" => {
            // --via creality|moonraker: that service, whatever else the printer has (as $SCRIBBLER_LAN_VIA)
            let mut rest: Vec<String> = args[2.min(args.len())..].to_vec();
            let mut via = std::env::var("SCRIBBLER_LAN_VIA").unwrap_or_default();
            if let Some(i) = rest.iter().position(|a| a == "--via") {
                let Some(v) = rest.get(i + 1) else { bail!("lan ID --via creality|moonraker ...") };
                via = v.clone();
                rest.drain(i..i + 2);
            }
            let Some(action) = rest.first() else {
                bail!("lan ID [--via creality|moonraker] status|files|send FILE|upload FILE|print NAME|pause|resume|stop|gcode CMD|nozzle N|bed N")
            };
            show(&id()?.lan_via(action, &rest[1..].join(" "), &via)?);
        }
        "describe" => bail!(
            "`describe` has been removed. To read a printer.cfg, use `scribbler hw import PRINTER.CFG [model=ID] [fw=FOLDER]` \
             (it prints a hardware file, or writes one with --out FILE). To see the printer.json a printer's hardware file \
             gives, use `scribbler hw ID json`"
        ),
        "hw" if args.get(1).map(String::as_str) == Some("import") => hwimport::run(&args[2..])?, // (F5: no printer yet)
        "hw" => hw::run(&mut id()?, &args[2.min(args.len())..])?,
        "chips" => chips::run(&id()?, &args[2.min(args.len())..])?,
        "parts" => {
            use scribbler_core::hw::library;
            let kind = args.get(1).map(String::as_str).unwrap_or("");
            if let Some(one) = args.get(2) {
                let folder = if library::KINDS.contains(&kind) { kind.to_string() } else { "devices".to_string() };
                let id = if folder == "devices" && !library::KINDS.contains(&kind) { format!("{kind}/{one}") } else { one.clone() };
                let Some(p) = library::get(&folder, &id).or_else(|| library::get(&folder, one)) else {
                    bail!("no part \"{one}\" among {kind}")
                };
                show(p);
                return Ok(());
            }
            let list = library::list(kind);
            if list.is_empty() {
                bail!(
                    "no parts of kind \"{kind}\": chips, boards, devices, or a device kind ({})",
                    library::list("devices")
                        .iter()
                        .filter_map(|(id, _)| id.split('/').next())
                        .fold(Vec::<&str>::new(), |mut a, k| {
                            if !a.contains(&k) {
                                a.push(k)
                            }
                            a
                        })
                        .join(", ")
                );
            }
            for (id, p) in list {
                println!("{id:40} {}", p["name"].as_str().unwrap_or(""));
            }
        }
        "console" => console::run(&id()?, args.get(2).map(String::as_str).unwrap_or("console"))?,
        "adb" if args.len() > 2 => {
            use std::io::Write;
            // output and errors as they come, each to its own; the command's exit status is this
            // program's where the daemon tells it (nocry-adbd; android-tools' adbd does not: 0)
            let status = scribbler_core::adb::Connection::to(&id()?)?.exec(&args[2..].join(" "), &mut |err, b| {
                let _ = if err {
                    std::io::stderr().write_all(b)
                } else {
                    std::io::stdout().write_all(b).and_then(|_| std::io::stdout().flush())
                };
            })?;
            if let Some(s) = status.filter(|s| *s != 0) {
                std::process::exit(s);
            }
        }
        "adb" => console::run(&id()?, "adb")?,
        "adb-line" => println!("{}", scribbler_core::adb::line(&id()?, args.get(2).map(String::as_str).unwrap_or("status"))?),
        "ls" => files::ls(&id()?, args.get(2).map(String::as_str).unwrap_or("/"))?,
        "push" => files::push(&id()?, &args[2.min(args.len())..])?,
        "pull" => files::pull(&id()?, &args[2.min(args.len())..])?,
        "rm" => files::rm(&id()?, &args[2.min(args.len())..])?,
        "mv" => files::mv(&id()?, &args[2.min(args.len())..])?,
        "mkdir" => files::mkdir(&id()?, &args[2.min(args.len())..])?,
        "usb" => usb::run(args)?,
        "attach" | "detach" => attach::run(args)?,
        // OpenAMS's Cortex Bridge and its AMS units, as the running bridge reports them
        "ams" => {
            for l in scribbler_core::openams::report(&id()?)? {
                println!("{l}");
            }
        }
        "can" => can::run(args)?,
        "sound" => {
            // the tones the printer's buzzers have made since it was switched on; --follow: and those to come;
            // --wav FILE: the same as a sound file (the silences between them cut to a quarter second)
            let m = id()?;
            let run = m.run_dir();
            if let Some(file) = args.iter().position(|a| a == "--wav").and_then(|i| args.get(i + 1)) {
                let t = scribbler_core::sound::tones_of(&run);
                std::fs::write(file, scribbler_core::sound::wav(&t, 48000, 250.0))?;
                println!("{} tones in {file}", t.len());
            } else if args.iter().any(|a| a == "--json") {
                show(&serde_json::json!(scribbler_core::sound::tones_of(&run)
                    .iter()
                    .map(|t| serde_json::json!({
                    "source": t.source, "hz": t.hz, "duty": t.duty, "at_ms": t.machine_ms, "ms": t.ms, "here_ms": t.here_ms}))
                    .collect::<Vec<_>>()));
            } else {
                let mut log = scribbler_core::sound::Log::new(&run, false);
                let mut events = log.poll();
                let mut said = 0;
                loop {
                    let t = scribbler_core::sound::tones(&events);
                    // (a tone still sounding is said when it has ended)
                    while said < t.len() && (t[said].ms.is_some() || !args.iter().any(|a| a == "--follow")) {
                        println!("{}", scribbler_core::sound::tone_line(&t[said]));
                        said += 1;
                    }
                    if !args.iter().any(|a| a == "--follow") {
                        break;
                    }
                    std::thread::sleep(std::time::Duration::from_millis(100));
                    events.extend(log.poll());
                }
            }
        }
        "delete" => {
            let m = id()?;
            // (a disk image outside the printer's folder is not deleted with it: `diskimage`)
            let kept = (!scribbler_core::diskimage::in_folder(&m.meta["settings"])).then(|| m.image());
            m.delete()?;
            if let Some(k) = kept {
                println!("its disk image {} is outside its folder and was kept", k.display());
            }
        }
        "disk" => match args.get(2).map(String::as_str) {
            None => {
                let m = id()?;
                show(&scribbler_core::diskimage::status(&m, m.running()));
            }
            Some("copy") => {
                let mut m = id()?;
                scribbler_core::diskimage::copy_into_folder(&mut m, &|l| println!("{l}"))?;
            }
            Some(other) => bail!("disk ID [copy] (not \"{other}\"); to choose another disk image: scribbler set ID disk=FILE"),
        },
        "wait" => jobs::wait(args)?,
        "touch" => jobs::touch(args)?,
        "run-test" => jobs::run_test(args)?,
        "logs" => jobs::logs(args)?,
        "snapshot" => jobs::snapshot(args)?,
        "snapshots" => jobs::snapshots(args)?,
        "snapshot-import" => jobs::snapshot_import(args)?,
        "snapshot-delete" => jobs::snapshot_delete(args)?,
        "restore" => jobs::restore(args)?,
        "recipe" => recipes::recipe(args)?,
        "golden" => recipes::golden(args)?,
        "run" => scribbler_core::runner::run(&id()?)?,
        "board" => board::board(&id()?, &args[2..])?,
        "board-run" => scribbler_core::runner::alone::run(&id()?)?,
        _ => {
            println!("{USAGE}");
            if !matches!(cmd, "" | "help" | "--help" | "-h") {
                std::process::exit(2);
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dict_goes_with_the_chip_before_it() {
        let args = |a: &[&str]| a.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        let whole = whole_path("k.hex").display().to_string();
        assert_eq!(
            chip_pairs(&args(&["chip.mcu=simulated", "dict=k.hex", "fast_heat=on"])).unwrap(),
            serde_json::json!({"chip.mcu": format!("simulated dict={whole}"), "fast_heat": "on"})
        );
        assert_eq!(chip_pairs(&args(&["chip.mcu.dict=k.hex"])).unwrap(), serde_json::json!({"chip.mcu.dict": whole}));
        assert_eq!(chip_pairs(&args(&["chip.mcu.dict=null"])).unwrap(), serde_json::json!({"chip.mcu.dict": null}));
        // (alone, or after something else: said)
        assert!(chip_pairs(&args(&["dict=k.hex"])).is_err() && chip_pairs(&args(&["fast_heat=on", "dict=k.hex"])).is_err());
        assert!(whole_path("k.hex").is_absolute());
    }
}
