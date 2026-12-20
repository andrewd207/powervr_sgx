#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
#
# Run one spill probe (docs/porting/sgx2-spilling.md, "Hardware measurement plan") on the
# tablet as the --copy round's pixel task, with the blit's probe flags.
#
#   run.sh NAME [BLIT FLAGS...]
#
# NAME.s here is assembled with our sgx2-asm (comment lines dropped) and run the way
# tools/tablet/probe-run.sh runs a probe, except that the base line's BLIT= is replaced by
# $BLIT (a blit with --probe-page-sa, --probe-reps and --probe-target) and the flags after
# NAME go into BL after --copy --probe=FILE. Prints the probe's o0 (un-rotated), its count,
# the probe page and timing lines, and the dmesg fault count.
#
# Environment:
#   BLIT   the blit's name in /root/instr on the tablet (default blitspill)
#   BASE   the --copy base line in /root/instr (default s-r1-w.line: window 12)
#   ASM    sgx2-asm (default this worktree's build/m544-sp native one)
#   TABLET tools/tablet of the main checkout, for run-copy.sh
#   DUMP   set: --probe-dump too
#   DUMPFILE  a local path: --probe-dump-file too, the target's words copied back there (o0
#          rotated left by 8, as the blit has them) and the layout lines printed
#   G      a number put for @G@ in NAME.s (the g-register sweep, Gn.s)
#   PROBES the directory NAME.s is in (default this one; ../regwin for the window probes)
#   KO     a module on the tablet put for the base line's KO= (e.g. /root/powervr_sgx-cmb3.ko)
set -u
[ $# -ge 1 ] || { sed -n 5,26p "$0"; exit 1; }
NAME=$1
shift
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../../.." && pwd)
HOST=${HOST:-root@tablet}
X="-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=8"
BLIT=${BLIT:-blitspill}
BASE=${BASE:-s-r1-w.line}
ASM=${ASM:-$top/build/m544-sp/native/src/sgx/isa/sgx2-asm}
TABLET=${TABLET:-$(cd "$top/../.." && pwd)/tools/tablet}
TMP=${TMPDIR:-/tmp}/spill-probe.$$
O0_ROTATE_BITS=8	# the blit prints o0 rotated left by 8 (probe-run.sh)
WORD_MASK=0xffffffff
RUN_TIMEOUT_S=150

mkdir -p "$TMP" || exit 1
trap 'rm -rf "$TMP"' EXIT
PROBES=${PROBES:-$here}
grep -v '^#' "$PROBES/$NAME.s" | sed "s/@G@/${G:-0}/g" > "$TMP/$NAME.s"
"$ASM" "$TMP/$NAME.s" > "$TMP/$NAME.txt" || { echo "$NAME: ASM FAIL"; exit 1; }
FLAGS="--copy --probe=/root/instr/p-$NAME.txt${DUMP:+ --probe-dump}${DUMPFILE:+ --probe-dump-file=/root/instr/d-$NAME.bin}${*:+ $*}"

scp -q $X "$TMP/$NAME.txt" $HOST:/root/instr/p-$NAME.txt || exit 1
ssh $X $HOST "cd /root/instr; sed -e 's|BL=\"[^\"]*\"|BL=\"$FLAGS\"|' -e 's|BLIT=[^ ]*|BLIT=$BLIT|' ${KO:+-e 's|KO=[^ ]*|KO=$KO|'} $BASE > pr-$NAME.line" ||
	exit 1
(cd "$TABLET" && timeout $RUN_TIMEOUT_S ./run-copy.sh P$NAME "" "" sgx544_ukernel-dropconst-tag.bin pr-$NAME.line \
	>/dev/null 2>&1)
out=$(ssh $X $HOST "grep -E '^(probe|secondary PDS)' /root/instr/o-P$NAME.txt")
faults=$(ssh $X $HOST "dmesg | grep -cE 'fault|timed out'")
# one result line a round (-n): o0 un-rotated and its count
res=$(echo "$out" | grep -E '^probe: 0x[0-9a-f]+ \(' | while read -r _ v cnt; do
	printf '0x%08x %s ' $(( ((v >> O0_ROTATE_BITS) | (v << (32 - O0_ROTATE_BITS))) & WORD_MASK )) "$cnt"
done)
v=$res
echo "$NAME o0=${res:-NONE} faults=$faults | flags: $*"
# --probe-dump's histogram (`probe: 0xV xN`), un-rotated too
echo "$out" | grep -E '^probe: 0x[0-9a-f]+ x[0-9]+' | while read -r _ v n; do
	printf 'o0 0x%08x %s\n' $(( ((v >> O0_ROTATE_BITS) | (v << (32 - O0_ROTATE_BITS))) & WORD_MASK )) "$n"
done
echo "$out" | grep -vE '^probe: 0x' | head -40
[ -z "${DUMPFILE:-}" ] || scp -q $X $HOST:/root/instr/d-$NAME.bin "$DUMPFILE" || echo "$NAME: no dump file"
[ -n "$v" ]
