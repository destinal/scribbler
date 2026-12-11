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
# Our changes to QEMU's own files (patches/): every file the patch touches is made what the
# release plus the patch has it. A new tree gets the whole patch; a tree patched by an older
# version of this repository gets each section that changed since, and loses changes of the
# patch that are no longer in it - so `git pull` and build.sh are enough, never --clean.
# Files that are right already are not written (nothing is rebuilt for them). How: the patch
# is applied to a scratch index of the release (HEAD), and each file of the tree compared with it.
bring_to_patch() {
    want_index="$WORK/qemu-patched.index"
    rm -f "$want_index"
    GIT_INDEX_FILE="$want_index" git read-tree HEAD
    for p in "$HERE"/patches/*.patch; do
        if ! GIT_INDEX_FILE="$want_index" git apply --cached "$p"; then
            echo "$p does not apply to QEMU $QEMU_TAG in $WORK/qemu (is its HEAD the release?)" >&2
            rm -f "$want_index"
            exit 1
        fi
    done
    patched=$(GIT_INDEX_FILE="$want_index" git diff --cached --name-only HEAD)
    # (tracked files changed in the tree that the patch no longer touches: as the release has them)
    for f in $(git diff --name-only HEAD); do
        if ! printf '%s\n' "$patched" | grep -qxF "$f"; then
            echo "putting $f back as the release has it (no longer in this repository's patch)"
            git checkout HEAD -- "$f"
        fi
    done
    for f in $patched; do
        want=$(GIT_INDEX_FILE="$want_index" git rev-parse ":$f")
        have=none
        [ -f "$f" ] && [ ! -L "$f" ] && have=$(git hash-object -- "$f")
        if [ "$want" != "$have" ]; then
            echo "bringing $f to this repository's patch"
            rm -f "$f"
            GIT_INDEX_FILE="$want_index" git checkout-index -f -- "$f"
        fi
    done
    rm -f "$want_index"
}
bring_to_patch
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
