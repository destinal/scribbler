#!/bin/sh
# Host check of the MIPS Cause writes that a TLB exception taken without the BQL relies on (see causerace.c).
# usage: tools/speedcheck/causerace.sh QEMUTREE    (QEMUTREE: a patched QEMU source tree, as build.sh makes it)
# Passes when: the tree writes Cause only through mips_cause_update() and qatomic_or/and; the cut function loses
# no interrupt line in 20 M changes against a vCPU thread writing ExcCode/BD; and the old way (-DBREAK=1) does.
set -e
T=$1; D=$(cd "$(dirname "$0")" && pwd); O=${TMPDIR:-/tmp}/causerace.$$
[ -f "$T/target/mips/internal.h" ] || { echo "usage: $0 QEMUTREE (a patched QEMU source tree)"; exit 2; }
mkdir -p $O; trap 'rm -rf $O' EXIT
# 1. no other kind of write of Cause in the MIPS code (a plain store would race with the lines)
if grep -rnE 'CP0_Cause *(\|=|&=|\^=|=[^=])' "$T/target/mips" "$T/hw/mips" | grep -v 'mips_cause_update'; then
    echo "causerace: FAILED - Cause written directly above (use mips_cause_update() or qatomic_or/and)"; exit 1
fi
grep -q 'qatomic_or(&env->CP0_Cause' "$T/hw/mips/mips_int.c" && grep -q 'qatomic_and(&env->CP0_Cause' "$T/hw/mips/mips_int.c" ||
    { echo "causerace: FAILED - mips_int.c does not set/clear the lines with qatomic_or/and"; exit 1; }
# 2. the patched function itself
awk '/^static inline void mips_cause_update/,/^}/' "$T/target/mips/internal.h" > $O/causerace-cut.inc
[ -s $O/causerace-cut.inc ] || { echo "causerace: FAILED - no mips_cause_update() in $T/target/mips/internal.h"; exit 1; }
cp "$D/causerace.c" $O/
CC=${CC:-cc}
$CC -O2 -pthread -o $O/good $O/causerace.c
$CC -O2 -pthread -DBREAK=1 -o $O/bad $O/causerace.c
$O/good || { echo "causerace: FAILED - lines lost with mips_cause_update()"; exit 1; }
if $O/bad; then echo "causerace: FAILED - the old way lost nothing: the check cannot see a race on this host"; exit 1; fi
echo "causerace: passed (the old way loses lines, mips_cause_update() none)"
