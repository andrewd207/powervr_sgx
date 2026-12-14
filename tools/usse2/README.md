# tools/usse2: the stock SGX544 compiler as a USSE2 oracle

Spec-side tooling (docs/CLEANROOM.md). It runs the SGX544 rev 115 DDK's own
shader compiler (Android user space, DDK 1.9) on a PC under `qemu-arm`, feeds it
GLSL ES 1.00 shaders, and records the USSE2 words it emits. What the words
show is written up in
[docs/porting/cores/usse2-isa.md](../../docs/porting/cores/usse2-isa.md).

Nothing here contains vendor code or output. The vendor libraries, the Android
runtime they need and every compiled word stay in a directory outside the
repository.

| file | what |
|---|---|
| `usse2c.c` | the harness: loads `libglslcompiler.so` with Android's dynamic linker, compiles each shader of a corpus file, writes the main and secondary programs' words (`NAME.txt`) and the USP binary (`NAME.usp`) |
| `setup.sh` | builds the sysroot: `/system/bin/linker` and the bionic libraries from an Android 4.x ROM zip, plus `libglslcompiler.so`, `libusc.so`, `libsrv_um.so` |
| `build.sh` | builds `usse2c` with the Android NDK's clang against the sysroot's libc |
| `run.sh` | runs `usse2c` under `qemu-arm` on one corpus file |
| `gen.py` | the u1 corpus (one feature per shader) and the bases for UniFlex rewrites |
| `corpus.sh` | builds the whole corpus: c1-c3 (`tools/isa/corpus`), u1, k_mem, rb and r_* |
| `classes.py` | surveys a corpus by hardware class, decoding each word with the SGX545 disassembler |

## Running it

Needs `qemu-arm` (qemu-user), `unzip`, an Android NDK (tested with r27c,
27.2.12479018), an Android 4.1-era ROM zip for an ARMv7 tablet (tested with an
AOKP 4.1.2 build for the A31 "spark" boards, SDK 16), and the SGX544 user
space libraries from the device (`libglslcompiler.so`, `libusc.so`,
`libsrv_um.so`; tested with the A31's DDK 1.9@2291151 build).

```
S=/somewhere/outside/the/repo
sh tools/usse2/setup.sh rom.zip /path/to/sgx-libs $S/sysroot
NDK=$HOME/Android/Sdk/ndk/27.2.12479018 sh tools/usse2/build.sh $S/sysroot
sh tools/usse2/corpus.sh $S/sysroot $S/corpus          # about a minute
sh ukernel/sgx-asm.sh $S/sgxasm                        # the SGX545 tools, for classes.py
SGX_DISASM=$S/sgxasm/sgx-disasm python3 -I tools/usse2/classes.py $S/corpus
```

One file: `sh tools/usse2/run.sh $S/sysroot shaders.glsl $S/out`. The corpus
format is `tools/isa/corpus`'s: an `@frag NAME` or `@vert NAME` line, then the
source.

`NAME.txt` has `main N` and `sec N` sections, one `index lo hi` line per
instruction (lo is the word stored first), the libusc parameter block as the
GLSL compiler passed it (`param` lines) and the start of libusc's result block
(`hdr` lines).

## Experiments

usse2c's options reach inputs GLSL ES 1.00 can't express. Pass them through
`run.sh` in `X`: `X="-u 0:48" sh tools/usse2/run.sh ...`.

- `-l` lists the UniFlex opcodes `PVRUniFlexGetInputInstDesc` describes
  (number, destinations, sources, name). Run usse2c directly for it:
  `qemu-arm -L $S/sysroot $S/sysroot/usse2c -l`.
- `-u FROM:TO` rewrites every UniFlex instruction with opcode FROM to TO before
  libusc compiles it. corpus.sh turns the rewrite bases' ADD (0) into AND (48),
  SHL (49), ASR (50), NOT (51), OR (52), SHR (53) and XOR (54).
- `-s K:S:TYPE:NUM[:W2]` sets source S of the K-th UniFlex instruction.
- `-D K:NUM` sets the K-th UniFlex instruction's destination register number, word 1
  of the instruction. Applied in the same place and at the same time as `-s`, before
  both compiles; `-x` runs later and only touches the parameter block, so it cannot
  reach a destination. The destination's type is left alone. Setting it to the value
  the compiler already chose gives byte-identical output. Note what
  [usse2-isa.md](../../docs/porting/cores/usse2-isa.md) found with it: libusc
  re-allocates its own temporaries and ignores this number, so it does not reach the
  finished word.
- `-d` adds the UniFlex program to `NAME.txt` (`uf` lines: index, then the
  instruction's words in hex).
- `-x OFF:MASK` XORs the libusc parameter word at byte OFF for the HW compile
  only. corpus.sh's k_mem set uses `-x 0x24:0x1f4` to leave two constant SAs,
  so constants load from memory.

## How it works

- **Loading.** The vendor libraries are bionic ARM code, so usse2c is linked
  against the sysroot's own `libc.so` (crtbegin/crtend from the NDK, SysV hash,
  no packed relocations) and runs under `/system/bin/linker` through
  `qemu-arm -L`. That bionic records a mutex owner's thread id in 16 bits but
  compares it with the full id, so on a host whose pids pass 65535 the linker's
  recursive lock deadlocks on the second `dlopen`/`dlsym`. usse2c truncates its
  cached thread id at start.
- **No services.** `libglslcompiler.so` and `libusc.so` compile without a
  connection to the kernel driver; `libsrv_um.so` is only needed to resolve
  `PVRSRVSetLocale`. Nothing opens `/dev/pvrsrvkm`.
- **The call sequence** is the stock GLES2 driver's (`glCompileShader`):
  `GLSLInitCompiler(block)` with a 0xac-byte block of default precisions and
  GLES2 limits, then `GLSLCompileToUniflex(ctx)` per shader with a 12-word
  context: 2, 0, a pointer to a pointer to libusc's 0x328-byte parameter block,
  a pointer, the init block, a `char **` source list, 1 (strings), the stage (0
  vertex, 1 fragment), 1, 0, 0, 0x7fffffff. The result's word 2 is the success
  flag and word 3 the info log; `GLSLFreeCompiledUniflexProgram(block, result)`
  frees it. The parameter block's per-stage values are the driver's: fragment
  constant SAs from 9 (0x77 of them), vertex from 10 (0x1f6). Word 0x48 is a
  device-info value / 4 the driver reads from the services; usse2c puts 64
  there (below 16, texture, loop and sin/cos shaders fail; from 16 to 1024 the
  c1 corpus's words don't change).
- **Finished words.** The GLSL compiler hands its UniFlex program to libusc's
  `PVRUniFlexCompileToUspBin(uctx, &flag, insts, consts, params, &usp)`. usse2c
  replaces that import (in the library's GOT, found from the ELF file's own
  dynamic symbols) with a wrapper that first passes the same arguments to
  `PVRUniFlexCompileToHw(uctx, insts, consts, params, &out)`. Its result holds
  the main program (count at word 1, words at word 3) and the secondary update
  program (word 4, word 6) with branches resolved; the USP container keeps them
  symbolic. `PVRCleanupUniflexHw(uctx, &out)` frees it.

The argument shapes come from a disassembly of the stock GLES2 driver's call
sites into the compiler (what it builds and passes) and of the libusc entry
points' first instructions (where they store their arguments), and the UniFlex
layout from dumps of the compiler's own UniFlex programs; that much static
reading (CLEANROOM.md `static`) was needed to call the API, and the compiler's
code generation was not read. Every ISA fact in docs/ comes from the words the
compiler emits.
