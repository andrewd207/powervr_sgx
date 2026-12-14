//! `usse2dis`: a small table-driven disassembler for USSE2 (SGX544) shader words.
//!
//! The tables live in `usse2.def`; the modules are `bits` (bit ranges and
//! extraction), `defs` (parsing the definition file), `decode` (matching and
//! decoding) and `format` (output).

#[allow(dead_code)] // built up in steps; every item is used by the end
mod bits;
#[allow(dead_code)] // built up in steps; every item is used by the end
mod defs;
#[allow(dead_code)] // built up in steps; every item is used by the end
mod decode;

fn main() {
    println!("usse2dis: under construction");
}
