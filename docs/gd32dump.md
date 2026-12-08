# gd32dump: reading a Creality printer's GD32 chips

`gd32dump` reads the whole flash of a GD32 chip behind Creality's serial boot loader,
the loader included, and leaves the chip exactly as it was. It runs on the printer's own
Linux. The source is in [`tools/gd32dump`](../tools/gd32dump/): a C program, and
[the same tool in Python](#the-python-version).

It has been tested on a real K1 mainboard's mcu0 (loader `mcu0_120_G32`). The other
chips (noz0 and bed0) have only been tried against a fake loader so far: see
[Other chips](#other-chips).

How Creality's loader works, and why this approach is possible:
[gd32-bootloader.md](gd32-bootloader.md).

## What it does

1. Resets the chip and handshakes with its loader (`0x75`).
2. Reads the loader ID, the app version (`00 ff`) and the page size (`03 fc`).
3. Uploads a 56-byte dumper to the app's start, 0x08003000.
4. Starts it. The dumper streams the whole flash on the loader's serial line, over and
   over. `gd32dump` reads until two consecutive copies agree.
5. Rebuilds the 56 bytes the dumper replaced, from the rest of the dump. If Creality's
   firmware file for that exact version is on the printer, it checks the rebuild against it.
6. Resets the chip and writes those 56 original bytes back.
7. Checks the version reads as before, optionally reads the flash back over SWD, and
   starts the app.

It saves two images:

| File | Contents |
| --- | --- |
| `<loader ID>-<version>-as-read.bin` | The flash as streamed, with the dumper's 56 bytes in it |
| `<loader ID>-<version>-flash.bin` | The original flash, those 56 bytes rebuilt |

## Why only 56 bytes change

The loader rewrites a page by reading it, putting in the new bytes and writing it back, so
the upload replaces only the bytes it sends. The dumper needs so few because it relies on
what the loader leaves behind:

- **No version string to upload.** The app's own `_` at +0x204 and +0x208 survives, so the
  app still counts as valid and the loader's start command runs the dumper.
- **No clock or serial setup.** The loader leaves the chip's clock and its serial line
  running, and the dumper keeps using them.
- **No stack.** The loader's jump sets the stack pointer and then branches without using
  it, so the dumper never needs one.

The dumper (`stream.S`) uses only Thumb-1 instructions, so it also runs on a Cortex-M23
such as the GD32E230. It reads the flash size from the chip, unless `--flash-kib` gives it.
At upload time `gd32dump` fills in the serial port's address and register layout.

## Rebuilding the overwritten bytes

The 56 bytes at the app's start are not lost. Every Creality Klipper build we have holds
each of them somewhere else as well:

| App offset | What | Rebuilt from |
| --- | --- | --- |
| 0x00 | Initial SP | Klipper's reset handler loads the same value: `cpsid i; r3 = SP; r2 = start; mov sp, r3; bx r2`. The SP is a literal after it (`ldr r3, [pc, #8]`), or `movw`/`movt` in the bed0 builds. |
| 0x04 | Reset vector | The address of that routine. It occurs exactly once in each image. |
| 0x08–0x37 | NMI, faults, SVCall, DebugMon, reserved | Always the default handler (`b .`), which the rest of the table repeats. The first other vector is SysTick at 0x3C (bed0: 0x80, noz0 S06: 0x7C). |

Tested on the 35 distinct mcu0, noz0, noz1 and bed0 images in Creality's firmware
(chip types G32, G31, G30, G21 and S06). After blanking the first 56 bytes, the rule
rebuilt all 35 exactly. A program other than Creality's Klipper would need its own rule.

If the rule fails but Creality's file for that version is on the printer, and the rest of
the dump matches that file, `gd32dump` uses the file's bytes instead. If neither works, it
stops before writing anything back and leaves the dumper in the chip, with the dump saved.
The bytes can then be rebuilt by hand and written back with `--restore`: see
[Restoring by hand](#restoring-by-hand).

### Restoring by hand

Only two of the 56 bytes' values need working out: the initial stack pointer (0x00) and
the reset vector (0x04). The other twelve entries hold the default handler, the address
the surviving table repeats from 0x38 on.
- **Reset vector:** the startup routine. It copies the initial data from flash into RAM
  and zeroes the rest, and nothing else in the program calls it. Its address is odd (Thumb).
- **Stack pointer:** the value the startup code loads into SP, or else the top of RAM.
  Creality's builds set SP again in their first instructions, so this value matters only
  for an exact copy.

Put the rebuilt bytes into the `-as-read` image at 0x3000, then:

    gd32dump --restore rebuilt.bin        # plus --tty, and --force for loaders other than *_G32

`--restore FILE` writes only those 56 bytes back, then checks the version and starts the
app. FILE is a whole-flash image (from 0x08000000, as `gd32dump` saves them) or an app
image (from 0x08003000, as Creality's files are). Before touching the chip, it refuses a
file that still holds the dumper, or whose 56 bytes aren't a vector table the chip could
start from: an SP in RAM, and Thumb addresses inside the app. It then refuses a file
whose app version isn't the chip's.

## Running it

    gd32dump --swd-verify --out /tmp/dump

- **Under nocry recovery:** it resets the chips through the GPIO character device. It then
  leaves a small background process holding the power and reset lines.
- **On the stock system:** it resets the chips with Creality's `/usr/bin/mcu_reset.sh`.
  Stop Klipper first: `gd32dump` won't open a port another process has open.

Options:

| Option | Meaning |
| --- | --- |
| `--tty DEV` | Serial port (default `/dev/ttyS7`, the K1's mcu0) |
| `--out DIR` | Where to write the images (default `.`) |
| `--fw-dir DIR` | Creality's firmware folder (default `/usr/share/klipper/fw`) |
| `--usart ADDR` | The loader's USART base address (default `0x40004400`, USART1) |
| `--usart-style S` | `f1` for a GD32F30x (default), `e23` for a GD32E23x |
| `--flash-kib N` | Flash size in KiB, for chips that don't keep it at 0x1FFFF7E0 |
| `--reset M` | `auto` (default), `gpio`, `script` or `none` (power-cycle the chip yourself) |
| `--swd-verify` | After restoring, read the flash back over SWD and compare (K1 mcu0 only) |
| `--force` | Allow loader IDs other than `*_G32` |
| `--dump-only` | Stop after the rebuild and leave the dumper in the chip (not recommended) |
| `--restore FILE` | Don't dump: write the app's first 56 bytes back from FILE (see [Restoring by hand](#restoring-by-hand)) |
| `--no-busy-check` | Skip the check that no other process has the port open (for tests) |

If the dumper sends nothing or stops early, `gd32dump` says why and leaves the dumper in
the chip. Run it again with the right options. The app's version string is still there,
so the loader accepts the new upload.

A `--flash-kib` that's too small still gives a stream that repeats, so the dump would be
silently short. Use the chip's real size.

## The Python version

`gd32dump.py` does the same job in Python, for printers that already have Python 3 and
pyserial, such as a K1 with SimpleAF. Nothing needs to be cross-compiled: copy the one
file to the printer. It follows the layout of that project's `mcu_util.py`.

    /etc/init.d/S55klipper_service stop
    python3 gd32dump.py -i /dev/ttyS7 -o /tmp/dump

The steps, checks, messages, saved files and exit codes are the C tool's. The options
are in `mcu_util.py`'s style:

| Option | Meaning | C tool |
| --- | --- | --- |
| `-i`, `--port DEV` | Serial port (default `/dev/ttyS7`) | `--tty` |
| `-o`, `--out DIR` | Where to write the images (default `.`) | `--out` |
| `-d`, `--fwdir DIR` | Creality's firmware folder | `--fw-dir` |
| `-a`, `--usart ADDR` | The loader's USART base address | `--usart` |
| `-e`, `--e23` | GD32E23x USART registers (the bed chip) | `--usart-style e23` |
| `-k`, `--flashkib N` | Flash size in KiB | `--flash-kib` |
| `-m`, `--manual` | No reset script: power-cycle the chip yourself | `--reset none` |
| `-x`, `--force` | Allow loader IDs other than `*_G32` | `--force` |
| `-n`, `--norestore` | Stop after the rebuild, leave the dumper in the chip | `--dump-only` |
| `-r`, `--restore` with `-f`, `--file FILE` | Write the app's first 56 bytes back from FILE | `--restore FILE` |
| `-nb`, `--nobusycheck` | Skip the check that the port is free (for tests) | `--no-busy-check` |
| `-v`, `--verbose` | Print every exchange with the loader | none |

For the bed chip, the command in [bed0.md](../tools/gd32dump/bed0.md) becomes:

    python3 gd32dump.py -i /dev/ttyS9 -x -a 0x40013800 -e -k 64 -o /tmp/bed

What it leaves out:
- **No `--swd-verify`.** Reading the flash back over SWD needs tight bit timing.
- **No GPIO reset.** It resets the chips with Creality's `/usr/bin/mcu_reset.sh`, or with
  `-m` you power-cycle the chip yourself. Under nocry recovery, where that script doesn't
  exist, use the C tool.

It has been tested against `fake-loader.py` only, not yet on a real printer. Every case
in the tables under [Testing without hardware](#testing-without-hardware) gave the result
listed there, and on the 512 KiB mainboard case the two tools' saved images were
byte for byte the same.

## Checks

Without SWD, a run is checked three ways:
- Two streamed copies must agree byte for byte.
- The rebuilt bytes must match Creality's file for that version, when one is present.
- After the restore, the version must read the same as before.

On the K1 mainboard's mcu0, `--swd-verify` adds the strongest check. The SoC reaches that
chip's debug port (SWCLK on GPA06, SWDIO on GPA10), so `gd32dump` reads the whole flash
back over SWD and compares it with the rebuilt image.

## Results on a real K1 mainboard

A run with `--swd-verify` took 1 min 44 s:
- Reading two copies of the 512 KiB flash took about 92 s.
- Creality's `mcu0_120_G32-mcu0_004_000.bin` agreed with the rebuild.
- The saved image was identical to an earlier SWD read of the stock chip.
- The SWD read-back after the restore matched it too, and Klipper started.

## Other chips

noz0 and bed0 sit on the tool head and bed boards, reached over cables, so their debug
ports are unlikely to reach the SoC. That doesn't matter: `gd32dump` only needs SWD for
the optional extra check.

bed0's loader ID ends in `G21`: a GD32E230. That needs `--force --usart 0x40013800
--usart-style e23 --flash-kib 64`. How a bed0 read would presumably go, step by step, is in
[tools/gd32dump/bed0.md](../tools/gd32dump/bed0.md).

| Still unknown | How to find out |
| --- | --- |
| Whether the K1's reset lines reach the bed board | Reset, then send `0x75` on `/dev/ttyS9`. If nothing answers, power-cycle the bed board yourself with `--reset none`. |
| Whether its loader works like mcu0's (app at 0x08003000, page kept, serial line left running) | The first `-as-read` image must show the dumper at 0x08003000 and the rest of the app intact. |
| Which USART its loader uses | Probably USART0 (0x40013800): Creality's bed0 program keeps PA9/PA10 for its serial line, and the loader shares that wire. Its loader's code, read from the first dump, settles it. |
| Where its flash size is kept | `--flash-kib` makes this irrelevant. |

## Testing without hardware

`fake-loader.py` acts as the loader on a pseudo-terminal, on Linux or macOS, starting
from a flash image. It merges uploads into the page as the real loader does. Once the
dumper is started, it streams what that dumper would actually send on its chip, so
wrong options fail the way they would on real hardware:
- with the wrong USART or register layout, it sends nothing;
- with a size beyond the end of flash, it sends one copy and then goes silent, as a
  fault would.

    python3 tools/gd32dump/fake-loader.py flash.bin &     # prints e.g. /dev/pts/12
    python3 tools/gd32dump/fake-loader.py e230.bin --style e23 --size-reg 0xffff &
    cc -O2 -o gd32dump-host tools/gd32dump/gd32dump.c
    ./gd32dump-host --tty /dev/pts/12 --reset none --no-busy-check --out /tmp/t

The fake prints `STOCK` when the app starts if its flash ended up as it began.

Tested cases (the E230 is a 64 KiB image holding Creality's bed0 app, version 025):

| Case | Result |
| --- | --- |
| F303, 512 KiB (mcu0) | Image identical, fake back to stock |
| E230, correct size register | Image identical; the rebuild matched Creality's bed0 file |
| E230, misleading size register | Stopped after one copy, asking for `--flash-kib` |
| The same chip, still holding the dumper, with `--flash-kib 64` | Image identical, fake back to stock |
| E230 with the F303 register layout | Stopped: the dumper sent nothing |
| The same chip, with `--usart-style e23` | Image identical, fake back to stock |
| E230 on USART0 (0x40013800), with the bed0 options from [bed0.md](../tools/gd32dump/bed0.md) | Image identical; the rebuild matched Creality's bed0 file |

`--restore`, on a fake chip left holding the dumper by `--dump-only`:

| Case | Result |
| --- | --- |
| F303: the `-flash.bin` image | Restored, fake back to stock |
| E230: Creality's app file for that version | Restored, fake back to stock |
| The `-as-read` image | Refused before touching the chip |
| A reset vector with its Thumb bit cleared | Refused before touching the chip |
| Another chip's image (bed0 file, mcu0 chip) | Refused after reading the chip's version; nothing written |

## Building

It's one C file for the printer's MIPS SoC. Build it static with any mipsel Linux cross
compiler, for example a Buildroot toolchain:

    mipsel-linux-gcc -O2 -static -o gd32dump tools/gd32dump/gd32dump.c

The dumper's 56 bytes are embedded in `gd32dump.c`. `stream.S` is their source:

    clang --target=thumbv6m-none-eabi -c stream.S -o stream.o
    ld.lld -Ttext=0x08003000 -e 0x08003000 -o stream.elf stream.o
    llvm-objcopy -O binary stream.elf stream.bin
