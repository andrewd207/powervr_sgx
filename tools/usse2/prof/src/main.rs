//! The usse2prof binary: a thin shell over the library's `run_main`.

use std::process::ExitCode;

fn main() -> ExitCode {
    usse2prof::run_main()
}