# Reading bed0 with gd32dump (planned, not yet tried)

How `gd32dump` would presumably read bed0: the chip on the K1 family's bed board, under
the bed with the four load cells. This also covers the Ender-5 Max's leveling board, which
is probably the same kind of board.

Nobody has run this on a real bed board yet. Everything below comes from Creality's
files, from what `gd32dump` did on a real K1 mainboard's mcu0, and from tests against
[`fake-loader.py`](fake-loader.py). The general tool is described in
[docs/gd32dump.md](../../docs/gd32dump.md).

## What we know about the chip

| Fact | Where it comes from |
| --- | --- |
| A GD32E230 (Cortex-M23): 64 KiB of flash, 8 KiB of RAM | The dictionary of Creality's bed0 program says `gd32e230x8`; the K1 configs' headers say GD32E230F8P6 |
| Loader IDs `bed0_100_G21` and `bed0_110_G21` | The file names in the K1 update's `fw/K1` folder |
| On the K1, the SoC reaches it on `/dev/ttyS9` | Creality's `S13mcu_update` and `printer.cfg` |
| The loader talks at 115200 baud, Klipper at 230400 | Creality's `mcu_util` and `printer.cfg` |
| Its serial line is on pins PA9/PA10, so USART0, at 0x40013800 | The bed0 program's dictionary reserves PA9/PA10 for its serial line. The loader shares that wire, so it almost certainly uses the same USART. |
| Creality's programs to check a dump against | `fw/K1/bed0_100_G21-bed0_004_000.bin` and `bed0_110_G21-bed0_004_000.bin` (K1 update 1.3.3.5) |

## The command

    gd32dump --tty /dev/ttyS9 --force --usart 0x40013800 --usart-style e23 \
             --flash-kib 64 --fw-dir /mnt/rf/usr/share/klipper/fw --out /tmp/bed

| Option | Why |
| --- | --- |
| `--tty /dev/ttyS9` | The K1's bed line (the default is mcu0's `/dev/ttyS7`) |
| `--force` | The loader ID ends in `G21`; without it, `gd32dump` accepts only `*_G32` |
| `--usart 0x40013800` | USART0, the one on PA9/PA10 (the default is mcu0's USART1) |
| `--usart-style e23` | The GD32E23x's USART registers (status at +0x1C, transmit data at +0x28) |
| `--flash-kib 64` | The size from the program's dictionary, so the chip's size register doesn't matter |
| `--fw-dir ...` | Under nocry recovery, where the printer's own root file system is at `/mnt/rf`. On the stock system, leave it out. |

A copy of 64 KiB takes about 6 seconds at 115200 baud, so the whole run should take well
under a minute.

## Setting up

- Connect the bed board to the mainboard's bed connector with its usual cable. As far as
  we know it gets its power through that cable, so the mainboard needs its 24 V supply,
  not only USB.
- Under nocry recovery, nothing else holds `/dev/ttyS9`. On the stock system, stop Klipper
  first: `gd32dump` won't open a port another process has open.

## Resetting the chip

The loader only listens for about 15 seconds after the chip powers up, so every run
starts with a reset.

`--reset auto` (the default) switches the K1's chip power line (GPB28) and mcu0's reset
line (GPA07). Whether that power line also feeds the bed connector isn't known. If it
doesn't, the handshake fails after 20 seconds with "no answer to the 0x75 handshake", and
nothing has been written.

In that case, use `--reset none`. When `gd32dump` prints "power-cycle the chip now", unplug
the bed board's cable and plug it back in.

## What should happen

The same steps as on mcu0:

1. The handshake, then something like `Loader bed0_110_G21, app bed0_004_000`, and the
   page size.
2. The 56-byte dumper is uploaded and started, and two copies of the 64 KiB are read.
3. The 56 bytes are rebuilt and checked against Creality's file for that exact version.
4. A second reset, the original bytes are written back, the version is checked, and the
   app starts.

The saved images are `bed0_1x0_G21-bed0_00x_000-as-read.bin` and
`bed0_1x0_G21-bed0_00x_000-flash.bin`. Besides the program, the dump holds the bed board's
boot loader (the first 12 KiB), which nobody has read before.

`--swd-verify` doesn't apply: it reads mcu0 only. The checks for bed0 are the two copies
agreeing, the rebuild matching Creality's file, and the version reading the same after the
restore.

## What could go wrong, and what you'd see

| What you see | Likely cause | What to do |
| --- | --- | --- |
| "no answer to the 0x75 handshake within 20 s" | The reset doesn't reach the bed board, or it isn't powered | Use `--reset none` and replug the cable. Nothing was written. |
| "the dumper sent nothing" | The loader uses another USART or register layout | Try again with `--usart 0x40004400` (USART1). The dumper stays in the chip until then, but the app's version string is untouched, so the loader accepts the next upload. |
| It stops after one copy | The flash size is wrong | Check `--flash-kib`. |
| "the dump does not hold the dumper at 0x08003000", or the `-as-read` image shows the app erased | The loader erases instead of merging the page (mcu0's merges) | Write Creality's file for that version back through the loader's normal update. |
| "cannot rebuild the original bytes" | The program isn't a standard Creality Klipper build | See below. |

## If the rebuild fails

`gd32dump` stops before writing anything back. The dumper stays in the chip, and the
`-as-read` image is saved. On a K1 bed board this shouldn't happen: the rebuild rule was
checked on every bed0 program Creality publishes, and Creality's file is on the printer
to fall back on. It could happen with an unpublished program, such as the Ender-5 Max's.

The 56 bytes are the start of the vector table. On a Cortex-M23 those slots are the
initial SP (0x00), reset (0x04), NMI (0x08), HardFault (0x0C), reserved (0x10 to 0x28),
SVCall (0x2C) and reserved (0x30 to 0x34).
- **Initial SP:** on this chip, probably the top of its 8 KiB of RAM, 0x20002000. Or the
  value the startup code loads.
- **Reset vector:** the address of the startup routine, found by disassembling the dump.
- **The rest:** the default handler, the address the surviving table repeats from 0x38 on.

[docs/gd32dump.md](../../docs/gd32dump.md#restoring-by-hand) explains how to find each one.
Put the 56 bytes into a copy of the `-as-read` image at 0x3000, then write them back:

    gd32dump --tty /dev/ttyS9 --force --restore bed-rebuilt.bin

`--restore` uses only the loader's own commands, so it needs no `--usart` options. Before
touching the chip, it refuses a file that still holds the dumper, or whose 56 bytes aren't
a vector table the chip could start from. It then refuses a file whose app version isn't
the chip's.

## The Ender-5 Max's leveling board

It's probably a board of the same kind:
- The community's flashing notes name its loader `bed0_110_G21`.
- The Ender-5 Max's `printer.cfg` puts its four gauges and its trigger line on the same
  chip pins as the K1's.

But nothing confirms its electronics, and its program has never been published. On a K1
mainboard on the bench, it would go on the K1's bed connector, if its cable fits.
Everything above applies, with two differences:
- There is no Creality file to check the rebuild against, so the rebuild rule is the only
  source of the 56 bytes.
- If the rebuild fails, the board won't run its program until the bytes are rebuilt by
  hand and written back with `--restore`.

A dump would be the first known copy of this board's program. Its version string would
show at once whether it's one of Creality's K1 bed builds:
- `3caa4419-dirty-20230606_170418-ubuntu` for version 003 (the one the Ender-5 Max update
  carries in its `fw/K1` folder);
- `1.3.0.40-5-g6977eaff-dirty-20230711_...` for version 004 (K1 update 1.3.3.5).

## Tried without hardware

With `fake-loader.py` modelling an E230 whose loader talks on USART0 (64 KiB image holding
Creality's bed0 app, version 025):

    python3 tools/gd32dump/fake-loader.py e230.bin --style e23 --usart 0x40013800 &
    ./gd32dump-host --tty /dev/pts/N --reset none --no-busy-check --force \
        --usart 0x40013800 --usart-style e23 --flash-kib 64 --dump-only --out /tmp/t
    ./gd32dump-host --tty /dev/pts/N --reset none --no-busy-check --force \
        --restore bed0_110_G21-bed0_025_000.bin

| Step | Result |
| --- | --- |
| The dump, with the options above | Image identical; the rebuild matched Creality's bed0 file |
| `--restore` from Creality's app file | Restored, fake back to stock |

This shows that the options fit together and that the dumper runs on an E23x's register
layout. It can't show how a real board's loader behaves: the fake loader acts the way
mcu0's real loader does.
