# usse2dis (dis-deepseek)

A table-driven USSE2 (SGX544) shader-word disassembler in Rust, std only.
The tables are in `usse2.def`; the modules are `bits.rs` (bit ranges and
extraction), `defs.rs` (parsing the definitions), `decode.rs` (matching and
decoding) and `format.rs` (output). Build with `cargo build`, test with
`cargo test` (unit tests plus `tests/known.txt`, whose words were built from
the page). Run as `cargo run -- [--stats] FILE-OR-DIR...`.

Unfinished: the input readers are being rewritten. `--stats` does not yet
finish on the compiler's lab output directory, because the fmaW manifest
file there is read as a plain list and stops with an error. The tool itself
(single words, lists, `--stats` per file) works and its tests pass.
