#!/usr/bin/env bash
# Builds the emulators: QEMU (a fixed release) plus the machines of this repository - the X2000E
# boards (qemu-system-mipsel), the Allwinner T113 boards and the controller chips
# (qemu-system-arm), the 64-bit Allwinner H616 board of the Sovol SV08 (qemu-system-aarch64) and
# the T113's own RISC-V core, Klipper's main controller on the SPARKX i8's own board
# (qemu-system-riscv64).
#
# usage: build.sh            build (first run: fetch QEMU, configure)
#        build.sh --clean    throw the QEMU tree and the build away first
#        build.sh speedcheck [virt|printers] [options]   do our changes to QEMU cost speed, or run replaced code
#                            in its old form? (tools/speedcheck/speedcheck.py; its head says what it does)
# Work directory: $SCRIBBLER_WORK (default ~/scribbler-work/vm).  Result: <work>/build/qemu-system-{mipsel,arm,aarch64,riscv64}
# Needs: git, a C compiler, meson, ninja, glib2, pixman, libslirp (the printers' network), libusb-1.0
# (this computer's own USB devices for a printer, `scribbler usb ID pc`: QEMU takes it when it is
# installed; without it the emulators have no usb-host and that command says so), GTK 3
# for run.sh's window (and SDL2 if wanted).  SCRIBBLER_CONFIGURE replaces "--enable-gtk" among
# the options for QEMU's configure: the manager needs no window of QEMU's ("--disable-gtk").
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${SCRIBBLER_WORK:-$HOME/scribbler-work/vm}
QEMU_TAG=v11.1.3
QEMU_URL=https://gitlab.com/qemu-project/qemu.git

if [ "${1:-}" = speedcheck ]; then
    shift
    exec python3 "$HERE/tools/speedcheck/speedcheck.py" "$@"
fi

[ "${1:-}" = --clean ] && rm -rf "$WORK/qemu" "$WORK/build"
mkdir -p "$WORK"
if [ ! -d "$WORK/qemu" ]; then
    git clone --depth 1 -b "$QEMU_TAG" "$QEMU_URL" "$WORK/qemu"
fi
cd "$WORK/qemu"
# our changes to QEMU's own files: applied once, onto the untouched release
if grep -q CONFIG_X2000 hw/mips/meson.build && ! grep -q CONFIG_KE_MAINBOARD hw/arm/meson.build; then
    echo "The QEMU tree in $WORK/qemu has an older version of this repository's patch." >&2
    echo "Run build.sh --clean (it fetches QEMU again), or undo the old patch there by hand." >&2
    exit 1
fi
if ! grep -q CONFIG_KE_MAINBOARD hw/arm/meson.build; then
    for p in "$HERE"/patches/*.patch; do git apply "$p"; done
fi
# a tree patched before the Creator 5 came: its files join their lines of the patch (the X2600
# machine the X2000 family's, the Nations chips the controller chips')
if ! grep -q "'x2600.c'" hw/mips/meson.build; then
    sed "s/files('x2000.c', /files('x2000.c', 'x2600.c', /" hw/mips/meson.build > hw/mips/meson.build.new
    mv hw/mips/meson.build.new hw/mips/meson.build
fi
if ! grep -q "'n32g4xx.c'" hw/arm/meson.build; then
    sed "s/files('gd32f303.c', 'gd32h737.c', /files('gd32f303.c', 'gd32h737.c', 'n32g4xx.c', /" hw/arm/meson.build > hw/arm/meson.build.new
    mv hw/arm/meson.build.new hw/arm/meson.build
fi
# ... and before the emulated STM32F4 chips came (the QIDI Plus 4's mainboard chip, the Octopus's)
if ! grep -q "'stm32f4.c'" hw/arm/meson.build; then
    sed "s/'n32g4xx.c', /'n32g4xx.c', 'stm32f4.c', /" hw/arm/meson.build > hw/arm/meson.build.new
    mv hw/arm/meson.build.new hw/arm/meson.build
fi
# ... and before the QIDI Plus 4's board came (the RK3328 machine, beside the RK3562's)
# the TJC X2 touch panel (the QIDI Plus 4's screen)
if ! grep -q "'tjc_x2.c'" hw/arm/meson.build; then
    sed "s/'stm32f4.c', /'stm32f4.c', 'tjc_x2.c', /" hw/arm/meson.build > hw/arm/meson.build.new
    mv hw/arm/meson.build.new hw/arm/meson.build
fi
if ! grep -q "'rk3328.c'" hw/arm/meson.build; then
    sed "s/files('rk3562.c', /files('rk3562.c', 'rk3328.c', /" hw/arm/meson.build > hw/arm/meson.build.new
    mv hw/arm/meson.build.new hw/arm/meson.build
fi
# ... and before the Creator 5's Wi-Fi module (the RTL8821CU on USB) came
if ! grep -q "'raspi3b_scribbler.c'" hw/arm/meson.build; then
    sed "s/  'raspi4b.c'$/  'raspi4b.c', 'raspi3b_scribbler.c'/" hw/arm/meson.build > hw/arm/meson.build.new
    mv hw/arm/meson.build.new hw/arm/meson.build
fi
if ! grep -q "'scribbler_smsc95xx.c'" hw/misc/meson.build; then
    echo "system_ss.add(when: 'CONFIG_USB', if_true: files('scribbler_smsc95xx.c'))" >> hw/misc/meson.build
fi
if ! grep -q "'scribbler_rtl8821cu.c'" hw/misc/meson.build; then
    echo "system_ss.add(when: ['CONFIG_USB', 'CONFIG_SCRIBBLER_WIFI_AP'], if_true: files('scribbler_rtl8821cu.c'))" >> hw/misc/meson.build
fi
# ... and before the EXPERIMENTAL composite USB device (camera + card reader, scribbler_composite.c)
if ! grep -q "'scribbler_composite.c'" hw/misc/meson.build; then
    echo "system_ss.add(when: ['CONFIG_USB', 'CONFIG_USB_STORAGE_CORE'], if_true: files('scribbler_composite.c'))" >> hw/misc/meson.build
fi
# ... and before faults could be set on a printer's storage (the block filter scribbler_storage_faults.c)
if ! grep -q "'scribbler_storage_faults.c'" hw/misc/meson.build; then
    echo "system_ss.add(files('scribbler_storage_faults.c'))" >> hw/misc/meson.build
fi
# A tree patched before a change to QEMU's own files came: those files - and no others - are
# put back as the release has them and the patch's sections for them applied.
#   to_patch MARKER FILE-WITH-THE-MARKER FILES...   (FILES: every file the change touches)
to_patch() {
    marker=$1; has=$2; shift 2
    if grep -q "$marker" "$has"; then return 0; fi
    echo "bringing $* to this repository's patch ($marker)"
    includes=""
    for f in "$@"; do includes="$includes --include=$f"; done
    if ! git checkout HEAD -- "$@" || ! git apply $includes "$HERE"/patches/qemu-*.patch || ! grep -q "$marker" "$has"; then
        echo "The QEMU tree in $WORK/qemu could not be brought to this repository's patch ($*)." >&2
        echo "Run build.sh --clean (it fetches QEMU again and applies the whole patch)." >&2
        exit 1
    fi
}
# ... before the T113's UARTs got their receive FIFOs (serial_mm_set_rx_fifo)
to_patch serial_mm_set_rx_fifo hw/char/serial-mm.c \
    hw/char/serial.c hw/char/serial-mm.c include/hw/char/serial.h include/hw/char/serial-mm.h
# ... before a Cortex-M that locks up stopped until its reset instead of ending the emulator (scribbler_lockup_stops)
to_patch scribbler_lockup_stops hw/intc/armv7m_nvic.c \
    hw/intc/armv7m_nvic.c include/hw/intc/armv7m_nvic.h
# ... before a block's exit to another page was ever linked (helper_lookup_tb_ptr_link)
to_patch lookup_tb_ptr_link accel/tcg/tcg-runtime.h \
    accel/tcg/cpu-exec.c accel/tcg/tcg-runtime.h target/arm/tcg/translate.c
# ... before a domain that only changed its kind stopped counting as one that comes and goes (lost_access)
to_patch lost_access target/arm/helper.c \
    target/arm/helper.c
# ... before a QEMU TLB that is seldom emptied could grow (tlb_grow_locked)
to_patch tlb_grow_locked accel/tcg/cputlb.c \
    accel/tcg/cputlb.c include/hw/core/cpu.h
# ... before the MIPS SWL/SWR stores were done with one look-up (swlr_store_fast)
to_patch swlr_store_fast target/mips/tcg/ldst_helper.c \
    target/mips/tcg/ldst_helper.c
# ... before FPEXC.EN was checked when a floating-point instruction runs (arm_vfpen_at_run)
to_patch arm_vfpen_at_run target/arm/tcg/hflags.c \
    target/arm/internals.h target/arm/tcg/helper-defs.h target/arm/tcg/hflags.c target/arm/tcg/translate-vfp.c \
    target/arm/tcg/translate.c target/arm/tcg/translate.h target/arm/tcg/vfp_helper.c
# ... before user mode's jump cache entries were tagged with the ASID (tb_jmp_tag_map)
to_patch tb_jmp_tag_map include/hw/core/cpu.h \
    accel/tcg/cpu-exec.c accel/tcg/cputlb.c accel/tcg/tb-jmp-cache.h accel/tcg/tb-maint.c \
    accel/tcg/translate-all.c include/accel/tcg/tb-cpu-state.h include/exec/cputlb.h include/hw/core/cpu.h \
    target/arm/cpu.h target/arm/helper.c target/arm/internals.h target/arm/ptw.c target/arm/tcg/hflags.c \
    target/arm/tcg/tlb-insns.c target/arm/tcg/translate.c
# ... before a MIPS change of process kept the kernel's own translations (tb_jmp_cache_note_keep)
to_patch tb_jmp_cache_note_keep accel/tcg/tb-jmp-cache.h \
    accel/tcg/cpu-exec.c accel/tcg/cputlb.c accel/tcg/tb-jmp-cache.h include/exec/cputlb.h include/hw/core/cpu.h \
    target/mips/tcg/system/cp0_helper.c target/mips/tcg/system/tlb_helper.c target/mips/tcg/tcg-internal.h
# ... before the board's watch read the host's CPU time by cycles on Windows (scribbler_cpu_time)
to_patch scribbler_cpu_time system/cpu-timers.c \
    system/cpu-timers.c
# ... before a MIPS FPU operation could take the host's own floating point (mips_fp_fast)
to_patch mips_fp_fast target/mips/tcg/fpu_helper.c \
    target/mips/tcg/fpu_helper.c
# ... before MIPS found its next block from the translated code (gen_jmp_cache_entry)
to_patch gen_jmp_cache_entry target/mips/tcg/translate.c \
    target/mips/tcg/translate.c
# ... before the board's watch beat for the chips' stall watch and slowed a board short of the host (board_bound_pct)
to_patch board_bound_pct include/system/cpu-timers.h \
    include/system/cpu-timers.h system/cpu-timers.c
# ... before a page of data taken out of the TLB emptied a part of the jump cache (tb_jmp_cache_note_page)
to_patch tb_jmp_cache_note_page accel/tcg/tb-hash.h \
    accel/tcg/cpu-exec.c accel/tcg/cputlb.c accel/tcg/tb-hash.h accel/tcg/tb-jmp-cache.h accel/tcg/translate-all.c
# ... before unwinding from the same host pc reused the last answer (unwind_cached)
to_patch unwind_cached accel/tcg/translate-all.c \
    accel/tcg/translate-all.c
# ... before eret after a MIPS TLB exception filled QEMU's TLB (mips_eret_fill)
to_patch mips_eret_fill target/mips/tcg/system/special_helper.c \
    target/mips/tcg/system/special_helper.c target/mips/tcg/system/tlb_helper.c target/mips/tcg/tcg-internal.h
# ... before a MIPS guest TLB entry's pages left only the QEMU TLB indexes that were filled (qemu_filled)
to_patch qemu_filled target/mips/internal.h \
    target/mips/internal.h target/mips/tcg/system/tlb_helper.c
# ... before MIPS TLB exceptions were taken without the big lock (do_interrupt_unlocked)
to_patch do_interrupt_unlocked include/accel/tcg/cpu-ops.h \
    accel/tcg/cpu-exec.c hw/mips/mips_int.c include/accel/tcg/cpu-ops.h target/mips/cpu.c target/mips/internal.h \
    target/mips/system/cp0.c target/mips/system/cp0_timer.c target/mips/tcg/system/tlb_helper.c \
    target/mips/tcg/tcg-internal.h
# ... before MIPS eret went on through the jump cache (DISAS_ERET)
to_patch DISAS_ERET target/mips/tcg/translate.h \
    target/mips/tcg/system/special_helper.c target/mips/tcg/translate.c target/mips/tcg/translate.h
# ... before MIPS SWL/SWR became byte stores in the translated code (gen_swlr_inline)
to_patch gen_swlr_inline target/mips/tcg/translate.c \
    target/mips/tcg/translate.c
# ... before QEMU's TLB grew when pages kept sharing a place (n_conflicts)
to_patch n_conflicts include/hw/core/cpu.h \
    accel/tcg/cputlb.c include/hw/core/cpu.h
# ... before the board's processor could be given a bigger TLB (mips_jtlb_entries)
to_patch mips_jtlb_entries target/mips/cpu.c \
    target/mips/cpu.c target/mips/internal.h target/mips/mips-defs.h target/mips/system/machine.c \
    target/mips/tcg/system/tlb_helper.c
# ... before a lockup kept the processor's state for the machine's chip-fault (lockup_snapshot)
to_patch lockup_snapshot hw/intc/armv7m_nvic.c \
    hw/intc/armv7m_nvic.c include/hw/intc/armv7m_nvic.h
# ... before an idle chip's processor slept to its next timer itself on Windows and macOS too (icount_vcpu_kick)
to_patch icount_vcpu_kick accel/tcg/tcg-accel-ops-rr.c \
    accel/tcg/icount-common.c accel/tcg/tcg-accel-ops-rr.c include/exec/icount.h
# ... before a card's storage that fails showed as a data error, a busy card as busy (sdbus_take_data_error)
to_patch sdbus_take_data_error include/hw/sd/sd.h \
    hw/sd/sd.c hw/sd/sdhci.c hw/sd/allwinner-sdhost.c include/hw/sd/sd.h
# ... before the Allwinner SD controller's version register could be given (scribbler_sdhost_version: the T113's)
to_patch scribbler_sdhost_version hw/sd/allwinner-sdhost.c \
    hw/sd/sd.c hw/sd/sdhci.c hw/sd/allwinner-sdhost.c include/hw/sd/sd.h include/hw/sd/allwinner-sdhost.h
# ... before the X2000's MAC knew the 8-word descriptors Ingenic's own driver asks for (gmac_desc_step)
to_patch gmac_desc_step hw/net/npcm_gmac.c \
    hw/net/npcm_gmac.c
# ... before a chip's line took (and lost) bytes while nobody served its receiver (serial_nobody_listens)
to_patch serial_nobody_listens hw/char/serial.c \
    hw/char/serial.c
# ... before a UART whose pins are not its own reached nothing (serial_mm_set_wired)
to_patch serial_mm_set_wired hw/char/serial-mm.c \
    hw/char/serial.c hw/char/serial-mm.c include/hw/char/serial.h include/hw/char/serial-mm.h
# ... before a board's emulator (no instruction counting) could do device accesses in place (io_in_place_after)
to_patch io_in_place_after accel/tcg/cputlb.c \
    accel/tcg/cputlb.c
# ... before an M-profile machine could halt its processor in a wait loop that only reads memory (arm_spin_wait_hook)
to_patch arm_spin_wait_hook target/arm/cpu.h \
    target/arm/cpu.h target/arm/tcg/helper-defs.h target/arm/tcg/op_helper.c target/arm/tcg/translate.c \
    target/arm/tcg/translate.h
# our own files: linked, so that edits in this repository are what gets built
to_patch scribbler_bcm2835_wdog hw/misc/bcm2835_powermgt.c \
    hw/misc/bcm2835_powermgt.c include/hw/misc/bcm2835_powermgt.h
to_patch scribbler_bcm2835_miniuart include/hw/char/bcm2835_aux.h \
    hw/char/bcm2835_aux.c include/hw/char/bcm2835_aux.h
to_patch sd_blk_erase hw/sd/sd.c \
    hw/sd/sd.c hw/sd/sdhci.c hw/sd/allwinner-sdhost.c include/hw/sd/sd.h
to_patch "mps == 0 && len == 0" hw/usb/hcd-dwc2.c \
    hw/usb/hcd-dwc2.c
"$HERE/tools/link-qemu-tree.sh" "$WORK/qemu" "$HERE"

mkdir -p "$WORK/build"; cd "$WORK/build"
if [ ! -f build.ninja ] || ! grep -q riscv64-softmmu config.status; then
    "$WORK/qemu/configure" --target-list=mipsel-softmmu,arm-softmmu,aarch64-softmmu,riscv64-softmmu --disable-docs \
        --disable-werror --disable-guest-agent --disable-tools ${SCRIBBLER_CONFIGURE:---enable-gtk}
fi
EXE=$([ "${OS:-}" = Windows_NT ] && echo .exe || true)
ninja "qemu-system-mipsel$EXE" "qemu-system-arm$EXE" "qemu-system-aarch64$EXE" "qemu-system-riscv64$EXE"
# QEMU's keyboard maps (the printers' VNC screens need en-us) and device trees: not dependencies of
# the emulators, so a fresh build directory would otherwise have none
# (none without libxkbcommon: then QEMU's ready-made ones in qemu/pc-bios/keymaps are used; a bare
# "ninja" would build everything)
DATA=$(ninja -t targets all | grep -E '^pc-bios/(keymaps|dtb)/[^ /:]*:' | cut -d: -f1 || true)
[ -z "$DATA" ] || ninja $DATA
echo "built: $WORK/build/qemu-system-mipsel, qemu-system-arm, qemu-system-aarch64 and qemu-system-riscv64"
