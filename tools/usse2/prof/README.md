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
the per-program counts, then the words nothing explained.

```
demo  frag  compiler 1.9  3 words (3 main, 0 secondary)

     -  @frag demo
     -  precision highp float;
     -  varying vec4 v;
     -  void main() {
     3      gl_FragColor = v * 2.0;   ; deleted; output
     -  }

main program: 3 words
  by class
    class 0x01  1
    class 0x08  1
    class 0x1f  1
  by mnemonic
    fmul  1
    pck  1
    nop  1
secondary program: 0 words
  by class
  by mnemonic

nothing left unattributed
```

The cycles column is the cost model applied to the words the line owns. A
line whose variant did not compile shows `?`. A word that more than one line
took out is **shared**: it is reported as shared and left out of the column,
so it is not counted twice -- a shader whose lines fold into each other can
leave much of its program shared, and that is the method's honest answer, not
a gap to fill.

## The method: attribution by line deletion

The compiler is a black box: one input (the source), one output (the words).
The only way to say which word came from which line is to change one line and
watch the words. So the tool compiles the shader once, then compiles it again
once per statement line with that line taken out. The words that disappear
were that line's; the words that stayed belong to the rest of the shader.

Deleting a line is too blunt on its own. `vec4 a = v * 2.0;` feeds the pack
at the end, so deleting it stops the lines that read `a` from compiling and
the variant says nothing. Each line is therefore tried two ways: deleted
first, and if the compile then fails, **neutralised** -- the declaration is
kept but its value is taken out, or an assignment's value becomes a constant
the following lines still accept. The report names which way worked.

The word lists are compared by content, not by index, because deleting a line
renumbers everything after it. A word that appears twice is counted twice.

A word that survives every deletion belongs to the shader as a whole -- the
prologue, the output pack, or a line the tool could not change -- and is
listed under "unattributed words" rather than dropped.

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

The unit tests cover each module. The integration test compiles one small
shader (`gl_FragColor = v * 2.0;`, which the 1.9 compiler turns into a
multiply, a scheduling nop and a colour pack) through the real pipeline and
checks the words, the attribution and the cost by hand. It needs the sysroot,
`qemu-arm` and the built disassembler; where the toolchain is not there it
says so and passes rather than failing.