#!/usr/bin/env bash
# Builds upstream Klipper's firmware for a generic Klipper board, as its user would with
# "make menuconfig" (F5: generic Klipper printers) - for tests, and for a user who has no
# klipper.bin of their own. Klipper is GPL-3.0; it is fetched and built here, not kept in
# this repository. A real printer's own klipper.bin (the one flashed into the board) is what a
# printer should be made with where there is one.
#
# usage: build-klipper-generic.sh BOARD [KLIPPER_COMMIT]
#   BOARD: octopus-v1.1   STM32F446, 32 KiB boot loader, 12 MHz crystal, USB (PA11/PA12)
#          ebb36-v1.2     STM32G0B1, no boot loader, 8 MHz crystal, CAN on PB0/PB1 at 1 Mbit/s
#          skr-mini-e3-v3 STM32G0B1, 8 KiB boot loader, 8 MHz crystal, USB (PA11/PA12)
#          plus4-mainboard  STM32F401 (the QIDI Plus 4's "U_1"), 32 KiB boot loader, 8 MHz crystal, USART1 PA10/PA9 at 500000
#          plus4-toolhead   STM32F103 (the QIDI Plus 4's tool head), 8 KiB boot loader (Katapult), 8 MHz crystal,
#                           USART1 PB7/PB6 at 500000
#          skr-pico       RP2040 (BTT SKR Pico V1.0), no boot loader, GENERIC_03H with CLKDIV 4, USB
#          skr-pico-uart  the same on "UART0 on GPIO0/GPIO1" at 250000: for a Raspberry Pi on its serial pins
#                         (BTT's Klipper README for the board); both give klipper-BOARD.uf2, not .bin
#          k1-mainboard   the Creality K1 family's mainboard chip (a GD32F303, built as an STM32F103), 8 MHz crystal,
#                         USART2 PA3/PA2 at 230400, behind Creality's loader: from 0x08003000 with a version
#                         ("mcu0_000_000") at 0x200 of the program, which the loader looks for before it starts one.
#                         Klipper has neither for an F103: two lines are changed in the checkout, as Creality's
#                         own Klipper does it (a 12 KiB boot loader choice; the version's section in the
#                         linker script), and put back afterwards
#          For the Plus 4 give KLIPPER_COMMIT 96ab906946ed558b961a7d8e0e56fb6aebf15316 (v0.12.0-65), the Klipper of QIDI's
#          image PLus4_2024_6_29: its klippy does not talk to firmware built from Klipper v0.13 ("Multi-byte msgtag").
#   KLIPPER_COMMIT: default bfb71bc2 (v0.12.0-125, 2024-03-15): the Klipper of BTT's CB1 image V2.3.4,
#          so that the chips' firmware is the one that image's own checkout would build.
# Needs: git, make, python3, an arm-none-eabi-gcc on PATH (or CROSS_PREFIX=/path/to/arm-none-eabi-).
# Result: $SCRIBBLER_WORK/cache/klipper-generic/klipper-BOARD.bin (and .dict, .config)
set -euo pipefail
BOARD=${1:-}
KLIPPER_URL=https://github.com/Klipper3d/klipper.git
KLIPPER_COMMIT=${2:-bfb71bc2dc63f2911a11ebf580f82b1e8b2706c4}
WORK=${SCRIBBLER_WORK:-$HOME/scribbler-work/vm}
OUT=$WORK/cache/klipper-generic
SRC=$OUT/klipper-src
CROSS_PREFIX=${CROSS_PREFIX:-arm-none-eabi-}
case "$BOARD" in
    octopus-v1.1)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_STM32=y
CONFIG_MACH_STM32F446=y
CONFIG_STM32_FLASH_START_8000=y
CONFIG_STM32_CLOCK_REF_12M=y
CONFIG_STM32_USB_PA11_PA12=y"
        WANT=CONFIG_STM32_USB_PA11_PA12=y ;;
    ebb36-v1.2)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_STM32=y
CONFIG_MACH_STM32G0B1=y
CONFIG_STM32_FLASH_START_0000=y
CONFIG_STM32_CLOCK_REF_8M=y
CONFIG_STM32_MMENU_CANBUS_PB0_PB1=y
CONFIG_CANBUS_FREQUENCY=1000000"
        WANT=CONFIG_CANBUS_FREQUENCY=1000000 ;;
    skr-mini-e3-v3)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_STM32=y
CONFIG_MACH_STM32G0B1=y
CONFIG_STM32_FLASH_START_2000=y
CONFIG_STM32_CLOCK_REF_8M=y
CONFIG_STM32_USB_PA11_PA12=y"
        WANT=CONFIG_STM32_USB_PA11_PA12=y ;;
    plus4-mainboard)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_STM32=y
CONFIG_MACH_STM32F401=y
CONFIG_STM32_FLASH_START_8000=y
CONFIG_STM32_CLOCK_REF_8M=y
CONFIG_STM32_SERIAL_USART1=y
CONFIG_SERIAL_BAUD=500000"
        WANT=CONFIG_SERIAL_BAUD=500000 ;;
    plus4-toolhead)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_STM32=y
CONFIG_MACH_STM32F103=y
CONFIG_STM32_FLASH_START_2000=y
CONFIG_STM32_CLOCK_REF_8M=y
CONFIG_STM32_SERIAL_USART1_ALT_PB7_PB6=y
CONFIG_SERIAL_BAUD=500000"
        WANT=CONFIG_STM32_SERIAL_USART1_ALT_PB7_PB6=y ;;
    skr-pico|skr-pico-uart)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_RPXXXX=y
CONFIG_MACH_RP2040=y
CONFIG_RPXXXX_FLASH_START_0100=y
CONFIG_RP2040_FLASH_GENERIC_03=y"
        if [ "$BOARD" = skr-pico ]; then
            CONFIG="$CONFIG
CONFIG_RPXXXX_USB=y"
            WANT=CONFIG_RPXXXX_USB=y
        else
            CONFIG="$CONFIG
CONFIG_RPXXXX_SERIAL_UART0_PINS_0_1=y
CONFIG_SERIAL_BAUD=250000"
            WANT=CONFIG_RPXXXX_SERIAL_UART0_PINS_0_1=y
        fi ;;
    k1-mainboard)
        CONFIG="CONFIG_LOW_LEVEL_OPTIONS=y
CONFIG_MACH_STM32=y
CONFIG_MACH_STM32F103=y
CONFIG_STM32_FLASH_START_3000=y
CONFIG_STM32_CLOCK_REF_8M=y
CONFIG_STM32_SERIAL_USART2=y
CONFIG_SERIAL_BAUD=230400"
        WANT=CONFIG_STM32_FLASH_START_3000=y ;;
    *) echo "BOARD: octopus-v1.1, ebb36-v1.2, skr-mini-e3-v3, plus4-mainboard, plus4-toolhead, skr-pico, skr-pico-uart or k1-mainboard" >&2; exit 2 ;;
esac
command -v "${CROSS_PREFIX}gcc" >/dev/null || { echo "no ${CROSS_PREFIX}gcc: install an ARM cross compiler (arm-none-eabi-gcc, -newlib) or give CROSS_PREFIX" >&2; exit 1; }

mkdir -p "$OUT"
if [ ! -d "$SRC/.git" ]; then
    git clone -q "$KLIPPER_URL" "$SRC"
fi
git -C "$SRC" fetch -q origin "$KLIPPER_COMMIT" 2>/dev/null || true
git -C "$SRC" -c advice.detachedHead=false checkout -q "$KLIPPER_COMMIT"
if [ "$BOARD" = k1-mainboard ]; then
    # Creality's loader: a 12 KiB boot loader for an F103, and its version at 0x200 of the program (put back below)
    sed -i -e 's/^\( *\)config STM32_FLASH_START_4000$/\1config STM32_FLASH_START_3000\n\1    bool "12KiB bootloader (Creality'"'"'s)" if MACH_STM32F103\n&/' \
        -e 's/^\( *\)default 0x8004000 if STM32_FLASH_START_4000$/\1default 0x8003000 if STM32_FLASH_START_3000\n&/' "$SRC/src/stm32/Kconfig"
    sed -i 's/^\( *\)_text_vectortable_end = \.;$/&\n\1. = _text_vectortable_start + 0x200;\n\1KEEP(*(.creality_version))/' "$SRC/src/generic/armcm_link.lds.S"
    printf '%s\n' 'static const char creality_version[32] __attribute__((section(".creality_version"), used)) = "mcu0_000_000";' \
        >> "$SRC/src/stm32/stm32f1.c"
    trap 'git -C "$SRC" checkout -q -- src/stm32/Kconfig src/generic/armcm_link.lds.S src/stm32/stm32f1.c' EXIT
fi
printf '%s\n' "$CONFIG" > "$SRC/.config"
make -C "$SRC" CROSS_PREFIX="$CROSS_PREFIX" olddefconfig >/dev/null
grep -q "^$WANT\$" "$SRC/.config" || { echo "Klipper's configuration did not take $WANT" >&2; exit 1; }
make -C "$SRC" CROSS_PREFIX="$CROSS_PREFIX" clean >/dev/null
# (a GCC newer than this Klipper - 13 and up - links its ARM unwinder into an F4 build, whose linker script has no
# .ARM.exidx bounds; the unwinder is never called: its two symbols are given, as Klipper's later linker script does)
make -C "$SRC" CROSS_PREFIX="$CROSS_PREFIX" CC="${CROSS_PREFIX}gcc -Wl,--defsym=__exidx_start=0 -Wl,--defsym=__exidx_end=0" \
    -j"${JOBS:-4}" >/dev/null
# (an RP2040 without a boot loader: the .uf2, what is copied onto the chip's boot drive; scribbler takes it as it is)
if [ -f "$SRC/out/klipper.bin" ]; then
    cp "$SRC/out/klipper.bin" "$OUT/klipper-$BOARD.bin"
else
    cp "$SRC/out/klipper.uf2" "$OUT/klipper-$BOARD.uf2"
fi
cp "$SRC/out/klipper.dict" "$OUT/klipper-$BOARD.dict"
cp "$SRC/.config" "$OUT/klipper-$BOARD.config"
echo "built: $(ls "$OUT/klipper-$BOARD".{bin,uf2} 2>/dev/null) (Klipper $(git -C "$SRC" describe --tags --always))"
