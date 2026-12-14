//! `usse2dis`: a table-driven disassembler for USSE2 (SGX544) shader words.
//!
//! The tables live in `usse2.def`; the modules are `bits` (bit ranges and
//! extraction), `defs` (parsing the definition file), `decode` (matching and
//! decoding) and `format` (output).
//!
//! Usage: `usse2dis [--stats] [--def FILE] [list...]`
//!
//! Each list entry is a file of `IDX LOW HIGH` lines (hex; `#` starts a
//! comment, and `|` too) or a directory of such files, read in name order.
//! A file with a `main N` header line is the compiler's lab output, and only
//! its `main` program's words are read. With no list, the lines come from
//! standard input. `--stats` prints per-class and coverage counts instead of
//! the listing. The definition file, if not named, is `usse2.def` beside the
//! binary or in the current directory.

mod bits;
mod decode;
mod defs;
mod format;

use bits::Word;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

const USAGE: &str = "usage: usse2dis [--stats] [--def FILE] [list...]
  list     a file of 'IDX LOW HIGH' lines, or a directory of them (default: stdin)
  --def    the instruction definitions (default: usse2.def)
  --stats  per-class and coverage counts instead of the listing";

/// What the command line asked for.
struct Options {
    stats: bool,
    def_file: Option<PathBuf>,
    inputs: Vec<PathBuf>,
}

fn parse_args(args: Vec<String>) -> Result<Options, String> {
    let mut opts = Options { stats: false, def_file: None, inputs: Vec::new() };
    let mut rest = args.into_iter();
    while let Some(a) = rest.next() {
        match a.as_str() {
            "--stats" => opts.stats = true,
            "--def" => {
                let f = rest.next().ok_or("--def needs a file")?;
                opts.def_file = Some(PathBuf::from(f));
            }
            "-h" | "--help" => return Err(USAGE.to_string()),
            other if other.starts_with('-') => return Err(format!("unknown option {other}\n{USAGE}")),
            _ if opts.def_file.is_none() && a.ends_with(".def") => {
                opts.def_file = Some(PathBuf::from(a));
            }
            _ => opts.inputs.push(PathBuf::from(a)),
        }
    }
    Ok(opts)
}

/// Read the definitions file: the one named, or `usse2.def` beside the binary
/// (or its build root) then in the current directory.
fn read_def(opts: &Options) -> Result<String, String> {
    let mut candidates: Vec<PathBuf> = Vec::new();
    if let Some(f) = &opts.def_file {
        candidates.push(f.clone());
    } else {
        if let Ok(exe) = std::env::current_exe() {
            if let Some(dir) = exe.parent() {
                candidates.push(dir.join("usse2.def"));
                if let Some(root) = dir.parent().and_then(Path::parent) {
                    candidates.push(root.join("usse2.def"));
                }
            }
        }
        candidates.push(PathBuf::from("usse2.def"));
    }
    let mut tried = Vec::new();
    for c in candidates {
        match std::fs::read_to_string(&c) {
            Ok(text) => return Ok(text),
            Err(_) => tried.push(c.display().to_string()),
        }
    }
    Err(format!("cannot find the definitions file (tried {})", tried.join(", ")))
}

/// The words of one line, in order (runs of non-space text, sliced from it).
fn split_words(line: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let b = line.as_bytes();
    let mut i = 0;
    while i < b.len() {
        while i < b.len() && (b[i] == b' ' || b[i] == b'\t' || b[i] == b'\r') {
            i += 1;
        }
        let start = i;
        while i < b.len() && b[i] != b' ' && b[i] != b'\t' && b[i] != b'\r' {
            i += 1;
        }
        if start < i {
            out.push(&line[start..i]);
        }
    }
    out
}

/// The lines of `text` with 1-based numbers, split by hand.
fn number_lines(text: &str) -> Vec<(usize, &str)> {
    let mut out = Vec::new();
    let mut start = 0;
    let b = text.as_bytes();
    let mut i = 0;
    while i <= b.len() {
        if i == b.len() || b[i] == b'\n' {
            out.push((out.len() + 1, &text[start..i]));
            start = i + 1;
        }
        i += 1;
    }
    out
}

/// Parse one line of a list: `IDX LOW HIGH`, with anything after `#` or `|`
/// dropped. `None` for blank and comment lines.
fn parse_list_line(line: &str) -> Result<Option<(String, Word)>, String> {
    let mut end = line.len();
    let b = line.as_bytes();
    for i in 0..b.len() {
        if b[i] == b'#' || b[i] == b'|' {
            end = i;
            break;
        }
    }
    let body = line[..end].trim();
    if body.is_empty() {
        return Ok(None);
    }
    let toks = split_words(body);
    if toks.len() != 3 {
        return Err(format!("expected IDX LOW HIGH, got '{body}'"));
    }
    let low = u32::from_str_radix(toks[1], 16).map_err(|e| format!("bad low word '{}': {e}", toks[1]))?;
    let high = u32::from_str_radix(toks[2], 16).map_err(|e| format!("bad high word '{}': {e}", toks[2]))?;
    Ok(Some((toks[0].to_string(), Word::new(low, high))))
}

/// One line of a listing, classified by the section it starts.
enum Line {
    /// A section header: the key (`main`, `sec`, `name`, `stage`) and the text after it.
    Section(&'static str, String),
    /// An ordinary line.
    Other,
}

/// The section names, by index.
const SECTIONS: [&str; 4] = ["main", "sec", "name", "stage"];

/// Classify one line: `main N`, `sec 0`, ... are section headers. The key is
/// compared byte by byte.
fn classify(line: &str) -> Line {
    let toks = split_words(line);
    if toks.is_empty() {
        return Line::Other;
    }
    let mut key: Option<&'static str> = None;
    for s in SECTIONS {
        if same_text(toks[0], s) {
            key = Some(s);
        }
    }
    match key {
        None => Line::Other,
        Some(k) => {
            let mut rest = String::new();
            for (i, t) in toks.iter().enumerate() {
                if i > 0 {
                    rest.push(' ');
                    rest.push_str(t);
                }
            }
            Line::Section(k, rest.trim().to_string())
        }
    }
}

/// Whether two strings hold the same text (compared byte by byte).
fn same_text(a: &str, b: &str) -> bool {
    let (x, y) = (a.as_bytes(), b.as_bytes());
    if x.len() != y.len() {
        return false;
    }
    for i in 0..x.len() {
        if x[i] != y[i] {
            return false;
        }
    }
    true
}

/// Whether a file is a compiler listing: one of its lines is a `main` or
/// `sec` section header. A manifest (only `name`/`stage` headers) is not.
fn is_listing(lines: &[(usize, &str)]) -> bool {
    let mut found = false;
    for k in 0..lines.len() {
        let line = lines[k].1;
        let mut section = false;
        if let Line::Section(key, _) = classify(line) {
            section = same_text(key, "main") || same_text(key, "sec");
        }
        if section {
            found = true;
        }
    }
    found
}

/// The words of a compiler listing: only the `main` program's, between its
/// `main N` header and the next section line. Every other line is a table
/// and is skipped.
fn listing_words(lines: &[(usize, &str)]) -> Vec<(String, Word)> {
    let mut words = Vec::new();
    let mut in_main = false;
    for k in 0..lines.len() {
        let line = lines[k].1;
        match classify(line) {
            Line::Section(key, rest) => {
                if same_text(key, "main") {
                    in_main = !same_text(&rest, "0");
                } else {
                    in_main = false;
                }
            }
            Line::Other => {
                if in_main {
                    if let Ok(Some(w)) = parse_list_line(line) {
                        words.push(w);
                    }
                }
            }
        }
    }
    words
}

/// The words of one file's text, numbered from 1. A listing gives its
/// `main` program; any other file gives its `IDX LOW HIGH` lines, and a bad
/// line is an error.
fn words_of_text(name: &str, text: &str) -> Result<Vec<(String, Word)>, String> {
    let lines = number_lines(text);
    if is_listing(&lines) {
        return Ok(listing_words(&lines));
    }
    let mut words = Vec::new();
    for k in 0..lines.len() {
        let (n, line) = &lines[k];
        match parse_list_line(line) {
            Ok(Some(w)) => words.push(w),
            Ok(None) => {}
            Err(e) => return Err(format!("{name}:{n}: {e}")),
        }
    }
    Ok(words)
}

/// Read the words of one file.
fn read_file(path: &Path) -> Result<Vec<(String, Word)>, String> {
    let name = path.display().to_string();
    let text = std::fs::read_to_string(path).map_err(|e| format!("{name}: {e}"))?;
    let r = words_of_text(&name, &text);
    r
}

/// Read one command-line entry: a list file, a directory of `.txt` files in
/// name order, or a quoted `DIR/*.txt` that the shell did not expand.
fn read_entry(path: &Path) -> Result<Vec<(String, Vec<(String, Word)>)>, String> {
    let shown = path.display().to_string();
    let is_glob = shown.ends_with("*.txt");
    if !is_glob && path.is_file() {
        let mut out = Vec::new();
        out.push((shown, read_file(path)?));
        return Ok(out);
    }
    // A directory, or `*.txt` itself (a glob the shell left alone).
    let base = if path.is_dir() {
        path.to_path_buf()
    } else {
        let mut p = path.to_path_buf();
        p.pop();
        if p.as_os_str().is_empty() {
            PathBuf::from(".")
        } else {
            p
        }
    };
    // The `.txt` files of the directory, by name (no other file is read).
    let dir_out = std::fs::read_dir(&base).map_err(|e| format!("{}: {e}", base.display()))?;
    let mut paths: Vec<PathBuf> = Vec::new();
    for e in dir_out {
        if let Ok(entry) = e {
            paths.push(entry.path());
        }
    }
    let mut files: Vec<PathBuf> = Vec::new();
    for k in 0..paths.len() {
        let p = &paths[k];
        if !p.is_file() {
            continue;
        }
        let ext = match p.extension() {
            Some(x) => x.to_string_lossy().to_string(),
            None => String::new(),
        };
        if same_text(&ext, "txt") {
            files.push(p.clone());
        }
    }
    files.sort();
    let mut out = Vec::new();
    for f in &files {
        out.push((f.display().to_string(), read_file(f)?));
    }
    Ok(out)
}

fn run() -> Result<(), String> {
    let opts = parse_args(std::env::args().skip(1).collect())?;
    let def_text = read_def(&opts)?;
    let defs = defs::parse(&def_text).map_err(|e| format!("usse2.def: {e}"))?;
    let table = decode::Table::new(defs);
    let mut files: Vec<(String, Vec<(String, Word)>)> = Vec::new();
    if opts.inputs.is_empty() {
        let mut text = String::new();
        std::io::stdin().read_to_string(&mut text).map_err(|e| format!("stdin: {e}"))?;
        files.push(("<stdin>".to_string(), words_of_text("<stdin>", &text)?));
    } else {
        for p in &opts.inputs {
            files.extend(read_entry(p)?);
        }
    }
    // Decode each file on its own: an unknown run ends where its file ends.
    let mut total = decode::Stats::default();
    let mut total_words = 0;
    let mut out = String::new();
    for (name, words) in &files {
        let (lines, stats) = decode::decode_words(&table, words);
        total_words += words.len();
        total.add(&stats);
        if !opts.stats {
            if files.len() > 1 {
                out.push_str(&format!("# {name}\n"));
            }
            out.push_str(&format::listing(&lines.lines));
        }
    }
    if opts.stats {
        out.push_str(&format::stats(&total, total_words));
    }
    print!("{out}");
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("usse2dis: {e}");
            ExitCode::FAILURE
        }
    }
}
