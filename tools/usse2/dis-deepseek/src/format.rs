//! Output: operands, raw bits, and the listing and stats text.
//!
//! One decoded word prints as
//!
//! ```text
//! IDX     LOW      HIGH    mnemonic arg=val, ... raw[l1-3]=0x2
//! ```
//!
//! A probable value gets `~` and a guessed one `?` right after the value. A
//! word no form matches prints as `.word LOW HIGH ; class 0xNN`, and a run of
//! them is closed (after its last line) by `; N unknown words, resync at IDX
//! mnemonic`, before the next decoded line.

use crate::bits::{Range, Word};
use crate::decode::{class_of, ArgValue, Decoded, ListingLine, Stats};
use std::fmt::Write;

/// The columns one word's lines share: the index, then both halves of the word.
fn prefix(idx: &str, w: &Word) -> String {
    format!("{idx:<6} {:08x} {:08x}  ", w.low, w.high)
}

/// One value with its status mark.
pub fn arg_text(a: &ArgValue) -> String {
    format!("{}={}{}", a.name, a.value, a.status.mark())
}

/// The right side of a decoded line: mnemonic, arguments, raw bits.
pub fn body(d: &Decoded) -> String {
    let Decoded::Insn { mnemonic, args, raw, .. } = d else {
        return format!(".word ; class 0x{:02x}", match d {
            Decoded::Unknown { class } => *class,
            Decoded::Insn { .. } => 0,
        });
    };
    let mut s = mnemonic.clone();
    for (i, a) in args.iter().enumerate() {
        s.push_str(if i == 0 { " " } else { ", " });
        s.push_str(&arg_text(a));
    }
    for r in raw {
        // The run's own bit names, then its value.
        let range = Range::new(r.side, r.lo, r.hi).expect("raw runs are valid ranges");
        let _ = write!(s, " raw[{range}]=0x{:x}", r.value);
    }
    s
}

/// The closing line of an unknown run, if this line is its last.
fn run_note(run: &crate::decode::RunInfo, last_of_run: bool) -> String {
    if !last_of_run {
        return String::new();
    }
    match &run.resync {
        Some((idx, mnemonic)) => format!("\n; {} unknown words, resync at {idx} {mnemonic}", run.len),
        None => format!("\n; {} unknown words, no resync before the end", run.len),
    }
}

/// One output line, with any resync note after it. `last_of_run` says whether
/// this unknown word is the last of its run (computed by [`listing`]).
pub fn line_with(l: &ListingLine, last_of_run: bool) -> String {
    match l {
        ListingLine::Word { idx, word, decoded } => {
            format!("{}{}", prefix(idx, word), body(decoded))
        }
        ListingLine::Unknown { idx, word, run } => {
            let text = format!(".word {:08x} {:08x} ; class 0x{:02x}", word.low, word.high, class_of(word));
            format!("{}{}{}", prefix(idx, word), text, run_note(run, last_of_run))
        }
    }
}

/// The whole listing as text.
pub fn listing(lines: &[ListingLine]) -> String {
    let mut out = String::new();
    for (i, l) in lines.iter().enumerate() {
        // The last line of a run is the one followed by a decoded word (or the end).
        let last_of_run = match l {
            ListingLine::Unknown { run, .. } => {
                matches!(lines.get(i + 1), None | Some(ListingLine::Word { .. }))
                    && run.len > 0
            }
            ListingLine::Word { .. } => false,
        };
        out.push_str(&line_with(l, last_of_run));
        out.push('\n');
    }
    out
}

/// The `--stats` text.
pub fn stats(s: &Stats, words: usize) -> String {
    let mut out = String::new();
    let _ = writeln!(out, "words:           {words}");
    let _ = writeln!(out, "fully covered:   {}", s.fully_covered);
    let _ = writeln!(out, "with raw bits:   {}", s.with_raw);
    let _ = writeln!(out, "unknown (.word): {}", s.unknown);
    let _ = writeln!(out, "unknown runs:    {}", s.unknown_runs.len());
    let _ = writeln!(out, "longest run:     {}", s.longest_unknown_run());
    let _ = writeln!(out, "per class:");
    for (c, n) in s.classes.iter().enumerate() {
        if *n > 0 {
            let _ = writeln!(out, "  0x{c:02x}: {n}");
        }
    }
    out
}
