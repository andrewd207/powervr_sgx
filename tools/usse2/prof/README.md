# tools/usse2/prof: a static shader profiler for the SGX544

`usse2prof` takes GLSL ES 1.00 and gives back an estimate of the cycles each
source line of `main()` costs. It is a static tool: nothing runs on the GPU.
It compiles the shader with the stock compiler, decodes the words it emits,
and works out which words belong to which line by changing one line and
watching the words change.

Everything here runs on the PC. The compilers run under `qemu-arm`; the
decoding is done by the `usse2dis` disassembler under `dis-qwen/`, called as
an external program, so this crate holds no decoder of its own.

## Running it

```
cargo build --offline
target/debug/usse2prof [options] FILE.glsl
```

`FILE.glsl` holds one shader, with or without a `@frag NAME` / `@vert NAME`
header; without one the stage and name come from the options and the file
name. The tool finds the repository root by walking up for a `firmware/`
directory, so it works from anywhere inside the checkout.

```
usse2prof [--compiler 1.9|1.17|1.14] [--stage frag|vert] [--words]
          [--defs FILE] [--dis FILE] [--cost FILE] [--root DIR]
          [--lab DIR] [--compare A B] FILE.glsl
```

- `--stage frag|vert` -- the shader's stage; `frag` is the default.
- `--compiler 1.9` -- the compiler to use. `1.9` is the tablet's own, the
  default. `1.17` and `1.14` are TI's newer glibc builds; see the note below.
- `--words` -- print each line's words and their disassembly under the line.
- `--defs FILE` -- the instruction forms for the disassembler (default:
  `dis-qwen/usse2.def`).
- `--dis FILE` -- the `usse2dis` binary (default: its debug build).
- `--cost FILE` -- the cost model (default: `usse2.cost` beside this crate).
- `--root DIR` -- the repository's work directory.
- `--lab DIR` -- where this run's variant sources and outputs go (default:
  `firmware/work/usse2/lab/prof/run`). One compile at a time; the runs are
  left there so they can be read.
- `--compare A B` -- profile with two compilers and print the totals side by
  side.

## The report

The report is plain text: the source with a cycles column down its side, then
the per-program counts, then the shared words and a totals check.

```
p  frag  compiler 1.9  7 words (7 main, 0 secondary)

     -  @frag p
     -  precision highp float;
     -  varying vec4 a; uniform vec4 u;
     -  void main() {
     1    vec4 t = a * u;   ; neutralised; declaration
     1    float d = dot(t, a);   ; neutralised; declaration
     4    vec4 r = fract(t) + vec4(d);   ; neutralised; declaration
     1    gl_FragColor = r;   ; output
     -  }

main program: 7 words
  by class
    class 0x01  3
    class 0x03  1
    class 0x08  2
    class 0x1f  1
  by mnemonic
    pck  2
    fadd  1
    fdp4  1
    ffract  1
    fmul  1
    nop  1
secondary program: 0 words
  by class
  by mnemonic

nothing shared

check: attributed 7 + shared 0 = 7; total 7 [ok]
```

The cycles column is the cost model applied to the words the line owns. A
line whose variant did not compile shows `?`. A word no single line owns --
an ambiguous operation, or an intrinsic word with no output line to claim it
-- is listed under "shared words" and left out of the column, so it is not
counted twice. The check line at the foot states that the attributed cycles
plus the shared ones equal the total.

## The method: attribution by neutralisation and operation diff

The compiler is a black box: one input (the source), one output (the words).
The only way to say which word came from which line is to change one line and
watch the operations change. So the tool compiles the shader once, then for
each statement line compiles a variant with that line **neutralised**.

A line is neutralised by **substitution**, not deletion: its right-hand side
becomes a fresh uniform of the same type -- `vec4 t = a * u;` becomes
`vec4 t = _p0;`, with `uniform vec4 _p0;` declared at global scope. The
variable still exists, so the lines that read it still compile and still use
it, but the work that produced its value is gone. (An uninitialised local
would also compile, but it has no defined value and the compiler may reshape
whatever reads it; a uniform is a well-defined input the compiler must read.)

The operations are then compared by **decoded mnemonic**, not by exact word.
Neutralising a line makes the compiler renumber the registers of every word
that depends on it, so the exact words change even when the operations do not;
a diff of exact words would call the whole program shared. The mnemonic is
stable under that renumbering, so the multiset of mnemonics is what is
diffed: the operations that disappear when one line is neutralised are that
line's. The line that owns an operation is the one whose neutralisation
removes it while removing the fewest *other* operations -- the most specific
remover; when two lines tie, the operation is ambiguous and reported as
shared.

The output line is treated specially. A bare reference on it (`gl_FragColor
= r;`) means the line's only work is the pack; neutralising it would make `r`
dead and cascade the whole shader, so it is left alone and the pack is
attributed to it as leftover. A computation on it (`gl_FragColor = v * 2.0;`)
is the line's own work, so it is neutralised like any other line.

A word that no neutralisation removes -- the output pack, or a prologue word --
is intrinsic: a pack goes to the output line, anything else is shared. The
report's check line states that the attributed cycles plus the shared ones
equal the total, so no word is counted twice or lost.

The method attributes whole physical lines. A `main` whose whole body is on
one line (`void main() { ... }`) opens and closes on that line, so its
statement is not a separate line and is not attributed; that is a known
limit. Multi-line bodies are attributed line by line.

## The cost model

`usse2.cost` prices each word. A line is `MNEMONIC_OR_CLASS CYCLES # note`,
where the key is a mnemonic from `usse2.def` or a whole class written
`class 0xNN`. The first line naming a key wins, mnemonic before class; a word
no line names costs the default. **Every number in the shipped file is a
guess** -- the hardware's timing is not in this repository -- and they are
the flat "one word, one cycle" estimate. Edit the file to price a texture
read or a transcendental dearer; no rebuild is needed.

## The newer compilers

`--compiler 1.17` and `1.14` select TI's newer glibc builds, run against the
sysroots under `firmware/work/usse2-ti/`. They are tried with `qemu-arm`
directly rather than through `run.sh`, whose library path is the Android
one. These builds are outside the repository and their harness crashes after
the last shader, so the output file, not the exit code, is the answer; one
shader is compiled per process for that reason. Whether a given machine has
those sysroots and harnesses built is up to it -- `1.9` is the compiler the
tool is tested against.

## Tests

```
cargo test --offline
```

The unit tests cover each module, including the multiset diff the attribution
relies on. The integration test compiles a chained shader -- `t = a * u;`,
`d = dot(t, a);`, `r = fract(t) + vec4(d);`, `gl_FragColor = r;` -- through
the real pipeline and checks that each operation lands on its line: the
`fmul` on the first, the `fdp4` on the second, the `ffract` and `fadd` on the
third, and the output pack on the `gl_FragColor` line, with the totals check
balancing. It needs the sysroot, `qemu-arm` and the built disassembler; where
the toolchain is not there it says so and passes rather than failing.