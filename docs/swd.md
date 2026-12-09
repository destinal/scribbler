# The mainboard chip's debug port (SWD)

On the K1 family's boards the mainboard chip (a GD32F303, "mcu0") has its debug port wired to
the board's computer: SWCLK to PA06 and SWDIO to PA10 of the X2000. A system on the board can
work the two pins by hand and read or write the chip's whole flash through them, loader
included, with no working loader needed. The nocry project's rescue system does this
(`nocry-mcu`), and scribbler models the port so that such a tool can be tried on a virtual
printer before it meets a real chip.

The model is made for one job: reading and writing flash. It is not a debugger's target.

## When it is there

The port is there when the mainboard chip of a K1-family printer runs its program in an
emulated processor (`run=emulated`, or the chip set to emulated on the Hardware page). The
host then starts both emulators with `swd=on`. A simulated chip has no flash controller and no
core to halt, so it has no port: the two pins are plain pins with nothing on them, and a tool
that tries gets no answer.

The other two chips of a K1 (tool head, bed) have no debug wires to the board's computer on
the real board, and none here.

## The parts

| Part | Where | What it does |
|---|---|---|
| The wire | `qemu/hw/misc/scribbler_swd.h` (`SwdWire`), used by `qemu/hw/mips/x2000.c` | Takes each rising edge of SWCLK with what the system drives on SWDIO; finds line resets, the JTAG-to-SWD sequence and requests; checks the request's parity; drives SWDIO for the chip (ACK, data, parity) |
| The link | `SwdLink`, the file `world.swd` in the printer's run folder | Carries one whole transaction at a time from the board's emulator to the chip's and the answer back |
| The debug port | `SwdDp` in the same header, served by `qemu/hw/arm/gd32f303.c` | An ARM SW-DP with one memory access port; its memory accesses go to the chip's own address space |
| The flash controller | `qemu/hw/arm/gd32_fmc.h` | The GD32F30x's FMC, the same one for the chip's own program and for the debug port |

Whole transactions cross between the two emulators, not single clock edges. The bits on the
two pins are exact all the same: once the chip's ACK is known, so is everything else it puts
on SWDIO in that transaction.

## What is modelled

**The wire** (ARM Debug Interface v5, IHI 0031)

- After power-on the port is a JTAG port and answers nothing until the 16-bit JTAG-to-SWD
  sequence (0xE79E, low bit first) has come, with a line reset after it.
- Line reset: 50 or more clocks with SWDIO high. The first request after one must be a read
  of DPIDR; anything else and the port stays silent until the next line reset.
- A request is 8 bits (start, APnDP, RnW, A2, A3, parity, stop, park). A request with a wrong
  parity, stop or park bit gets no answer, and the port stays silent until a line reset.
- One clock of turnaround, three ACK bits (OK, FAULT; no answer reads as 111 through the
  pull-up), then 32 data bits and their parity, low bit first, with a turnaround where the
  direction changes.
- A write whose data parity is wrong is not done and sets WDATAERR.
- SWDIO let go by both sides reads high.

**The pins** (GD32F30x User Manual Rev 3.0, 8.4.3 and 8.5.10; the same on an STM32F103, RM0008)

- After every reset of the chip SWDIO (PA13) and SWCLK (PA14) belong to the debug port, with
  PA15, PB3 and PB4 for JTAG. The chip's program can take them over by writing SWJ_CFG (bits
  26:24 of AFIO_PCF0): 010 keeps SWD and frees the three JTAG pins, 100 turns SWD off too.
  With 100 the port hears nothing on the two wires and a tool gets no answer (the ACK reads
  111), until the chip is reset: SWJ_CFG is back to 000 from the moment the reset begins.
- So a tool reaches such a chip only while it is held in reset, while Creality's loader runs
  (the K1 mainboard chip's loader does not touch AFIO, and a real chip answered SWD in it), or
  once it is halted at its reset (DEMCR VC_CORERESET) before the program runs.
  The debug port's own registers keep their values meanwhile: they are lost only with the
  power.
- What the programs do: the K1 family's stock mcu0 programs (mcu0_004) never write SWJ_CFG,
  so SWD works the whole time they run. Other Creality programs we run do write it: 100 in
  the Ender-3 V3 KE's, CR-10 SE's, Ender-5 Max's, Hi's and SPARKX's; 010 in the K2's and the
  K3 tool head's (SWD stays). Each change shows in the chip's log
  (`scribbler log NAME mcu`): "the program set AFIO_PCF0 SWJ_CFG to 100 ...".

**The debug port**

- DPIDR 0x2BA01477 (what a real K1 Max's chip answered to nocry-mcu).
- CTRL/STAT with the power-up requests and their acknowledgements, the sticky flags
  (STICKYERR, WDATAERR, STICKYCMP, STICKYORUN) and READOK; ABORT clears them.
- With a sticky flag set, every request but a read of DPIDR or CTRL/STAT and a write of ABORT
  gets FAULT.
- SELECT, RDBUFF, RESEND, and DLCR (kept; the turnaround stays one clock).

**The memory access port**

- CSW: sizes of 8, 16 and 32 bits; no increment or increment by the size; DeviceEn reads 1.
- TAR, DRW, the banked BD0 to BD3, BASE 0xE00FF003, IDR 0x24770011.
- Reads are posted: a read's answer is the result of the read before it, the last one comes
  from RDBUFF.
- TAR's increment runs inside 4 KiB and wraps there. (ARM guarantees only 1 KiB; a tool should
  write TAR again at each 1 KiB, as nocry-mcu does.)
- Bytes and half words travel in their own byte lanes of the 32 bits.
- An access to an address with nothing at it is a bus error: STICKYERR.

**The core's debug registers** (ARMv7-M, DDI 0403)

- DHCSR: the key, C_DEBUGEN, C_HALT; S_HALT, S_REGRDY, S_RESET_ST (reads once).
- DEMCR: VC_CORERESET, so that a reset ends with the core halted before its first instruction.
- AIRCR: SYSRESETREQ resets the chip, the flash controller with it (locked again).
- While halted nothing of the chip runs: not its program, and not Creality's loader either.
- A reset or a power cut (the board's PA07 and PB28) reaches the port as it does on the chip:
  a power cut puts it back to its power-on state.

**The flash controller** (GD32F30x User Manual Rev 3.0, chapter 2; GD32F303xB data sheet
Rev 1.1, table 4-21)

- Locked after a reset; the two keys open it; a wrong key is a bus error.
- Page erase (2 KiB pages), mass erase, word and half-word programming, BUSY, ENDF, PGERR,
  WPERR, START cleared when the operation ends.
- Programming over anything that is not erased sets PGERR and writes nothing, except a value
  of zero. With bit programming enabled (WSEN.BPEN) bits go from 1 to 0.
- Through the debug port the operations take the data sheet's typical times: 47.5 µs to
  program a word or half word, 45 ms for a page erase, 1 s for a mass erase. BUSY reads 1 for
  that long. These are typical figures, not limits: the same table allows up to 215 µs,
  800 ms and 12 s. `scribbler set NAME flash_times=max` makes the chip take those longest
  times from its next start (`flash_times=typical` is the default again), so a tool's waits
  can be tried against the slow end. `flash_times=5000` sets the time for a word to that many
  microseconds, past anything the data sheet allows, with the erases at their longest. Spread
  from one write to the next is not modelled.
- A command or a program write that comes while BUSY is dropped. The manual does not say what
  the chip does then; dropping makes a tool that does not wait show.
- What is written stays: the program's area goes into the chip's flash file
  (`chip-flash/<chip>.bin`), the loader's first 12 KiB into `<chip>.bin.loader` beside it.

**For trying a tool**

- When the port's host lets the core go, the chip's log (`scribbler log NAME mcu`) says what
  was done to the flash meanwhile: pages erased, words programmed, the shortest time from one
  program write to the next, and how many writes were dropped because they came while BUSY.
- `flash_times` (above) makes the chip slow.
- One access through the port can be made to fail, to see a tool recover from a sticky error:
  the chip emulator's machine property `swd-fault-in` (through its QMP socket, `mcu-qmp.sock`
  in the printer's run folder: `qom-set /machine swd-fault-in N`) answers the Nth memory
  access from then with a bus error. It has no setting in scribbler itself.

## What is not modelled

- JTAG, SWO, the WAIT answer (every access is finished before the next request could come),
  packed transfers, pushed compare and verify, the data phase of overrun detection.
- Core register access (DCRSR, DCRDR), single stepping, breakpoints and watchpoints, the ROM
  table's contents, the debug registers of GigaDevice's own (DBG_CTL).
- Flash write protection, the option bytes, read protection. A real chip with read protection
  set would refuse flash reads over the port; the model never does.
- Spread of the flash operations' times between chips or between writes: they are all
  typical, or all the longest (`flash_times=max`). A tool with a fixed wait shorter than the
  longest time passes at the default and is not proven on every real chip; try it at `max`.
- Any limit on the clock. The model takes any SWCLK period, however short or long; a real
  port has a maximum frequency and, bit-banged from Linux, a tool is far below it.

## What each answer rests on

| Answer | Rests on |
|---|---|
| The wire protocol, the DP and AP registers | ARM's specification (IHI 0031) |
| DPIDR 0x2BA01477 | A real K1 Max chip's answer, as nocry reported it; also the Cortex-M4's known value |
| IDR 0x24770011, BASE 0xE00FF003 | The Cortex-M4's AHB-AP as ARM documents it; not read from a real K1 |
| DHCSR, DEMCR, AIRCR | ARM's specification (DDI 0403) |
| The pins and SWJ_CFG (000, 001, 010, 100; others no effect; reads 0) | GigaDevice's user manual (8.4.3, 8.5.10: "write-only (when read, the value is undefined)"); RM0008 for the STM32F103 |
| FMC registers, keys, flags, the zero exception, bit programming | GigaDevice's user manual |
| Operation times | The data sheet's typical values (47.5 µs a word); its maximum values with `flash_times=max` (215 µs) |
| Commands while BUSY are dropped | Our choice; the manual is silent |
| The flash-size word at 0x1FFFF7E0 | The user manual |
| The first 12 KiB (Creality's loader) | Nothing: scribbler has no copy of Creality's loader, so the area reads erased (0xFF) until something is written there. What is written is kept and read back, but the chip still starts through scribbler's own model of the loader |

## Trying it

`qemu/hw/misc/scribbler_swd_test.c` is the whole model on a bench, with no emulator around
it: a host that works the two pins one bit at a time, in the same order of pin operations as
nocry-mcu, against a chip with 512 KiB of flash.

    cd qemu/hw/misc && cc -o t scribbler_swd_test.c && ./t

It opens the port, reads the IDs and 64 KiB of flash, checks byte lanes and the address
count, bus errors and ABORT, both parity errors, the halt at reset, the unlock, a page erase
with its BUSY time, programming with PGERR and the zero exception, a write while BUSY, and
then a whole image written and read back. Everything runs twice, with a clock period of 2 ns
and of 20 µs: nothing but the number of BUSY polls may differ.

On a virtual K1 with the nocry rescue system (see the README's section on starting a system
of your own), the tool itself does it:

    nocry-mcu --family k1 --chip mcu0 backup --out /tmp/backup
    nocry-mcu --family k1 --chip mcu0 restore /tmp/backup/<name>-full.bin
