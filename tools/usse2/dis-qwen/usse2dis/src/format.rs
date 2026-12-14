//! Rendering a disassembly as text.
//!
//! A decoded word prints as
//!
//! ```text
//! IDX  LOW HIGH  mnemonic arg=val, arg=val ... raw[l19-27]=0x..
//! ```
//!
//! with `~` after a probable value and `?` after a guessed one, and one
//! `raw[...]` item per run of bits no definition covers. A word nothing
//! matched prints as `.word LOW HIGH ; class 0xNN`, and a run of those is
//! closed by one summary line naming the instruction the stream resynced on.

use crate::decode::{Arg, ArgKind, Bank, Decoded, Entry, Line, Stats};

/// Render one decoded instruction.
///
/// The arguments keep the order the definitions file lists them; each carries
/// its status as a trailing `~` or `?`. The uncovered bits follow, one item
/// per run, so no bit of the word is left out.
pub fn instruction(entry: &Entry, decoded: &Decoded) -> String {
    let mut out = format!(
        "{}  {:08x} {:08x}  {}",
        entry.idx, entry.word.low, entry.word.high, decoded.mnemonic
    );
    // Arguments and raw runs share one comma-separated list.
    let mut first = true;
    for arg in &decoded.args {
        // A predicate the table calls "always" prints nothing at all.
        let Some(text) = argument(arg) else {
            continue;
        };
        out.push_str(&if first {
            first = false;
            format!(" {text}")
        } else {
            format!(", {text}")
        });
    }
    for run in &decoded.raw {
        out.push_str(&if first {
            first = false;
            format!(" raw[{}]=0x{:x}", run.range, run.value)
        } else {
            format!(", raw[{}]=0x{:x}", run.range, run.value)
        });
    }
    out
}

/// Render one argument, or `None` when it prints nothing.
///
/// The status mark goes after the value. A register whose bank the table has
/// no name for prints its bank number, `bank5:12`.
fn argument(arg: &Arg) -> Option<String> {
    let mark = arg.status.marker();
    let text = match &arg.kind {
        ArgKind::Plain(value) => format!("{}={value}{mark}", arg.name),
        ArgKind::Reg { bank, num } => match bank {
            Bank::Named(name) => format!("{name}{num}{mark}"),
            Bank::Unknown(value) => format!("bank{value}:{num}{mark}"),
        },
        ArgKind::Imm { value, .. } => format!("#{value}{mark}"),
        ArgKind::Addr { offset, target } => match target {
            Some(t) => format!("{offset} (-> {t}){mark}"),
            None => format!("{offset}{mark}"),
        },
        ArgKind::Pred { text: Some(name) } => format!("{name}{mark}"),
        // A branch's "always" predicate prints nothing.
        ArgKind::Pred { text: None } => return None,
    };
    Some(text)
}

/// Render one word no definition matched.
///
/// The class is h27-31, so a word of an unknown class still says which class
/// it belongs to.
pub fn unknown(entry: &Entry) -> String {
    format!(
        ".word {:08x} {:08x} ; class 0x{:02x}",
        entry.word.low,
        entry.word.high,
        entry.word.class()
    )
}

/// Render the summary that closes a run of unknown words.
pub fn resync(count: usize, idx: &str, mnemonic: &str) -> String {
    format!("; {count} unknown words, resync at IDX {idx} {mnemonic}")
}

/// Render the summary of a run of unknown words that reaches the end.
pub fn resync_end(count: usize) -> String {
    format!("; {count} unknown words, resync at end of input")
}

/// Render one line of a disassembly.
pub fn render(line: &Line) -> String {
    match line {
        Line::Instruction(entry, decoded) => instruction(entry, decoded),
        Line::Unknown(entry) => unknown(entry),
        Line::Resync {
            count,
            idx,
            mnemonic,
        } => resync(*count, idx, mnemonic),
        Line::ResyncEnd { count } => resync_end(*count),
    }
}

/// Render the `--stats` summary.
///
/// Counts per class first, then how the words split between fully covered,
/// carrying raw bits and unmatched, and finally the runs of unknown words.
pub fn stats_text(stats: &Stats) -> String {
    let mut out = String::new();
    out.push_str("; stats\n");
    out.push_str(&format!(";   fully covered {}\n", stats.full));
    out.push_str(&format!(";   with raw bits {}\n", stats.with_raw));
    out.push_str(&format!(";   .word {}\n", stats.unknown));
    out.push_str(&format!(
        ";   unknown runs {}, longest {}\n",
        stats.runs, stats.longest_run
    ));
    // Only the classes that appeared, in rising order.
    for (class, count) in stats.per_class.iter().enumerate().filter(|(_, c)| **c > 0) {
        out.push_str(&format!(";   class 0x{class:02x} {count}\n"));
    }
    out.push_str(&format!(";   total {}\n", stats.total()));
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bits::Word;
    use crate::defs::Status;

    fn entry(idx: &str, low: &str, high: &str) -> Entry {
        Entry {
            idx: idx.to_string(),
            word: Word::parse(low, high).unwrap(),
        }
    }

    #[test]
    fn renders_an_instruction_with_its_args() {
        let decoded = Decoded {
            mnemonic: "nop".to_string(),
            args: vec![
                crate::decode::Arg {
                    name: "end".to_string(),
                    kind: ArgKind::Plain(1),
                    status: Status::Confirmed,
                },
                crate::decode::Arg {
                    name: "nosched".to_string(),
                    kind: ArgKind::Plain(0),
                    status: Status::Probable,
                },
            ],
            raw: vec![],
        };
        let line = instruction(&entry("3", "00000000", "f8040140"), &decoded);
        assert_eq!(line, "3  00000000 f8040140  nop end=1, nosched=0~");
    }

    #[test]
    fn a_guessed_value_carries_a_question() {
        let decoded = Decoded {
            mnemonic: "limm".to_string(),
            args: vec![crate::decode::Arg {
                name: "dst".to_string(),
                kind: ArgKind::Plain(124),
                status: Status::Guessed,
            }],
            raw: vec![],
        };
        let line = instruction(&entry("0", "0f800c00", "fca00000"), &decoded);
        assert_eq!(line, "0  0f800c00 fca00000  limm dst=124?");
    }

    #[test]
    fn raw_runs_print_after_the_args() {
        let decoded = Decoded {
            mnemonic: "nop".to_string(),
            args: vec![],
            raw: vec![
                crate::decode::RawRun {
                    range: crate::bits::Range::parse("l0-31").unwrap(),
                    value: 0,
                },
                crate::decode::RawRun {
                    range: crate::bits::Range::parse("h23-26").unwrap(),
                    value: 0xe,
                },
            ],
        };
        let line = instruction(&entry("0", "00000000", "f8000140"), &decoded);
        assert_eq!(line, "0  00000000 f8000140  nop raw[l0-31]=0x0, raw[h23-26]=0xe");
    }

    #[test]
    fn renders_an_unknown_word_with_its_class() {
        let line = unknown(&entry("7", "a0000200", "50803001"));
        assert_eq!(line, ".word a0000200 50803001 ; class 0x0a");
    }

    #[test]
    fn renders_the_resync_summary() {
        assert_eq!(
            resync(2, "3", "br"),
            "; 2 unknown words, resync at IDX 3 br"
        );
        assert_eq!(
            resync_end(2),
            "; 2 unknown words, resync at end of input"
        );
    }

    #[test]
    fn renders_the_stats_summary() {
        let mut stats = Stats::default();
        stats.record(&Line::Unknown(entry("0", "a0000200", "50803001")));
        stats.record(&Line::Unknown(entry("1", "b000480a", "a8820886")));
        stats.record(&Line::Resync {
            count: 2,
            idx: "2".to_string(),
            mnemonic: "br".to_string(),
        });
        let text = stats_text(&stats);
        assert!(text.contains(";   .word 2"), "{text}");
        assert!(text.contains("unknown runs 1, longest 2"), "{text}");
        assert!(text.contains("class 0x0a"), "{text}");
        assert!(text.contains("class 0x15"), "{text}");
    }
}