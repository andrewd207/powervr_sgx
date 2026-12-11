#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Joseph Telaak
#
# The SGX544's first transfer with the forms still to test (powervr_sgx_blit -b,
# and the transfer words the client doesn't send through the driver's
# probe_xfer), on the clear of stores with its probe store (-s 0):
#
#   sgx544_xfer_candidates.sh all      every form at once
#   sgx544_xfer_candidates.sh each     none, then one at a time
#   sgx544_xfer_candidates.sh NAME...  these (blit -b names, or w11, w43)
#
# None of these values is settled (docs/porting/cores/sgx544-a31.md, "First
# transfers"). Each run prints the probe word ("the pixel task ran" or not)
# and the clear's result; a hang ends in the driver's 2 s timeout and reset.
# Needs root, powervr_sgx loaded with sgx544_bringup=2 allow_unisolated=1, and
# a module whose probe_xfer is writable. BLIT names the test (default: beside
# this script, else on PATH); extra blit flags go in BLIT_ARGS.
set -u
here=$(dirname "$0")
BLIT=${BLIT:-$here/powervr_sgx_blit}
[ -x "$BLIT" ] || BLIT=powervr_sgx_blit
P=${PROBE_XFER:-/sys/module/powervr_sgx/parameters/probe_xfer}
# Driver words: 11 (0xa64) 0x4000; 43 and 44 (+0xac, +0xb0) 0x200 and 0xc
W11="11,0x4000"
W43="43,0x200,44,0xc"
# "16,0" rewrites word 16 with the 0 the driver puts there: no change
OFF="16,0"
BLIT_NAMES="pctl rows28 obj doutu pri sec rows3 tile32"

xfer() {
	echo "$1" > "$P" || { echo "can't write $P" >&2; exit 1; }
}

run() {
	echo "=== $1 (probe_xfer=$(cat "$P"))"
	shift
	"$BLIT" -v -c -n 1 -s 0 ${BLIT_ARGS:-} "$@"
	echo "=== exit $?"
}

one() {
	case $1 in
	w11) xfer "$W11"; run w11; xfer "$OFF" ;;
	w43) xfer "$W43"; run w43; xfer "$OFF" ;;
	*) run "$1" -b "$1" ;;
	esac
}

[ $# -ge 1 ] || { sed -n '9,11p' "$0" | sed 's/^# *//' >&2; exit 2; }
case $1 in
all)
	xfer "$W11,$W43"
	run all -b all
	xfer "$OFF"
	;;
each)
	xfer "$OFF"
	run none
	for n in $BLIT_NAMES w11 w43; do
		one "$n"
	done
	;;
*)
	xfer "$OFF"
	for n in "$@"; do
		one "$n"
	done
	;;
esac
