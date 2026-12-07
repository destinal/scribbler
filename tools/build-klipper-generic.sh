#!/usr/bin/env bash
# Builds upstream Klipper's firmware for a generic Klipper board, as its user would with
# "make menuconfig" (F5: generic Klipper printers) - for tests, and for a user who has no
# klipper.bin of their own at hand. Klipper is GPL-3.0; it is fetched and built here, not kept in
# this repository. A real printer's own klipper.bin (the one flashed into the board) is what a
# printer should be made with where there is one.
#
# usage: build-klipper-generic.sh BOARD [KLIPPER_COMMIT]
#   BOARD: octopus-v1.1   STM32F446, 32 KiB boot loader, 12 MHz crystal, USB (PA11/PA12)
#          ebb36-v1.2     STM32G0B1, no boot loader, 8 MHz crystal, CAN on PB0/PB1 at 1 Mbit/s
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
    *) echo "BOARD: octopus-v1.1 or ebb36-v1.2" >&2; exit 2 ;;
esac
command -v "${CROSS_PREFIX}gcc" >/dev/null || { echo "no ${CROSS_PREFIX}gcc: install an ARM cross compiler (arm-none-eabi-gcc, -newlib) or give CROSS_PREFIX" >&2; exit 1; }

mkdir -p "$OUT"
if [ ! -d "$SRC/.git" ]; then
    git clone -q "$KLIPPER_URL" "$SRC"
fi
git -C "$SRC" fetch -q origin "$KLIPPER_COMMIT" 2>/dev/null || true
git -C "$SRC" -c advice.detachedHead=false checkout -q "$KLIPPER_COMMIT"
printf '%s\n' "$CONFIG" > "$SRC/.config"
make -C "$SRC" CROSS_PREFIX="$CROSS_PREFIX" olddefconfig >/dev/null
grep -q "^$WANT\$" "$SRC/.config" || { echo "Klipper's configuration did not take $WANT" >&2; exit 1; }
make -C "$SRC" CROSS_PREFIX="$CROSS_PREFIX" clean >/dev/null
# (a GCC newer than this Klipper - 13 and up - links its ARM unwinder into an F4 build, whose linker script has no
# .ARM.exidx bounds; the unwinder is never called: its two symbols are given, as Klipper's later linker script does)
make -C "$SRC" CROSS_PREFIX="$CROSS_PREFIX" CC="${CROSS_PREFIX}gcc -Wl,--defsym=__exidx_start=0 -Wl,--defsym=__exidx_end=0" \
    -j"${JOBS:-4}" >/dev/null
cp "$SRC/out/klipper.bin" "$OUT/klipper-$BOARD.bin"
cp "$SRC/out/klipper.dict" "$OUT/klipper-$BOARD.dict"
cp "$SRC/.config" "$OUT/klipper-$BOARD.config"
echo "built: $OUT/klipper-$BOARD.bin (Klipper $(git -C "$SRC" describe --tags --always))"
