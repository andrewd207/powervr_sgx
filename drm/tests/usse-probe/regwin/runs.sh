#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
#
# The register-window rounds: can a pixel task's window go past 28 registers? Each run is
# ../spill/run.sh with a probe here (S, A, B) as the --copy round's pixel task over a
# 128 x 128 target, the pixel control word set by -m 1= and, in two runs, DOUTU word 0's
# b24-31 by --probe-doutu-units. Expected o0 on every pixel: S 0xf, A 0x7, B 0xf.
#
#   runs.sh [RUN...]    (default every run; names below)
#
# Environment as ../spill/run.sh; BLIT defaults to blitregwin and KO to
# /root/powervr_sgx-cmb3.ko. No run sets pctl b30.
here=$(cd "$(dirname "$0")" && pwd)
export PROBES=$here BLIT=${BLIT:-blitregwin} KO=${KO:-/root/powervr_sgx-cmb3.ko} DUMP=1
WIN28=0x3801e000	# b27-29 = 7: 28 registers
B31_7=0xb801e000	# b31 and b27-29 = 7: 92 if b27-31 is one field, 28 if b31 is ignored
B31_1=0x8801e000	# b31 and b27-29 = 1: 68 if one field, 4 if ignored
B31_4=0xa001e000	# b31 and b27-29 = 4: 80 if one field, 16 if ignored
LOAD="--probe-target=128 -n 1"	# 16384 pixels: neighbouring instances share the bank
run() { name=$1 probe=$2; shift 2; echo "### $name"; sh "$here/../spill/run.sh" "$probe" $LOAD "$@"; }
for r in ${*:-s28 a28 b28 a_b31_7 b_b31_7 a_b31_4 b_b31_4 a_b31_1 a_du8 a_du12 b_du12}; do
	case $r in
	s28) run $r S -m 1=$WIN28 ;;
	a28) run $r A -m 1=$WIN28 ;;
	b28) run $r B -m 1=$WIN28 ;;
	a_b31_7) run $r A -m 1=$B31_7 ;;
	b_b31_7) run $r B -m 1=$B31_7 ;;
	a_b31_4) run $r A -m 1=$B31_4 ;;
	b_b31_4) run $r B -m 1=$B31_4 ;;
	a_b31_1) run $r A -m 1=$B31_1 ;;
	a_du8) run $r A -m 1=$WIN28 --probe-doutu-units=8 ;;
	a_du12) run $r A -m 1=$WIN28 --probe-doutu-units=12 ;;
	b_du12) run $r B -m 1=$WIN28 --probe-doutu-units=12 ;;
	*) echo "runs.sh: no run $r"; exit 1 ;;
	esac
done
