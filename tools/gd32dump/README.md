# gd32dump

Reads the whole flash of a GD32 behind Creality's serial boot loader, loader included,
and leaves the chip as it was. It runs on the printer's own Linux. Tested on the K1
mainboard's mcu0 (`mcu0_120_G32`). How it works:
[docs/gd32-bootloader.md](../../docs/gd32-bootloader.md#gd32dump-the-whole-procedure-in-one-tool).

## Build

It's one C file for the printer's MIPS SoC. Build it static with any mipsel Linux cross
compiler, for example a Buildroot toolchain:

    mipsel-linux-gcc -O2 -static -o gd32dump gd32dump.c

The dumper's 56 bytes are embedded in `gd32dump.c`. `stream.S` is their source:

    clang --target=thumbv6m-none-eabi -c stream.S -o stream.o
    ld.lld -Ttext=0x08003000 -e 0x08003000 -o stream.elf stream.o
    llvm-objcopy -O binary stream.elf stream.bin

## Run

    gd32dump --swd-verify --out /tmp/dump

- **Under nocry recovery** it resets the chips through the GPIO character device. It then
  leaves a small background process holding the power and reset lines.
- **On the stock system** it uses Creality's `/usr/bin/mcu_reset.sh`. Stop Klipper first:
  `gd32dump` won't open a port another process has open.
- `--swd-verify` only applies to the K1 mainboard's mcu0, whose SWD pins reach the SoC.
- Loader IDs other than `*_G32` need `--force`, plus the right `--usart` and
  `--usart-style`.

## Test without hardware

`fake-loader.py` acts as the loader on a pseudo-terminal, starting from a flash image:

    python3 fake-loader.py flash.bin &          # prints e.g. /dev/pts/12
    cc -O2 -o gd32dump-host gd32dump.c
    ./gd32dump-host --tty /dev/pts/12 --reset none --no-busy-check --out /tmp/t

The fake prints "STOCK" when the app starts if its flash ended up as it began.
