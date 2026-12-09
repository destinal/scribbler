# Bringing up a new printer

This guide is for a person who wants a printer in scribbler that scribbler does not have yet.
It goes through the work in order, by hand, with the commands to type and what to look for.

One printer is followed all the way through as the example: the **QIDI Plus 4**. It was brought
up with these steps in December 2026. Its outputs are real, shortened where they are long. Where
the Plus 4 went wrong, the guide says so, because your printer will go wrong in similar ways.

Two kinds of work come up, and the guide keeps them apart:

- **Hand work.** Reading firmware, writing the hardware file, starting the printer, reading what
  fails. Anyone who can use a terminal can do it. Most of this guide is hand work.
- **Emulator development.** Writing C for QEMU: a new computer board, a new chip, a new sensor.
  Each place where the Plus 4 needed it is marked **Emulator development**, with what was
  written and how big it was. If your printer needs it and you cannot write it, stop there and
  open an issue with what you found. What you found is most of the work.

The hardware file itself is described in [hardware-file.md](hardware-file.md). This guide links
to it and does not repeat it.

## Contents

1. [What you need](#1-what-you-need)
2. [Looking inside an image safely](#2-looking-inside-an-image-safely)
3. [The printer's computer](#3-the-printers-computer)
4. [The chips and their firmware](#4-the-chips-and-their-firmware)
5. [The hardware file: import, review, fix, accept](#5-the-hardware-file-import-review-fix-accept)
6. [Boards and connectors](#6-boards-and-connectors)
7. [The first start, and reading what fails](#7-the-first-start-and-reading-what-fails)
8. [Proving it](#8-proving-it)
9. [A shipped model, or a printer of your own](#9-a-shipped-model-or-a-printer-of-your-own)
10. [Checklist](#10-checklist)

## 1. What you need

A Klipper printer has two kinds of firmware, and you need both.

**The computer's system.** The printer's own Linux, with Klipper, Moonraker and the screen's
program on it. It comes in one of these forms:

| Form | What it is | Good for |
|---|---|---|
| A whole-disk image (`.img`) | Every byte of the eMMC or SD card | The best start. It boots as it is. |
| An update package | The files one update changes | Useful beside an image. Rarely enough alone. |
| A dump of your own printer | The eMMC read out with a card reader | As good as an image, and it has your calibration. |

**The chips' firmware.** Each controller chip (the mainboard's, the tool head's) runs a Klipper
program of its own, about 30 KiB. Look for it in this order:

1. Inside the image or the update (`find . -name '*.bin'`, and Klipper's `out/` folder).
2. On the maker's download page.
3. Read out of the real chip (see [gd32dump.md](gd32dump.md) for one way).
4. Built from Klipper's source at the version the image's Klipper has.

You also need the printer's `printer.cfg`. It is in the image.

> **The Plus 4.** QIDI publishes a whole-disk image, `PLus4_2024_6_29.7z` (1.6 GB), in a Google
> Drive folder linked from its wiki page "flash-emmc". It unpacks to a 6.4 GB `.img`. QIDI
> publishes updates too (`Plus4_v2.1.3.rar`).
>
> The chips' firmware was the hard part. It is not in the image and not in the update. QIDI does
> not publish it. A community project (FreeDi) publishes builds of a newer Klipper, and they
> turned out not to work with the image's Klipper (see step 7). In the end both programs were
> built from Klipper's source: way 4.

Firmware is the maker's. Do not put it in the repository or in an issue. scribbler never ships
firmware; a model's entry says where the user gets it.

## 2. Looking inside an image safely

Treat everything you download as untrusted. You only need to **read** it.

- Give each download its own new, empty folder.
- Never run anything from it on your computer. Not its scripts, not its programs.
- Do not mount it if you can avoid it. `7z` reads partition tables, FAT and ext4 without
  mounting and without root.
- Keep your own scripts in another folder, and run Python that reads the files with
  `python3 -I`.
- Leave password and key files alone. You do not need them.

List the partitions:

```
$ 7z l PLus4_2024_6_29.img
   Date      Time    Attr         Size   Compressed  Name
                    .....    268435456    268435456  0.fat
                    .....   6071255040   6071255040  1.img
```

Two partitions: a small FAT one and a big one. Take them out, each into its own folder, and list
the small one:

```
$ 7z x -oparts PLus4_2024_6_29.img
$ 7z l parts/0.fat
  ...  Image
  ...  uInitrd
  ...  dtb/rockchip/rk3328-roc-cc.dtb
  ...  extlinux/extlinux.conf
```

That is a boot partition: a kernel, a RAM disk, a device tree, and a file that says how to start
them. Read that file:

```
$ 7z x -oboot parts/0.fat extlinux/extlinux.conf && cat boot/extlinux/extlinux.conf
label Armbian
  kernel /Image
  initrd /uInitrd
  fdt /dtb/rockchip/rk3328-roc-cc.dtb
  append root=UUID=5dcae443-... rootflags=data=writeback rw ... net.ifnames=0
```

Then take what you need out of the big partition. Do not unpack all of it:

```
$ 7z l parts/1.img > root.lst                 # the whole file list, to search in
$ 7z x -oroot parts/1.img home/mks/printer_data/config home/mks/klipper etc/systemd/system
```

What to find, and where the Plus 4 had it:

| What | How to find it | The Plus 4 |
|---|---|---|
| The Linux user and the Klipper folders | `grep printer.cfg root.lst` | `/home/mks/printer_data/config/printer.cfg` |
| Klipper's version | `cat root/home/mks/klipper/.git/HEAD` | commit `96ab9069`, which is v0.12.0-65 |
| The maker's own Klipper modules | Compare the names in `klippy/extras` with the same folder of Klipper at that commit | `qdprobe.py`, `chamber_fan.py`, a changed `smart_effector.py` |
| Services | `ls root/etc/systemd/system` | `klipper`, `moonraker`, `makerbase-client` (the screen's program) |
| The serial ports | `grep -n serial printer.cfg` | `/dev/ttyS2` for `[mcu]`, `/dev/ttyS0` for `[mcu U_1]` |
| The screen | Look at what the screen's service starts | `xindi`, which talks to a serial screen on `/dev/ttyS1` |
| Chip firmware | `grep -i '\.bin$' root.lst` | None |
| How the chips are updated | `strings` on the screen's program | `/root/hid-flash /root/klipper.bin ttyS0` |

Write down what you find as you go. You will need every line of that table later.

## 3. The printer's computer

Find out what the computer is, then whether scribbler has it.

The device tree says what it is. Turn it into text and read the top:

```
$ dtc -I dtb -O dts boot/dtb/rockchip/rk3328-roc-cc.dtb 2>/dev/null | grep -m2 -E 'model|compatible'
	compatible = "firefly,roc-rk3328-cc", "rockchip,rk3328";
	model = "Makerbase mks-pi";
```

A Rockchip RK3328. Now look at what scribbler has:

```
$ scribbler models --all
$ grep '"family"' host/core/src/boards.json
```

**If scribbler has the computer**, you are in luck. A printer on a BigTreeTech CB1 (Allwinner
H616) starts as the model `generic-cb1`, and this step is done. Go to step 4.

**If it does not**, the printer cannot start until somebody writes that computer. This is the
biggest piece of a bring-up, and it is not hand work.

> **Emulator development: the Plus 4's RK3328.** scribbler had no RK3328. A new machine was
> written, `qemu/hw/arm/rk3328.c`, about 500 lines of C. It reuses the parts another Rockchip
> board (the RK3562) already had: the SD/eMMC controller and the I2C controller.
>
> The way to write one is to read the image's own device tree, node by node, and give the kernel
> what it will not start without. Everything else is left out, and the kernel carries on when a
> driver finds nothing.
>
> | Modelled | Not modelled |
> |---|---|
> | Four Cortex-A53 cores, the interrupt controller, the timer | The Ethernet controller and its PHY |
> | Clock and reset registers (clocks are always "ready") | HDMI and the display controller |
> | Three UARTs (`ttyS0` to `ttyS2`) | The GPU, sound, the temperature sensor |
> | GPIO, I2C, and the RK805 power chip on it | The USB OTG port and USB 3 |
> | eMMC, and an empty SD slot | SPI, PWM, the watchdog |
> | Two USB host controllers | Wi-Fi |
>
> One thing in that table is less faithful than the real printer and you should know it: the
> real Plus 4 has an Ethernet socket. The emulated one gets its network through a USB Ethernet
> adapter instead, because the Ethernet controller is not written.
>
> The host program needed a little too. The image starts by an `extlinux.conf` file, which
> scribbler had not met. It now reads the kernel, RAM disk, device tree and command line out of
> the boot partition by that file, as U-Boot does (`host/core/src/extlinux.rs`).

How to tell the computer is up, before any chip exists: Moonraker answers. A model can be
marked `"controllers": "absent"` in `models.json` while you work on this step. The board then
runs alone.

```
$ scribbler create plus4-a qidi-plus4
$ scribbler start plus4-a
$ curl -s http://127.0.0.1:PORT/printer/info        # PORT: "moonraker_port" in `scribbler status plus4-a`
{"result": {"state": "startup", "state_message": "Printer is not ready ...", "hostname": "mkspi",
 "software_version": "v0.12.0-65-g96ab9069-dirty", ...}}
```

`startup` is right at this point. Klipper is running and waiting for chips that are not there.
Be patient: on a busy computer the Plus 4 needs about two minutes to get this far.

## 4. The chips and their firmware

For each `[mcu]` section of `printer.cfg` you need four facts: what chip it is, how fast its
clock is, which serial line it uses, and at what speed. All four are in the firmware itself,
because every Klipper program carries a dictionary that describes it.

`scribbler hw import` reads the dictionary for you (step 5). To see it yourself, look at the
text Klipper prints when it connects, or read `out/klipper.dict` if you built the program:

```
$ python3 -c "import json;d=json.load(open('klipper-plus4-mainboard.dict'));print(d['version']);print(d['config'])"
v0.12.0-65-g96ab90694
{'CLOCK_FREQ': 84000000, 'MCU': 'stm32f401xc', 'RESERVE_PINS_serial': 'PA10,PA9', 'SERIAL_BAUD': 500000, ...}
```

| | Mainboard chip (`U_1`) | Tool head chip (`mcu`) |
|---|---|---|
| `MCU` | `stm32f401xc` | `stm32f103xe` |
| `CLOCK_FREQ` | 84 MHz | 72 MHz |
| Serial pins | PA10, PA9 | PB7, PB6 |
| `SERIAL_BAUD` | 500000 | 500000 |
| The computer's port | `/dev/ttyS0` | `/dev/ttyS2` |

Makers and communities often call a chip by another name. QIDI calls the mainboard chip an
"STM32F402", and `printer.cfg` calls the tool head's a "GD32". Go by the dictionary.

**Where the program starts.** A program that sits behind a boot loader is built to run from
an address above the start of the flash. You need that address if the chip is emulated. The
first eight bytes of the file do not tell you; this does:

```
$ python3 -I - klipper.bin <<'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
default = struct.unpack('<16I', d[:64])[2] & ~1          # the handler most vectors point at
print([hex(default - o) for o in range(0, len(d) - 1, 2)
       if d[o:o+2] == b'\xfe\xe7' and (default - o) % 0x400 == 0])
EOF
['0x8002000']
```

It looks for the endless loop that Klipper's unused interrupts jump to, and works back to where
the file must start. The Plus 4's tool head program starts at `0x08002000` (an 8 KiB boot
loader), its mainboard program at `0x08008000` (32 KiB).

**Does scribbler have the chips?**

```
$ ls host/core/parts/chips/         # one file for each chip family; "simulated" and "emulator" say how it can run
```

A chip can run in two ways, and [hardware-file.md](hardware-file.md#run-modes) explains them.
*Emulated*: the real program runs in an emulated processor. *Simulated*: scribbler's own model
of Klipper's firmware answers in its place. Simulated needs much less from scribbler, so a new
chip family usually arrives simulated first.

> **The Plus 4's chips.**
>
> *Tool head, STM32F103: emulated.* scribbler already had this family. **Emulator
> development**, small: the model listened for Klipper on another UART than this board uses, so
> a switch was added for it (about 20 lines).
>
> *Mainboard, STM32F401: simulated first.* scribbler had no STM32F4 at all. **Emulator
> development**, small: the simulated chip learned the F401's analogue pins (about 30 lines),
> and the library got a chip file, `host/core/parts/chips/stm32f401.json`. So for the bring-up,
> scribbler's model of the mainboard program ran, not the program itself. An emulated STM32F4
> is a new chip model, a large piece of work, and it came later: `qemu/hw/arm/stm32f4.c`
> (about 1400 lines: clocks, flash, ports, serial ports, SPI, converters, timers, watchdog),
> plus a model of the software SPI bus the board's two TMC2240 drivers sit on. Now the real
> mainboard program can run too (`scribbler hw ID run U_1 emulated`); a new Plus 4 still
> starts with that chip simulated.
>
> *The thermocouple.* The Plus 4 reads its hot end through a MAX6675 chip, not a thermistor.
> scribbler had no such part. **Emulator development**, small: a MAX6675 model (about 50 lines)
> and a part type, `thermocouple/max6675`. It works on an emulated chip only.

**Building the firmware yourself.** When you have no program for a chip, build one from
Klipper's source, at the same version as the image's Klipper:

```
$ tools/build-klipper-generic.sh plus4-mainboard 96ab906946ed558b961a7d8e0e56fb6aebf15316
built: .../cache/klipper-generic/klipper-plus4-mainboard.bin (Klipper v0.12.0-65-g96ab90694)
$ tools/build-klipper-generic.sh plus4-toolhead 96ab906946ed558b961a7d8e0e56fb6aebf15316
```

The script holds the handful of `make menuconfig` answers for each board: the chip, the boot
loader's size, the crystal, the serial pins, the speed. Add your board to it the same way. It
needs an `arm-none-eabi-gcc`. A program you build is not the maker's program. Say so wherever
you describe the model.

## 5. The hardware file: import, review, fix, accept

The hardware file says what the machine is: its boards, what is plugged into them, how it
moves. [hardware-file.md](hardware-file.md) describes every key. You do not write it from
nothing. `hw import` drafts it from `printer.cfg`, and you correct the draft.

Put the chips' programs in a folder, named as `printer.cfg` names the chips:

```
$ ls fw/
mcu.bin  U_1.bin
$ scribbler hw import printer.cfg fw=fw --out draft.json
draft.json: a draft hardware file made from printer.cfg (printer.cfg was only read)
  chip mcu: stm32f103 (its firmware in the folder given); board generic/chip-stm32f103 - no library board fits ...
  chip U_1: stm32f401 (its firmware in the folder given); board generic/chip-stm32f401 - the library has no board ...
  the printer's own computer: bigtreetech/cb1 - nothing in a printer.cfg says what it is ... a BigTreeTech CB1 stands in
  20 part(s) on 3 board(s); 17 value(s) marked (3 guessed, 9 inferred, 5 from-config)
  undecided: chip "mcu": ... it is on a board that is only a chip, its parts on raw pins
  undecided: chip "U_1": ...
  undecided: the printer's own computer: bigtreetech/cb1 ...
  unread: [chamber_fan chamber_fan] (printer.cfg:319) - nothing reads this section's pins yet
  unread: [output_pin caselight] (printer.cfg:380) - an output the firmware switches: nothing ... says what is on it
  unread: [output_pin ctlyd] (printer.cfg:392) - ...
  unread: [smart_effector] (printer.cfg:398) - nothing reads this section's pins yet
  unread: [qdprobe] (printer.cfg:413) - nothing reads this section's pins yet
  not carried: ...
```

Read every line. The import tells you three kinds of thing:

- **undecided**: it chose something and is not sure.
- **unread**: a section of `printer.cfg` with pins that became no part.
- **marked values**: figures no `printer.cfg` states, such as a heater's power.

Nothing here is an error. It is your list of work. This is the Plus 4's list, and what was
decided for each item:

| The draft said | What was decided, and why |
|---|---|
| The computer: a CB1 stands in | Wrong computer. A host board `qidi/plus4-rk3328` was written (step 6) and named with `board.host=`. |
| Chips `mcu` and `U_1` on boards that are only a chip | Boards `qidi/plus4-toolhead` and `qidi/plus4-mainboard` were written (step 6). |
| `stepper_x`, `stepper_y` with no driver | They have TMC2240 drivers on a software SPI bus. Put on the mainboard board as `driver/tmc2240`, found by their select pins. |
| `[extruder]`: "PB12 has no analogue input" | The sensor is a MAX6675, not a thermistor. A new part type was needed (step 4). The import now knows `sensor_type: MAX6675`. |
| `[qdprobe]` unread | QIDI's own module, but the thing is an ordinary inductive probe. Added by hand as `probe/inductive`, `"cfg": "qdprobe"`. |
| `[smart_effector]` unread | Sensors under the bed that feel the nozzle touch it. A new part type, `probe/bed-contact`. It is a plain switch here; the real sensors are not. |
| `[chamber_fan chamber_fan]` unread | QIDI's own module. A fan output with nothing modelled on it. Left out; the config check lists it as "nothing there", which is true and harmless. |
| `[output_pin caselight]`, `[output_pin ctlyd]` unread | Outputs with nothing modelled on them. Left out. The board file names both connectors. |
| Bed 320 x 305 mm, inferred | Inferred from the travel. The plate is 305 x 305. Corrected. |
| Bed heater 300 W, hot end 60 W, guessed | Guesses for a small printer. The Plus 4's bed is a mains heater: set to 1000 W, hot end 80 W, chamber 400 W. Still marked `guessed`; nobody measured them. |
| X and Y travel, guessed | The draft guessed where the frame stops the head. Set to the configuration's own limits (`position_min`, `position_max`) and marked `from-config`. |
| Two Z motors with `[z_tilt]` | scribbler models four motors lifting a gantry, not two screws under a bed. Both motors are parts and both drivers answer; the bed is lifted as one piece. Written in the template's notes. |
| The part fan's speed signal (`tachometer_pin`) | Not carried by the import. Added by hand: `fan/fan-tach`. |
| `[hall_filament_width_sensor]` | Two analogue inputs with no part type. Left out, and it mattered: see the paused print in step 7. |

Then import again, naming the boards, and look at how well they fit:

```
$ scribbler hw import printer.cfg fw=fw board.host=qidi/plus4-rk3328 \
      board.U_1=qidi/plus4-mainboard board.mcu=qidi/plus4-toolhead --out draft.json
  chip mcu: stm32f103; board qidi/plus4-toolhead - said (board.NAME=); 14 of 15 lines of the configuration are on its connectors
  chip U_1: stm32f401; board qidi/plus4-mainboard - said (board.NAME=); 22 of 22 lines of the configuration are on its connectors
  22 part(s) on 3 board(s); 18 value(s) marked
```

"22 of 22 lines" is what you want to see. A low count means the board file has a wrong pin.

On a printer of your own, the rest is done with commands. See
[A file drafted from printer.cfg](hardware-file.md#a-file-drafted-from-printercfg):

```
$ scribbler hw ID review            # the uncertain items, least certain first
$ scribbler hw ID set bed_heater watts=1000
$ scribbler hw ID add probe = probe/inductive on head.PROBE triggered=low
$ scribbler hw ID confirm 3         # "I checked this one"
$ scribbler hw ID accept            # the draft is over
```

Be honest with the marks. `confirm` means you checked the value against something. A guess you
could not check stays marked `guessed`.

## 6. Boards and connectors

A board file says which chip is on a board and what each connector's pins are. Parts then plug
into connectors by name, and the same board serves every printer that has it. The format is in
[Board files](hardware-file.md#board-files).

Write one board file for each board in the printer. The source is `printer.cfg`: every pin in
it belongs to some connector. The Plus 4 has three.

**The computer's board** has no chip to describe. It names the serial ports:

```json
{
  "schema": "board", "id": "qidi/plus4-rk3328",
  "host": {"board": "rk3328", "variant": null}, "chips": [],
  "connectors": {
    "UART0": {"type": "uart", "role": "controller", "device": "/dev/ttyS0"},
    "UART2": {"type": "uart", "role": "controller", "device": "/dev/ttyS2"}
  }
}
```

**A controller board** names its chip, the drivers soldered on it, and its connectors. Here is
part of the tool head's:

```json
{
  "schema": "board", "id": "qidi/plus4-toolhead",
  "chips": [{"id": "mcu", "family": "gd32f303", "firmware": {"stock": "klipper-plus4-toolhead"}, "wiring": "plus4-toolhead"}],
  "onboard": {
    "drv_e": {"is": "driver/tmc2209", "pins": {"step": "mcu.PB9", "dir": "mcu.PB8", "en": "mcu.PC15", "uart": "mcu.PC13"}}
  },
  "connectors": {
    "HOST": {"type": "uart", "role": "device", "baud": 500000},
    "E_MOTOR": {"type": "coils", "from": "drv_e.motor"},
    "HEATER0": {"type": "power", "signals": {"gate": "mcu.PB3"}, "volts": 24},
    "TC": {"type": "spi-soft", "signals": {"cs": "mcu.PB12", "clk": "mcu.PB13", "miso": "mcu.PB14"}},
    "PROBE": {"type": "gpio", "signals": {"signal": "mcu.PA10"}}
  },
  "labels_known": false
}
```

Things to get right:

- **Connector names.** Use the names printed on the real board if you know them. If you do not,
  name each connector by what it does and say `"labels_known": false`. The Plus 4's boards say
  that: nobody on this bring-up had a board to read.
- **`firmware.stock`** is how the chip's program file begins. A printer finds
  `klipper-plus4-toolhead*.bin` in its `fw/` folder by it.
- **The net** between two boards joins two connectors:
  `{"join": ["host.UART2", "head.HOST"]}`.

Check a board by importing with it (step 5) and reading the "N of M lines" count.

## 7. The first start, and reading what fails

Make the printer and start it:

```
$ scribbler create plus4-b qidi-plus4
hardware: the printer has its own hardware.json (format 3), a copy of the template qidi/plus4 ...
chips: U_1 simulated, mcu emulated; the printer's own computer emulated.
note: not simulated: stepper_z1 (motors and switches beyond X, Y, Z and E).
config check: 11 with nothing there: `scribbler hw plus4-b lint`
$ scribbler start plus4-b
```

Then ask Klipper how it is. This one line is the whole test for a first start:

```
$ curl -s http://127.0.0.1:PORT/printer/info
```

Where to look when the answer is not `ready`:

| Look at | With |
|---|---|
| Klipper's own log | `scribbler log ID klippy` |
| A chip's emulator | `scribbler log ID CHIPNAME` |
| The bytes on a chip's serial line | `run/tap-CHIPNAME.log` in the printer's folder: `>` to the chip, `<` from it |
| A chip that crashed | `run/chip-crash.json`, and the report it names |
| `printer.cfg` against the hardware file | `scribbler hw ID lint` |

These are the failures the Plus 4 hit, in the order it hit them. Each cost time. Each has a
plain cause.

**"today's runtime cannot run this machine"** at create.

```
hardware.json  mechanics.kinematics.z_motors: today's runtime lifts a gantry by four Z motors ...
```

The hardware file asked for something scribbler cannot do: two Z motors tilting a bed. The fix
was to take `z_motors` out and write the limit in the template's notes.

**The chip crashes at once.**

```
Chip "mcu" crashed: a fault inside its own fault handler
  PC 0x00000000 ... SP 0xffffffe0 ... reset 0x08008315
```

A chip that dies in its first instructions was started at the wrong place. The program had been
taken to start at `0x08008000`. It starts at `0x08002000`. The check in step 4 would have said
so; it was written after this crash. Do that check first.

**Klipper says "Timeout on connect" for one chip, and the chip is fine.**

The serial tap showed bytes going to the chip and none coming back:

```
126.492992 > 01002842247e
127.522486 > 7e0811
```

The chip had not crashed. It was running and idle. So it was listening somewhere else: this
board uses the chip's first UART, and the chip model had Klipper's line on the second. That
needed the small piece of emulator development in step 4. The lesson for hand work: `>` lines
with no `<` lines means the chip never heard you. Check the serial pins in the dictionary
against what the chip model offers.

**"MCU Protocol error ... Multi-byte msgtag not supported".**

```
mcu 'mcu': Multi-byte msgtag not supported
Your Klipper version is: v0.12.0-65-g96ab9069-dirty
```

The chips were running a newer Klipper than the computer. The community's builds were v0.13;
the image's Klipper is v0.12. Klipper's own advice in that message is to flash the chips, and
on a real printer you would. Here the fix was to build both programs from Klipper v0.12.0-65
(step 4). Always compare the dictionary's `version` with the image's Klipper before you start.

**"Unable to write tmc spi 'stepper_x' register DRV_CONF"**, a shutdown at the first homing.

Klipper wrote to a stepper driver and read back something else. The simulated chip did not pass
SPI traffic to drivers on this board. **Emulator development**, small (about 12 lines). In
general: "Unable to write" or "Unable to read" for a driver means nothing answers at that
driver's pins. Check the driver's pins in the board file first.

**The config check says WRONG for the hot end's sensor.**

```
WRONG  [extruder] sensor_pin PB12
       expects a thermistor's signal line; PB12 is hotend_temp's cs
```

The check did not know a thermocouple chip can stand in a thermistor's place. It does now. When
the check is wrong and the machine is right, do not bend the hardware file to quiet it. Report
it.

**The print pauses: "Filament run out".**

```
// Filament NOT present
echo: Filament run out
```

The Plus 4 measures the filament's width with two analogue sensors. Nothing is modelled on
those two inputs, so the firmware reads zero and decides there is no filament. This one was not
fixed: the print was resumed by hand, and the gap is written in the model's entry. An input
with nothing on it reads a constant level. If the firmware acts on that input, you will meet
it. The config check's "nothing there" list is where you see it coming.

**"nothing there"** in the config check is not a failure. It lists pins `printer.cfg` uses that
have nothing on them in the hardware file. Read the list once, and make sure each entry is
something you left out on purpose.

## 8. Proving it

"Klipper is ready" proves little. Work up this list, and write down what you saw at each step.

| Step | Command | What to see |
|---|---|---|
| Both chips | `curl .../printer/objects/query?mcu&mcu%20U_1` | Each chip's `mcu_version` |
| Temperatures | `...query?extruder&heater_bed` | Room temperature, about 24 C, on every sensor |
| Home | `G28` | `"homed_axes": "xyz"` |
| Mesh | `BED_MESH_CALIBRATE` | A matrix of small numbers, no shutdown |
| Heat | `M104 S220`, `M140 S60` | Each reaches its target and holds |
| Print | Upload a small file, start it from Moonraker | `"state": "complete"` |

Heating a real bed takes minutes. For tests, turn on fast heating
(`scribbler set ID fast_heat=on`) and say that you did. It is a speed-up, not the printer.

> **The Plus 4**, on 2026-12-08, with firmware built from Klipper v0.12.0-65 on both chips, the
> mainboard chip simulated and the tool head chip emulated:
>
> - Klipper `ready`; both chips report `v0.12.0-65-g96ab90694`.
> - Hot end 24.0 C through the MAX6675, bed and chamber 24.02 C.
> - `G28`: homed in 31 s. X and Y without switches, by the TMC2240 drivers; Z by the inductive
>   probe. `G28 Z`, QIDI's macro that uses both probes: done in 53 s.
> - `BED_MESH_CALIBRATE`: 81 points in 492 s, all within 0.013 mm of each other (the model's bed is flat).
> - With fast heating on: hot end 220 C in about 60 s, bed 60 C in about 40 s, both held.
>   The chamber rose about 4 C a minute toward 45 C.
> - A short print (a 30 mm square, three layers) started from Moonraker with QIDI's own
>   `PRINT_START BED=60 HOTEND=220`: homing, the nozzle wipe, QIDI's `G29` (the Z offset by
>   both probes, then an 81-point mesh), heating. Then **the print paused**: "Filament run
>   out". The filament width sensor is not modelled and reads "no filament". After one
>   `RESUME` the file ran to the end: `"state": "complete"`, 88.8 mm of filament.
>
> Not proven: the tool head chip simulated (the simulated chip has no thermocouple yet), the
> screen (see below), an update of the printer's own software, anything measured against a real
> Plus 4.

**The screen.** Many printers have a screen that the guide's steps do not cover, and it can be
a project of its own. The Plus 4's is a serial display with its own processor (a TJC panel).
The printer's program sends it commands over `/dev/ttyS1` and the panel runs a compiled
interface file that only the maker's tools produce. In scribbler that line goes nowhere: there
is no screen, and the printer is used through its web page (Fluidd). The screen's program keeps
running and gets no answers. A faithful screen would need an interpreter for the panel's
interface file. Nobody has written one. Say such things plainly in the model's entry.

## 9. A shipped model, or a printer of your own

You can stop at a printer of your own. A model that ships with scribbler needs more, and all of
it is files in the repository:

| A printer of your own | A shipped model |
|---|---|
| `scribbler create NAME generic-... cfg=printer.cfg fw.mcu=...` | An entry in `host/core/src/models.json` |
| Its own `hardware.json`, drafted and accepted | A template, `host/core/parts/printers/MAKER/MODEL.json` |
| Boards as raw pins, or board files in your own folder | Board files in `host/core/parts/boards/MAKER/` |
| | New part and chip files, each listed in `host/core/src/hw/library_files.rs` |
| | A line in `host/core/src/testdata/templates/inputs.json` and a reference output |
| | A first-start recipe, if the printer has a set-up wizard |
| | What is proven and what is not, in the entry's `about` and `proven` |

A printer of your own only works when scribbler already has its computer. The Plus 4 could not
be one: its computer was new, so it had to become a model.

The `models.json` entry carries what the user must know before they start: which files to
download and from where (`firmware.where`), which chip programs are needed and how to get them
(`chip_firmware`, `chip_firmware_where`), its `state`, and an honest `about`.

The reference output keeps a template from changing by accident. After adding a template:

```
$ SCRIBBLER_WRITE_REFERENCE=1 cargo test -p scribbler-core reference_output
```

Then run the checks every change needs: `cargo fmt --all`,
`cargo clippy --workspace --all-targets -- -D warnings`, `cargo test`, and, if you touched the
emulator, its own tests and `tools/chip-fault/run_fault_tests.py`.

## 10. Checklist

Firmware

- [ ] The computer's image or dump, in its own folder, never run
- [ ] `printer.cfg` and every file it includes
- [ ] A program for every chip, or a plan to build one
- [ ] The image's Klipper version, and each chip program's version: the same

The computer

- [ ] What it is, from the device tree
- [ ] scribbler has it, or somebody is writing it
- [ ] Moonraker answers after a start

The chips

- [ ] For each: `MCU`, clock, serial pins, speed, the computer's port
- [ ] For each emulated chip: the address its program starts at, checked
- [ ] Each one's family is known to scribbler, emulated or simulated

The hardware file

- [ ] `hw import` run; every undecided, unread and marked item read
- [ ] A board file for every board; the import says "N of N lines" for each
- [ ] Every item decided, and the decision written down
- [ ] Guesses still marked as guesses

Running

- [ ] Klipper `ready`, every chip reporting its version
- [ ] Every sensor at room temperature
- [ ] Home, mesh, heat, a short print
- [ ] What was sped up for the tests, said
- [ ] What is not modelled, said: in the template's notes and the model's entry
