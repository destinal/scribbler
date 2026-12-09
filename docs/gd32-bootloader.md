# Creality's GD32 MCU bootloader

This is the boot loader in the first 12 KiB of flash on Creality's GD32F303 controller
chips. It is what `/usr/bin/mcu_util` talks to when it updates a chip's firmware. The
K1 family's mainboard (mcu0), nozzle (noz0) and bed (bed0) chips all have one, and so do
the KE, CR-10 SE and Ender-5 Max boards.

Everything below comes from one loader: the K1 mainboard's mcu0 chip (board
CR4CU220812S12), which identifies itself as `mcu0_120_G32`. It was read out of a real
board in December 2026 (see [How it was read](#how-it-was-read)) and then disassembled.
Statements marked **(code)** come from the disassembly. Statements marked **(measured)**
were seen on the wire. The other chips' loaders probably differ in their ID string and
maybe in their host USART; they have not been read.

---

## Summary

- Serial, **115 200 baud 8N1**, on **either** USART0 (PA9/PA10) **or** USART1 (PA2/PA3).
  The loader listens on both, and the first one to receive `0x75` becomes the link.
- After reset, the loader waits **about 16 s** for the `0x75` handshake and ignores every
  other byte. If nothing arrives and the app looks valid, it starts the app.
- After the handshake, everything is a **checksummed frame**: `data... ~sum`. A command is
  a 1-byte frame (`00 ff`), and an answer is a 1-byte frame too (`75 8a`).
- There are four commands: **version (0), upload (1), start (2) and page size (3)**. There
  is no read, erase or verify command, and no command 4 or 5.
- Uploads always go to 0x08003000 and up, so the loader cannot overwrite itself. Flash is
  read-modify-written one 2 KiB page at a time: pages the upload does not touch are kept.
- There is **no CRC or signature check**. An app counts as valid if bytes 0x204 and 0x208
  of the app are both `_`. That matches a version string like `mcu0_004_000` at app+0x200.
- The jump to the app sets MSP from the app's vector table, but the compiler's epilogue
  then adds 8. **The app starts with SP 8 bytes above its own initial SP** (0x20010008).
- The loader has no way to read flash back, but it doesn't need one: on the K1 mainboard
  the GD32's **SWD pins are wired to the SoC** (SWCLK to GPA06, SWDIO to GPA10, next to
  reset on GPA07). The whole flash can be read from Linux over SWD, without writing to
  the chip. See [Over SWD, from the SoC](#over-swd-from-the-soc).

---

## Framing (code)

Once the handshake is done, the loader reads and writes data only in frames:

```
data[0] data[1] ... data[n-1] check        check = 0xFF - (data[0] + ... + data[n-1]) & 0xFF
```

That is, the check byte is the one's complement of the 8-bit sum. The receiver
(`0x080009ac`) is called with a maximum length `max` and ends a frame in one of two ways:

1. **Full length**: as soon as `max + 1` bytes have arrived. The last byte is the check.
2. **Silence**: if at least 2 bytes have arrived and then nothing comes for about 1 s,
   the last byte received is taken as the check. (The code's timeout is "more than 500 ms",
   but its millisecond clock only counts whole seconds; see [Timing](#timing-code).)

If the check is wrong, the frame is rejected (`-1`). A single byte followed by silence is
also rejected. **Before the first byte there is no timeout**: the loader waits forever.

Outgoing frames (`0x08000930`) follow the same rule. An answer code is a 1-byte frame, so
`0x75` goes out as `75 8a`, and the version goes out as 25 bytes plus a check.

The only unframed byte is the handshake, `0x75`, and its echo.

### Answer codes

| Frame | Meaning |
| --- | --- |
| `75 8a` | OK / go on |
| `20 df` | Upload complete (last chunk written) |
| `1f e0` | Rejected: bad frame, or no valid app to start |
| `21 de` | Flash write failed 3 times |
| `02 fd` | Answer to command 3: the page size is 2 KiB |

---

## Boot sequence (code)

1. **Reset handler** (`0x08000390`): this is the same startup code as Klipper's
   `armcm_boot.c`. It disables interrupts, sets SP to 0x20010000, clears the NVIC,
   stops SysTick, copies `.data` and clears `.bss`.
2. **Clocks** (`0x08000afc`): it starts the 8 MHz crystal. **If the crystal does not
   start, the loader hangs forever.** It then sets the PLL to 8 MHz / 2 × 30 =
   **120 MHz**, in high-drive mode. AHB runs at /1, APB2 at /1 (120 MHz) and APB1 at
   /2 (60 MHz). The flash has 2 wait states. (The `120` in the ID string is not the
   clock. It is a revision number: see [Loader IDs](#loader-ids).)
3. **Pins held at boot** (`0x08000698`): it parses the pin list `"PC7,PB0"` (at
   0x080013bc) and drives both pins **high** as push-pull outputs. The parser also
   accepts a `!` prefix that drives a pin low. On the K1 mainboard, PB0 is the case light
   (`[output_pin LED]` in the K1, K1C and K1 Max configs), so **the case light is on
   while the loader runs**. PC7 is not used in any of those configs, and its job is not
   known.
4. **USARTs** (`0x08000750`, `0x080007c8`): USART0 is set up on PA9 (TX) and PA10 (RX),
   and USART1 on PA2 (TX) and PA3 (RX), both at 115 200 baud.
5. **Handshake wait** (`0x08000860`, called with 15000): the loader polls both USARTs.
   - The first `0x75` on either one picks the link: the other USART's UE bit is cleared,
     the active port is saved (RAM 0x20000000: 0 = USART0, 1 = USART1), and `0x75` is
     echoed. Then the command loop starts.
   - All other bytes are thrown away.
   - On timeout, if the app is valid, the loader jumps to it. If it is not valid, it
     waits for the handshake with no timeout and then runs the command loop.

Once in the command loop, the loader never times out. It stays there until a start
command or a reset.

On the K1 mainboard the host link is USART1 (SoC side `/dev/ttyS7`). PA9 and PA10 are
the TMC driver UART lines on that board, so USART0's TX drives one of them while the
loader runs.

---

## Commands (code)

The command loop (`0x080000a0`) reads 1-byte frames. A command byte above 3 is ignored
silently, and so is any frame with a bad check.

### 0 — version (`00 ff`)

The reply is a 25-byte frame (26 bytes on the wire):

```
mcu0_120_G32 - mcu0_004_000
└ loader ID ┘ │ └ 12 bytes at app+0x200 ┘
 (0x08002F80) '-'
```

The first half is the **loader's** own ID, stored in the loader. Only the second half
comes from the app. It is copied byte-for-byte, so an erased app gives `ÿÿÿ...`.

### 1 — upload (`01 fe`)

```
host                                  loader
01 fe                          →      75 8a
[len LE32] [check]             →      75 8a      (bad frame: 1f e0, up to 5 tries, then back to the command loop)
chunk 1 (≤ 2048 bytes) [check] →      75 8a
...
chunk n [check]                →      20 df      (when the byte count reaches len)
```

- `len` is only used as a countdown. **It is not range-checked**: there is no minimum and
  no maximum.
- A chunk can be any size up to 2048 bytes. A full 2048-byte chunk ends at once. A
  shorter one ends only after about 1 s of silence, so sending 2048-byte chunks is
  fastest. The last chunk costs that extra second.
- Chunks are written in order from 0x08003000, each one starting where the last ended.
- Flash is written in halfwords (`n / 2`), **so an odd final byte is dropped**. Keep
  chunk lengths even.
- **A chunk with a bad check ends the upload**: the loader sends `1f e0` and returns to
  the command loop. It does *not* wait for the same chunk to be resent. Resent bytes
  would be parsed as commands.
- `len` counts down by each chunk's length, and only exactly 0 ends the upload. Send more
  than `len` and the count wraps: the loader answers `75 8a` and waits for more chunks.
- A failed flash write is retried 3 times. If it still fails, the loader sends `21 de`
  and returns to the command loop.

**How flash is written** (`0x08000534`): for each 2 KiB page touched, the loader copies
the page into RAM (0x20000808). If the target halfwords are already erased (0xFFFF), it
programs just those halfwords. If not, it erases the page and reprograms the whole page
from RAM, with the new data merged in. As a result:

- Bytes of a page that the upload does not cover keep their old contents.
- Pages past the end of the upload are not touched at all. A short new app leaves the
  tail of the old one in flash. We saw this: after the 1 KiB dumper was uploaded, the rest
  of the stock Klipper image was still there.
- An upload that stops part-way leaves new pages followed by old pages. If the first
  page (with the version at +0x200) has been written, the app still counts as valid, and
  the chip will boot that mix after its 16 s wait.

### 2 — start (`02 fd`)

If the app is valid, the loader answers `75 8a`, waits about **1 s**, and jumps to it. If
not, it answers `1f e0` and stays in the command loop.

**The validity test** (`0x0800083c`) is exactly this: `*(u8 *)0x08003204 == '_' &&
*(u8 *)0x08003208 == '_'`. Nothing else is checked: no CRC, no vector sanity check, no
length. The value at 0x20c, once taken for a CRC-16, is never read by this loader.

### 3 — page size (`03 fc`)

This always answers `02 fd`, meaning 2 KiB. The value is hard-coded and matches the
2 KiB receive buffer and the GD32F303's 2 KiB flash pages.

---

## Jumping to the app (code)

`0x0800065c`:

```
sub   sp, #8
...clear NVIC ICER/ICPR...
msr   msp, [0x08003000]     ; SP from the app's vector table
add   sp, #8                ; compiler epilogue, now applied to the app's stack
bx    [0x08003004]
```

The app therefore starts with **SP = (its initial SP) + 8**. With the usual 0x20010000,
that is 0x20010008, past the end of the 64 KiB SRAM (we measured 0x20010008 on the
wire). The first `push` writes to 0x20010000 and above and causes a bus fault.

Klipper never notices, because its own reset handler starts with `mov sp, #_stack_end`
before it uses the stack. Any other program you upload must do the same:

```c
__attribute__((naked)) void entry(void) {
    __asm__ volatile("ldr sp, =0x20010000\n b main_func\n");
}
```

Apart from that, the loader leaves the chip running: 120 MHz PLL, the active USART
enabled at 115 200, the other USART disabled, SysTick stopped, NVIC cleared and
interrupts enabled. It does **not** reset any peripherals. An app could write to the
active USART's DR without setting anything up.

---

## Timing (code)

The loader's millisecond clock (`0x0800048c`) counts SysTick at HCLK/8 = 15 MHz, but it
returns `1000 × whole seconds`. So:

| Wait | In the code | In practice |
| --- | --- | --- |
| Handshake window after reset | > 15000 ms | ~16 s |
| End of a short frame | > 500 ms of silence | 1 s after the last byte |
| Pause before jumping (start command) | 1000 ms | ~1 s |

The frame receiver (`0x080009ac`) restarts SysTick and clears the clock at every byte it
takes, so a short frame ends a full second after its last byte, not at the next whole
second.

---

## Memory map (code)

| Address | Size | Use |
| --- | --- | --- |
| 0x08000000 | 0x2FA8 | Loader code and constants (the rest of the 12 KiB is 0xFF) |
| 0x08001400 | 0x1B80 | Zeros. The ID sits at a fixed offset, so one loader build can probably be stamped for each chip and revision |
| 0x08002F80 | 12 | Loader ID `mcu0_120_G32` |
| 0x08003000 | — | App vector table: SP, then reset vector |
| 0x08003200 | 12 | App version (`mcu0_004_000`); `_` at +0x204 and +0x208 make the app valid |
| 0x20000000 | 1 | Active port (0xFF = none yet, 0 = USART0, 1 = USART1) |
| 0x20000004 | 4 | SystemCoreClock (120 000 000) |
| 0x20000008 | 2 KiB | Receive buffer |
| 0x20000808 | 2 KiB | Flash page buffer |
| 0x20001008 | 8 | Millisecond-clock state |

The chip is a GD32F303 with 512 KiB of flash (the FLASHSZ register at 0x1FFFF7E0 reads
0x200) and 64 KiB of SRAM. FMC_OBSTAT reads 0x03FFFFFC, so the SPC (read protection) bit
is clear (measured).

### Main routines

| Address | Routine |
| --- | --- |
| `0x08000390` | Reset handler |
| `0x08000040` | main: init, then the command loop |
| `0x08000050` | Init, plus the handshake wait / auto-start decision |
| `0x080000a0` | Command loop |
| `0x080002b0` | Pin-list parser (`"PC7,PB0"`) |
| `0x08000534` | Flash write (page read-modify-write) |
| `0x0800065c` | Jump to app |
| `0x0800083c` | App valid? (the `_` test) |
| `0x08000860` | Handshake wait on both USARTs |
| `0x08000930` | Send a frame |
| `0x080009ac` | Receive a frame |
| `0x08000ad0` | Receive a 1-byte command frame |
| `0x08000afc` | Clock setup (120 MHz PLL) |

---

## How the host should talk to it

1. Reset the chip. On the K1 mainboard, drive PWR (SoC PB28) and NRST (SoC PA07) low for
   1 s, then high.
2. Send **one** `0x75` within ~16 s and wait for the `0x75` echo. Send it only once: in
   the command loop a stray `0x75` is taken as the start of a frame, and it spoils the
   next command.
3. Send commands as `cmd ~cmd`. Read each answer as a 2-byte frame, or 26 bytes for the
   version.
4. To upload: `01 fe`, then the length frame, then 2048-byte chunks with an even-length
   last chunk. Allow ~1 s for the last chunk's answer. If any chunk is answered `1f e0`,
   start over from `01 fe`.
5. Start the app with `02 fd`. It runs about 1 s after the `75 8a`.

`k1flash`, the tool used for the read-out, does all of this. It is not in this repository yet.

---

## Creality's side: `mcu_util` and `S13mcu_update`

This section comes from the K1 rootfs's `/usr/bin/mcu_util` (MIPS, stripped, 4 KiB of
code; analysed statically, never run) and `/etc/init.d/S13mcu_update`.

### When the update runs

`S13mcu_update start` runs at boot. It only runs on boards `CR4CU220812S10`, `S11` and
`S12` whose model is a K1, K1C, K1 SE, K1 Max, K1 Max SE, GS-01 or GS-02. Its serial
ports are fixed: mcu0 on `/dev/ttyS7`, noz0 on `/dev/ttyS1` and bed0 on `/dev/ttyS9`.
It does not reset the chips. It relies on them still being in the loader's 16 s window
after power-on, so if Linux takes longer than that to reach this script, the chips
start their apps by themselves and the handshakes fail.

1. `mcu_util -i PORT -c` handshakes mcu0, then noz0, then bed0. Each loader then stays
   in its command loop, so the later steps can be separate processes.
2. For each ready chip, in the order mcu0, bed0, noz0: `mcu_util -i PORT -g` reads the
   version, and then:
   - It looks in `/usr/share/klipper/fw/K1/` for **exactly one** file named
     `<loader ID>*.bin`, for example `mcu0_120_G32-mcu0_004_000.bin`. The loader ID
     therefore picks the firmware.
   - It updates (`mcu_util -i PORT -u -f FILE`) if the 3-digit app version
     (characters 18–20 of the reply) differs from the file's, if the reply has no `_`
     at app positions 4 and 8, or if `FORCE=mcu0|noz0|bed0` is set in the environment.
   - Otherwise it starts the app (`mcu_util -i PORT -s`).
3. It writes the versions to `/usr/data/creality/userdata/config/mcu_version.json`,
   but only if both mcu0 and noz0 report one.

### Loader IDs

The K1 firmware folder holds one app per loader ID:

| Chip | Loader IDs |
| --- | --- |
| mcu0 | `mcu0_110_G32`, `mcu0_120_G32`, `mcu0_200_G32` |
| noz0 | `noz0_110_G30`, `noz0_120_G30`, `noz0_200_G30`, `noz0_110_S06` |
| bed0 | `bed0_100_G21`, `bed0_110_G21` |

The middle number is a board or loader revision. The last part is probably the chip
type. Only `mcu0_120_G32` has been read.

The Ender-5 Max is the one model whose update names its files by other IDs than its loaders
give. Creality's F004 update carries `mcu0_001_G32-mcu0_005_000.bin` and
`noz0_001_G30-noz0_005_000.bin`, and nothing for the leveling board. One real Ender-5 Max's
`/tmp/mcu_update.log` (read on 2026-12-08, a unit running SimpleAF) shows its three loaders
answering `mcu0_120_G32`, `noz0_120_G30` and `bed0_110_G21` - the K1's IDs. This rests on that
one machine's log; whether units with `001` loaders exist is not known. The emulated and
simulated Ender-5 Max answers as that unit does (models.json `"chips"`: `"loader"`; the chip
emulator's `boot-hw=`). Seen in the emulated printer with Creality's 1.2.0.24: the stock updater
handshakes the mainboard and the tool head (its script sets no port for the bed), reads
`mcu0_120_G32-mcu0_005_000` and `noz0_120_G30-noz0_005_000`, finds no file beginning with either
ID, logs "we should keep only one firmware file for mcu0_120_G32 board!" (and the same for
`noz0_120_G30`), writes nothing and starts both programs. So what program the factory puts on
the three chips is not known: the update's two `005` programs stand in for the mainboard's and
the tool head's, and the leveling board is simulated. A firmware whose folder does hold files
for these IDs (SimpleAF's Kalico builds, `fw/F004`) flashes all three through the loaders.

### `mcu_util`'s state machine

Options: `-i PORT`, `-f FILE`, `-c` (handshake), `-g` (version), `-u` (update, then
start), `-s` (start), `-q` and `-v`. Two more, `-H --ignore-hw-ver` and
`-F --ignore-fw-ver`, are accepted and do nothing in this build.

The port is opened at 115 200 baud, raw, with VMIN 0 and VTIME 1. Two threads share a
state number. Every 100 ms the sender acts on odd states: it sends a message and moves
to the next even state. The receiver waits on `select()` with a 1 s timeout and handles
the even states.

| State | Sends | Expects | Next |
| --- | --- | --- | --- |
| 1 handshake (`-c`) | `75` | first byte `75` | done (`-c`) or 3 |
| 3 get_version (`-g`) | `00 ff` | 25 bytes + check | done (`-g`) or 5 |
| 5 get_sector_size (`-u` starts here) | `03 fc` | 1 byte + check, kept as the chunk size in KiB | 7 |
| 7 update_request | `01 fe` (after a retry, the file is rewound first) | `75 8a` | 9 |
| 9 app_len | file size LE32 + check | `75 8a` | 11 |
| 11 app_data | next `size × 1024` bytes of the file + check | `75 8a`: 11; `20 df`: 13; `1f e0` or a bad check: retry from 7; `21 de`: error | |
| 13 start_app (`-s` starts here) | `02 fd` | `75 8a` | exit 0 |

- The answer to `03 fc` sets the host's chunk size. A loader that answers `01` gets
  1 KiB chunks, and each chunk then ends only through the loader's ~1 s silence rule.
- On a chunk failure the whole upload restarts from `01 fe`, rewinding the file
  ("retry update, so lseek fw bin"). This matches the loader, which gives up on the
  upload after one bad chunk. Up to 3 retries.
- The other steps are retried up to 3 times. After that the tool prints
  `<step> fail` and exits with 2.
- Three 1 s `select()` timeouts in a row with nothing received end the tool with exit
  code 1 ("timeout").
- **Each `read()` is taken as one whole answer.** The handshake looks only at the first
  byte. The version must arrive as all 26 bytes in one `read()`, or the check fails and
  the step is retried. A model of the chip should send each answer in one burst.
- In the version, any character other than `0-9 A-Z a-z - _` is replaced with `0`. An
  erased app (0xFF) therefore reads as `0000…`, which the boot script treats as invalid
  and updates.
- `-g` and `-s` do not send `0x75`: as the help text says, they need an earlier `-c`.

Exit codes are 0 for success, 1 for a timeout and 2 for an error. These match
`RET_SUCCESS`, `RET_TIMEOUT` and `RET_ERROR` in the boot script.

---

## Where our emulator differs

The emulator plays this loader in `qemu/hw/arm/chip_loaders.c.inc` (CrLoader, the protocol,
with stand-alone tests) and `qemu/hw/arm/gd32f303.c` (timers, flash, the jump), for emulated
and simulated chips alike. Since December 2026 it follows the code above. What is left:

| | Real loader (mcu0_120_G32) | Emulator |
| --- | --- | --- |
| Other chips' loaders (noz0, bed0, other boards) | Not read | Taken to work like mcu0_120_G32, each with its own ID |
| Host USART | USART0 or USART1, whichever gets `0x75` first | USART1 only: the model has one serial line |
| Pins held while it runs | `PC7` and `PB0` high | The same, but only for the K1 mainboard's loaders (`mcu0_110_G32`, `mcu0_120_G32`, `mcu0_200_G32`); other boards' pin lists are not known |
| Line speed | 115 200 baud; bytes at another rate arrive garbled | Bytes arrive whole whatever the rate (no line model) |
| Flash write failures (`21 de`) | After 3 failed tries | Only past the end of the flash |
| Commands 4 and 5 | Do not exist (ignored) | Ignored, except on a chip with a drive behind it (the K2's nozzle chip), where the Hi's `mcu_util` expects them: 4 is declined (`1f e0`), 5 answered `75` |
| Clock while it runs | 120 MHz from the crystal | The chip model's fixed clock; the RCU registers read as the loader set them |

Kept as on the chip: only `0x75` before the handshake, and the 16 s window (in the chip's
own time) after every reset, including Klipper's `reset` command; frames ending at
`max+1` bytes or 1 s of silence; no length check; `1f e0` and the end of the upload for a
bad chunk; `02 fd` for the page size; odd last bytes dropped; page read-modify-write
(into the printer's `chip-flash/<chip>.bin` as each chunk is written, with its `.partial`
mark until the length has all come); the `_` test; `1f e0` for a start with no valid app;
1 s before the jump; SP + 8 and no reset at the jump.

A simulated chip runs no program, but the loader finds the program it stands for (the
firmware file its model speaks by) in the chip's flash, as in the real chip: the version it
reports, the `_` test for `02 fd` and for the start after 16 s, and uploads over it. A chip
that no script on the printer talks to (the Ender-5 Max's leveling chip) starts only that
way, after the 16 s.

One opt-in departure, off unless chosen: the printer setting `fast_restart` (the chip
emulator's `boot-fast=on`). With it, after a reset that the chip's own program asked for
(SYSRESETREQ: Klipper's `reset` command, so `FIRMWARE_RESTART`), the loader model starts
the app at once instead of after 16 s, if the app is valid. Power-on, the reset line and
resets from the launcher keep the whole window, so the printer's update script still
finds the loader. A real chip always waits.

---

## How it was read

Hardware: a K1 mainboard on the bench. The X2000E SoC was booted over USB with nocry's
RAM-only recovery (`nocry recovery`), so nothing was written to the eMMC. The recovery
kernel was rebuilt with UART1, UART7 and UART9 in its device tree, to reach the three
chips' serial lines.

1. Reset mcu0 through the GPIO chardev (`gpioctl`).
2. Upload a 1 KiB dumper with `k1flash`, the protocol above.
3. The dumper sets its SP, switches to the 8 MHz HSI, sets up USART1 for 115 200 at
   8 MHz (BRR = 0x45), and streams the whole flash in a frame: 4096 × `0x55`,
   `A5 5A A5 5A`, length (LE32), data, sum (LE32), `5A A5 5A A5`.
4. Capture it with `cat /dev/ttyS7` for 60 s. The 528 400 bytes take about 46 s.
5. Restore the stock app (`mcu0_120_G32-mcu0_004_000.bin`) with `k1flash` and check
   the version.

This dumper overwrote the first ~1 KiB of the app, code included, which had to be
restored afterwards.

### The smallest serial dumper: 40 bytes

The loader leaves enough behind that a dumper needs only 40 bytes:

- **No version string to upload.** The loader rewrites each page by reading it, putting
  in the new bytes and writing it back. The app's own `_` at +0x204 and +0x208
  survives, so the app still counts as valid and `02 fd` starts the dumper.
- **No clock or serial setup.** The loader leaves the chip at 120 MHz with USART1
  sending at 115 200 baud.
- **No stack.** The jump sets MSP and then branches without touching memory through SP,
  so the dumper never uses the stack and the SP word can hold any value.

```
08003000  SP word (unused)
08003004  reset vector -> 08003009
08003008  cpsid i                 ; interrupts off: their vectors are overwritten
          ldr  r0, =0x40004400    ; USART1
          r1 = 0x08000000
loop:     ldrb r2, [r1], #1
          bic  r1, r1, #0x80000   ; wrap at 512 KiB: the flash streams forever
wait:     ldr r3,[r0]; lsls r3,#24; bpl wait   ; until TBE
          str  r2, [r0, #4]
          b    loop
```

It overwrites only 0x08003000–0x08003027:
- **SP:** a constant per chip type.
- **The reset vector:** found again from the surviving code.
- **Eight NMI, fault and reserved vectors:** in every Creality Klipper image, these hold
  the default handler, which still appears further down the table.

No code is lost. There is no framing or checksum: capture at least two copies of the
stream (about 46 s each) and compare them.

On the K1 mainboard, two copies matched each other and the SWD image byte for byte,
apart from the 40 dumper bytes. Restoring the stock app then left the whole flash
identical to its SWD image.

Across the 35 distinct mcu0, noz0, noz1 and bed0 app images in Creality's firmware, the
first 0x200 bytes always have the same layout. They hold the SP, the reset handler, one
repeated default handler, the SysTick handler and one serial interrupt handler, then
zeros up to the version string at 0x200. Images of the same app version built for
different loader IDs are identical up to 0x20C.

### Reading a chip without losing anything: `gd32dump`

The dumper's bytes can be rebuilt exactly from the rest of the dump. That makes the
serial route lossless, and [`gd32dump`](gd32dump.md) does all of it in one run: reset,
upload, read, rebuild, write back. Its page has the rebuild rule and the results.

### Over SWD, from the SoC

Creality wired mcu0's debug port to the X2000E. No stock script or program uses it.

| GD32 | X2000E | Linux |
| --- | --- | --- |
| PA14 (SWCLK) | GPA06 | `/dev/gpiochip0` line 6 |
| PA13 (SWDIO) | GPA10 | `/dev/gpiochip0` line 10 |
| NRST | GPA07 | `/dev/gpiochip0` line 7 (Creality's `mcu_reset.sh`) |
| power | GPB28 | `/dev/gpiochip1` line 28 (`mcu_reset.sh`) |

Both SWD lines idle high: a pull-up on the SoC side wins over the GD32's own pulls.

**How the wiring was found.** A pin mapper was uploaded through the loader. It turned
off SWJ and drove one free GD32 pin at a time high for 40 ms, then low for 40 ms. Before
each step it sent that pin's number on USART1. On the SoC, a tool read the X2000E's
GPIO level registers (`PIN`, port A–E, through `/dev/mem`) 15 ms after each number
arrived. Over three passes, GPA06 followed only PA14 and GPA10 followed only PA13.
None of the other 48 GD32 pins scanned reached the SoC. Pins the K1 configs wire to
heaters, fans, steppers, the TMC bus, the SoC UART or the crystal were left alone.

**Reading.** `swdread` bit-bangs SWD from the SoC:

- It claims lines 6 and 10 through the GPIO chardev, so the kernel sets them up as
  GPIOs.
- It toggles SWCLK and SWDIO through port A's atomic set and clear registers
  (`PAT0S`/`PAT0C` at +0x44/+0x48, mapped through `/dev/mem`).
- It switches SWDIO's direction with `GPIO_V2_LINE_SET_CONFIG` at each turnaround.

The steps are the standard ones:
1. Line reset, the JTAG-to-SWD sequence (`E79E`), then a second line reset.
2. Read `IDCODE`, clear the sticky errors through `ABORT`, and power up the debug port.
3. Set the AHB-AP's `CSW` to 32-bit transfers with auto-increment.
4. Read 256 words per `TAR` write (the auto-increment stays inside a 1 KiB block),
   using posted reads with `RDBUFF` for the last word of each block.

The read runs while the loader holds the link (after `0x75`, so it does not start the
app), and the whole 512 KiB takes **6.6 s**. Then `02 fd` starts Klipper.

What the chip reported:

| | Value |
| --- | --- |
| DP `IDCODE` | `0x2BA01477` (ARM SW-DP) |
| AP `IDR` | `0x24770011` (Cortex-M4 AHB-AP) |
| `DBG_ID` (0xE0042000) | `0x21040414`: device 0x414, rev 0x2104 |
| Flash size (0x1FFFF7E0) | 512 KiB |
| Option bytes | `FFFF5AA5 FFFFFFFF`: `SPC` = `A5`, so no read protection |
| `FMC_OBSTAT` | `0x03FFFFFC` |

The SWD image matches the serial dump byte for byte. The only difference is the
dumper's own page, 0x08003000–0x080037FF, which now holds stock Klipper again. Its
loader is identical to the serial dump's, and its app equals
`mcu0_120_G32-mcu0_004_000.bin`.

### Dead ends, explained by the code

| What we saw | Why |
| --- | --- |
| `00 ff` sent alone after a reset got no answer | Before the handshake the loader drops everything except `0x75`. This was **not** a short auto-start timeout, as first thought: the window is ~16 s. |
| A 1 s reset "sometimes didn't work" | The same missing handshake. Once `0x75` was sent first, a 1 s reset worked every time. |
| Dumpers v1–v6 sent nothing | Each pushed to the stack before setting SP, and the loader hands over SP + 8 (above SRAM), so they bus-faulted. v4–v5 also had BRR 0x457 (≈7200 baud) instead of 0x45. |
| An upload with the version at +0x300 answered `1f e0` to start | The app-valid test found no `_` at +0x204 and +0x208. |
| The app region still held Klipper after the dumper was uploaded | Page read-modify-write: only the dumper's own page was rewritten. |

### Fingerprints

Loader, 0x08000000–0x08002FFF (12 288 bytes):

```
MD5     0637abe61df78f1191eab1b0b33ee543
SHA256  91ba1b512e232e8c78f38eef2e4f20d61f3247e97fc05ce9bb5213fea6720242
```

The full 512 KiB flash image as stock (loader + `mcu0_004_000`, read over SWD):

```
MD5     230ec1de6492fdf3726470a039482e04
SHA256  7d77c102c2f169b4b4168543643c0fdddf59e511e2eaaf2c73fdfcc3f9959fb6
```

The serial dump's 512 KiB image (its app area holds the dumper and the rest of the old Klipper image):

```
MD5     37dfdb15b3057c4e818dd5d201e10b13
SHA256  a84ea8b6a1262bc4194e0d5976c7c3524ef03d14d8ded8b21c8b7f01af030f63
```

The dumps are Creality's code and are not in this repository.
