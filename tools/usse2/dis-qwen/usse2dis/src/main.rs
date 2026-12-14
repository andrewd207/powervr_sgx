//! usse2dis: a table-driven disassembler for USSE2, the SGX544's shader ISA.
//!
//! Every instruction is one 64-bit word, written as two 32-bit hex halves,
//! LOW then HIGH. The forms live in a definitions file (`usse2.def`); this
//! binary reads it, decodes each word on its own, and prints what it knows.
//!
//! ```text
//! usse2dis [--stats] [--defs FILE] [FILE...]
//! ```
//!
//! The input is lines of `IDX LOW HIGH` in hex; anything else on a line is
//! skipped, so a usse2c output file works as it stands. With no FILE the words
//! come from standard input. `--stats` adds a summary of classes, coverage and
//! the runs of words nothing matched.

mod bits;
mod decode;
mod defs;
mod format;

use std::env;
use std::fs;
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use bits::Word;
use decode::{disassemble, stats, Entry};
use defs::Table;

/// What the command line asked for.
struct Args {
    /// The definitions file, when one was named.
    defs: Option<PathBuf>,
    /// Whether to print the summary after the disassembly.
    want_stats: bool,
    /// The input files; empty means standard input.
    files: Vec<PathBuf>,
}

/// Parse the command line.
fn parse_args(argv: &[String]) -> Result<Args, String> {
    let mut args = Args {
        defs: None,
        want_stats: false,
        files: Vec::new(),
    };
    let mut i = 1;
    while i < argv.len() {
        match argv[i].as_str() {
            "--stats" => args.want_stats = true,
            "--defs" => {
                i += 1;
                let path = argv
                    .get(i)
                    .ok_or_else(|| "--defs needs a file".to_string())?;
                args.defs = Some(PathBuf::from(path));
            }
            "--help" | "-h" => {
                print_usage();
                return Err(String::new());
            }
            other if other.starts_with('-') => {
                return Err(format!("unknown option '{other}'"));
            }
            other => args.files.push(PathBuf::from(other)),
        }
        i += 1;
    }
    Ok(args)
}

/// Print how to run the tool.
fn print_usage() {
    println!("usage: usse2dis [--stats] [--defs FILE] [FILE...]");
    println!();
    println!("  --stats       print a summary of classes, coverage and unknown runs");
    println!("  --defs FILE   read the instruction forms from FILE");
    println!();
    println!("The input is lines of 'IDX LOW HIGH' in hex; other lines are skipped.");
    println!("With no FILE the words come from standard input.");
}

/// Find the definitions file: the one named, else `usse2.def` beside the
/// binary, else one in the working directory.
fn find_defs(named: Option<&Path>) -> Result<PathBuf, String> {
    if let Some(path) = named {
        return Ok(path.to_path_buf());
    }
    // The binary lives in target/<profile>/, so the file beside it is the one
    // a developer would have put there; the working directory comes first.
    let mut candidates: Vec<PathBuf> = vec![PathBuf::from("usse2.def")];
    if let Ok(exe) = env::current_exe() {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("usse2.def"));
        }
    }
    for path in &candidates {
        if path.is_file() {
            return Ok(path.clone());
        }
    }
    Err(format!(
        "no usse2.def found (looked in {}); name one with --defs",
        candidates
            .iter()
            .map(|p| p.display().to_string())
            .collect::<Vec<_>>()
            .join(", ")
    ))
}

/// Read one input file into words.
///
/// A line is a word when it holds exactly three fields and the last two are
/// hex; usse2c's `name`, `stage`, `main`, `sec` and `param` lines are not, so
/// they are skipped and a bare list of words works as an input too.
fn read_entries(text: &str) -> Vec<Entry> {
    let mut entries = Vec::new();
    for line in text.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let mut fields = trimmed.split_whitespace();
        let (Some(idx), Some(low), Some(high)) = (
            fields.next(),
            fields.next(),
            fields.next(),
        ) else {
            continue;
        };
        // A word line holds exactly three fields; usse2c's param lines hold
        // more, and those are not words.
        if fields.next().is_some() {
            continue;
        }
        // A word is two 32-bit halves; anything else on the line is not one.
        if let Ok(word) = Word::parse(low, high) {
            entries.push(Entry {
                idx: idx.to_string(),
                word,
            });
        }
    }
    entries
}

/// Read every input file, or standard input when none was named.
fn read_input(files: &[PathBuf]) -> Result<String, String> {
    if files.is_empty() {
        let mut text = String::new();
        io::stdin()
            .read_to_string(&mut text)
            .map_err(|e| format!("cannot read standard input: {e}"))?;
        return Ok(text);
    }
    let mut text = String::new();
    for path in files {
        let body = fs::read_to_string(path)
            .map_err(|e| format!("cannot read {}: {e}", path.display()))?;
        text.push_str(&body);
    }
    Ok(text)
}

/// Run the tool; the exit code says whether it could.
fn run(args: Args) -> Result<(), String> {
    let defs_path = find_defs(args.defs.as_deref())?;
    let table = Table::load(&defs_path)?;
    let text = read_input(&args.files)?;
    let entries = read_entries(&text);
    let lines = disassemble(&table, &entries);

    let out = io::stdout();
    for line in &lines {
        writeln!(out.lock(), "{}", format::render(line))
            .map_err(|e| format!("cannot write: {e}"))?;
    }
    if args.want_stats {
        write!(out.lock(), "{}", format::stats_text(&stats(&lines)))
            .map_err(|e| format!("cannot write: {e}"))?;
    }
    Ok(())
}

fn main() -> ExitCode {
    let argv: Vec<String> = env::args().collect();
    let args = match parse_args(&argv) {
        Ok(args) => args,
        // --help prints its own text and is not an error.
        Err(message) if message.is_empty() => return ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("usse2dis: {message}");
            return ExitCode::FAILURE;
        }
    };
    match run(args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("usse2dis: {message}");
            ExitCode::FAILURE
        }
    }
}