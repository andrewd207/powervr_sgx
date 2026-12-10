#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright © 2026 Joseph Telaak
#
# Build usse2c for ARM with the Android NDK's clang, linked against the
# sysroot's own (Android 4.x) libc and libdl, so the old dynamic linker can
# load it: SysV hash only, no packed relocations, no stack protector.
#
#   NDK=/path/to/ndk build.sh SYSROOT [OUT]
set -eu
[ $# -ge 1 ] || { echo "usage: NDK=... $0 SYSROOT [OUT]" >&2; exit 2; }
root=$1
out=${2:-$root/usse2c}
here=$(dirname "$0")
tc=$NDK/toolchains/llvm/prebuilt/linux-x86_64
crt=$tc/sysroot/usr/lib/arm-linux-androideabi/21
"$tc/bin/armv7a-linux-androideabi21-clang" -O1 -Wall -fno-stack-protector \
	-Wl,--hash-style=sysv -Wl,--pack-dyn-relocs=none -nostdlib \
	"$crt/crtbegin_dynamic.o" "$here/usse2c.c" "$crt/crtend_android.o" \
	-L"$root/system/lib" -lc -ldl -o "$out"
echo "built $out"
