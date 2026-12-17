#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# Build scangrab: cross-compiled for the armhf install with zig cc's musl
# target (static, so it runs on the tablet without our loader), plus a
# native build for the PC-side tests.
#
#	mesa/tests/scangrab/build-armhf.sh
#
# Needs zig in build/m544/bin (added to PATH here). Output, only ever
# under build/scangrab:
#	build/scangrab/scangrab          armhf, static
#	build/scangrab/scangrab-native   x86_64, for --selftest and the PC's DRM
#	build/scangrab/include/drm/      staged <drm/drm.h> includes for the
#					 ARM build (the armhf libdrm headers
#					 live in usr/include/libdrm/)
set -e
R=$(cd "$(dirname "$0")/../../.." && pwd)
B=${SGX_MESA_BUILD:-$R/build/m544}
OUT=$R/build/scangrab
export PATH=$B/bin:$PATH
I=$B/armhf/install
SRC=$R/mesa/tests/scangrab/scangrab.c

mkdir -p "$OUT/include/drm"
for h in drm.h drm_mode.h drm_fourcc.h; do
	ln -sf "$I/usr/include/libdrm/$h" "$OUT/include/drm/$h"
done

"$R/mesa/cross/zigcc" cc arm-linux-musleabihf -mcpu=cortex_a8 -O2 -Wall \
	-static -I"$OUT/include" \
	"$SRC" -o "$OUT/scangrab"

# the native build picks <drm/drm.h> up from /usr/include/drm
cc -O2 -Wall "$SRC" -o "$OUT/scangrab-native"

echo "build-armhf.sh: $OUT/scangrab (armhf) and $OUT/scangrab-native (x86_64)"