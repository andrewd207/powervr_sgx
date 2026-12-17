#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
#
# The register-window round 3: windows of 28, 32, 40 and 96 with probes that stay inside
# them. S reaches r25 (28), F r29 (32), D r37 (40), E r93 (96), the last temporary below pa0
# in each; each expects 0xf on every pixel. The words are the driver's table
# (sgx_frame544.c): at 40 the stock's b23 and b13 b14 b16, at 96 (no capture) 72's b22 and
# b13-15, at 32 (where most programs past 28 now land) 40's, at 28 24's b24. Round 2 ran
# 0x9040e000 at 72 and hung 0x9001e000 there; its window of 40 was never run with a probe
# inside it.
#
#   runs3.sh [RUN...]    (default every run; names below)
#
# Environment as ../spill/run.sh; BLIT defaults to blitregwin and KO to
# /root/powervr_sgx-cmb3.ko.
here=$(cd "$(dirname "$0")" && pwd)
export PROBES=$here BLIT=${BLIT:-blitregwin} KO=${KO:-/root/powervr_sgx-cmb3.ko} DUMP=1
F40=0x5001e000		# the field alone at 40, our old low bits b13-16
T40=0x50816000		# the driver's 40: b23, b13 b14 b16
T40_SEC=0x50836000	# the same with b17 and a real secondary (the stock's word)
T96=0xc040e000		# the driver's 96: b22, b13-15 (72's)
T96_SEC=0xc042e000	# the same with b17 and a real secondary
T72=0x9040e000		# the word that ran at 72, for E's control (r85 and r93 past it)
T32=0x40816000		# the driver's 32: 40's bits (provisional)
T32_W24=0x4101e000	# 32 with 24's bits instead (b24, b13-16)
T28=0x3901e000		# the driver's 28 with one DOUTI: 24's b24 (provisional)
SEC="--probe-page-sa=8"	# a real (sized) secondary program behind b17; sa8 unused by the probes
LOAD="--probe-target=128 -n 1"	# 16384 pixels
run() { name=$1 probe=$2; shift 2; echo "### $name"; sh "$here/../spill/run.sh" "$probe" $LOAD "$@"; }
for r in ${*:-t40 t40_sec t40_du t96 t96_sec t96_du t32 t32_w24 t28 f40 e72}; do
	case $r in
	t40) run $r D -m 1=$T40 ;;
	t40_sec) run $r D -m 1=$T40_SEC $SEC ;;
	t40_du) run $r D -m 1=$T40 --probe-doutu-units=10 ;;
	t96) run $r E -m 1=$T96 ;;
	t96_sec) run $r E -m 1=$T96_SEC $SEC ;;
	t96_du) run $r E -m 1=$T96 --probe-doutu-units=24 ;;
	t32) run $r F -m 1=$T32 ;;
	t32_w24) run $r F -m 1=$T32_W24 ;;
	t28) run $r S -m 1=$T28 ;;
	f40) run $r D -m 1=$F40 ;;		# round 2's f40 (hung) with a probe inside the window
	e72) run $r E -m 1=$T72 ;;		# a control: E past a window of 72, expect not 0xf
	*) echo "runs3.sh: no run $r"; exit 1 ;;
	esac
done
