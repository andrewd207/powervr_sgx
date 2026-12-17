#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
#
# The register-window round 2: the window field is b27-31 of the pixel control word, in fours
# of temporaries + pa (the spec side's stock capture: 6, 10, 14, 18 at 24, 40, 56, 72), DOUTU
# word 0 b24-31 the temporaries in fours. The copy round's task has pa0-pa1 only (the PDS's
# sample in pa0), so a window of W holds W - 2 temporaries: 38, 54 and 70 at 40, 56 and 72,
# DOUTU units ceil(temps / 4) = 10, 14, 18. Probes B (r36, r44, r47; 0xf), C (r60, r63, r69;
# 0xf), S (below pa0 at 28; 0xf).
#
#   runs2.sh [RUN...]    (default every run; names below)
#
# Environment as ../spill/run.sh; BLIT defaults to blitregwin and KO to
# /root/powervr_sgx-cmb3.ko.
here=$(cd "$(dirname "$0")" && pwd)
export PROBES=$here BLIT=${BLIT:-blitregwin} KO=${KO:-/root/powervr_sgx-cmb3.ko} DUMP=1
# the field alone, our low bits (b13-16, as 0x3801e000)
WIN28=0x3801e000
F40=0x5001e000
F56=0x7001e000
F72=0x9001e000
# the stock's low bits: b17 (a secondary), b23 at 40 and b22 at 56 and 72, b13-16 as captured
ST40=0x50836000		# b13, b14, b16, b17, b23
ST56=0x7042e000		# b13-15, b17, b22
ST72=0x9042e000		# b13-15, b17, b22
ST72_NOSEC=0x9040e000	# the same without b17 (no secondary program)
SEC="--probe-page-sa=8"	# a real (sized) secondary program behind b17; sa8 unused by the probes
LOAD="--probe-target=128 -n 1"	# 16384 pixels
run() { name=$1 probe=$2; shift 2; echo "### $name"; sh "$here/../spill/run.sh" "$probe" $LOAD "$@"; }
for r in ${*:-s28 f40 f56 f72 st40 st56 st72 du40 du56 du72 du72_nosec f72_du}; do
	case $r in
	s28) run $r S -m 1=$WIN28 ;;
	f40) run $r B -m 1=$F40 ;;
	f56) run $r B -m 1=$F56 ;;
	f72) run $r C -m 1=$F72 ;;
	st40) run $r B -m 1=$ST40 $SEC ;;
	st56) run $r B -m 1=$ST56 $SEC ;;
	st72) run $r C -m 1=$ST72 $SEC ;;
	du40) run $r B -m 1=$ST40 $SEC --probe-doutu-units=10 ;;
	du56) run $r B -m 1=$ST56 $SEC --probe-doutu-units=14 ;;
	du72) run $r C -m 1=$ST72 $SEC --probe-doutu-units=18 ;;
	du72_nosec) run $r C -m 1=$ST72_NOSEC --probe-doutu-units=18 ;;
	f72_du) run $r C -m 1=$F72 --probe-doutu-units=18 ;;
	*) echo "runs2.sh: no run $r"; exit 1 ;;
	esac
done
