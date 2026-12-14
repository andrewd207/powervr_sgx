//! usse2dis: a table-driven disassembler for USSE2, the SGX544's shader ISA.
//!
//! Every instruction is one 64-bit word, written as two 32-bit hex halves,
//! LOW then HIGH. The forms live in a definitions file (`usse2.def`); this
//! binary reads it, decodes each word on its own, and prints what it knows.

mod bits;
mod decode;
mod defs;
mod format;

fn main() {
    println!("usse2dis");
}