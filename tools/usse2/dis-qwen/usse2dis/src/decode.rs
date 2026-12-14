//! Matching a word against the definitions and pulling its arguments out.
//!
//! Every word is decoded on its own: the definitions are tried in file order
//! and the first whose fixed bits all match wins. Its arguments are then read
//! out, and whatever bit no fixed pattern and no argument covers is kept as a
//! raw run, so no bit of the word is ever dropped.
//!
//! A word nothing matches is not an error. The caller keeps going and the run
//! of unknown words is reported once, when the next word that does decode
//! turns up; that is the resync.

use crate::bits::{runs_of, Range, Word};
use crate::defs::{Def, Field, Status, Table};

/// One word of the input: the index it was listed at, and the word itself.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Entry {
    /// The index token exactly as the input listed it.
    pub idx: String,
    /// The 64-bit word.
    pub word: Word,
}

/// A register's bank, as the definitions file's table reads it.
#[derive(Clone, PartialEq, Eq, Debug)]
pub enum Bank {
    /// The table names this bank.
    Named(String),
    /// The table has no name for this bank number, which prints as `bank<n>`.
    Unknown(u32),
}

impl Entry {
    /// The same entry carrying a different word, for the tests that decode
    /// one word at a fixed index.
    #[cfg(test)]
    fn with(&self, word: &Word) -> Entry {
        Entry {
            idx: self.idx.clone(),
            word: *word,
        }
    }
}

/// How an argument prints, with everything resolved.
///
/// The bank name and the predicate text come from the definitions file's
/// tables; a branch target's absolute index comes from the word's own index.
#[derive(Clone, PartialEq, Eq, Debug)]
pub enum ArgKind {
    /// `name=value`.
    Plain(u32),
    /// A register: its bank and its number.
    Reg {
        /// The bank, named by the table or not.
        bank: Bank,
        /// The register's number.
        num: u32,
    },
    /// An immediate, already sign-extended when the definitions file calls it
    /// signed, so the renderer prints its minus sign.
    Imm {
        /// Its value.
        value: i64,
    },
    /// A signed relative branch target.
    Addr {
        /// The offset, sign-extended from the field's width.
        offset: i64,
        /// The instruction the branch lands on, when the index is known.
        target: Option<u32>,
    },
    /// A predicate; `None` prints nothing, which is a branch's "always".
    Pred {
        /// The predicate's name, or `None` to print nothing.
        text: Option<String>,
    },
}

/// One argument read out of a matched word.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Arg {
    /// The argument's name, as the definitions file spells it.
    pub name: String,
    /// How it prints.
    pub kind: ArgKind,
    /// How well the page settles this field.
    pub status: Status,
}

/// One run of bits no definition covers.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct RawRun {
    /// The bits, contiguous inside one half.
    pub range: Range,
    /// Their value in the word, which may hold zeros.
    pub value: u32,
}

/// One instruction a definition matched.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Decoded {
    /// The mnemonic of the form that matched.
    pub mnemonic: String,
    /// The arguments, in the order the definitions file lists them.
    pub args: Vec<Arg>,
    /// The bits nothing covered, low half first.
    pub raw: Vec<RawRun>,
}

impl Decoded {
    /// Whether every bit of the word is accounted for.
    pub fn fully_covered(&self) -> bool {
        self.raw.is_empty()
    }
}

/// The decoder: the definitions table it matches words against.
pub struct Decoder<'a> {
    /// The forms, tried in this order.
    table: &'a Table,
}

impl<'a> Decoder<'a> {
    /// Build a decoder over a table.
    pub fn new(table: &'a Table) -> Decoder<'a> {
        Decoder { table }
    }

    /// Decode one word, or return `None` when no form matches.
    ///
    /// The first form whose fixed bits all match wins; later forms are not
    /// tried, so a narrow form must be listed before a broad one.
    pub fn decode(&self, entry: &Entry) -> Option<Decoded> {
        // Try the forms in file order; the first match is the answer.
        let def = self.table.defs.iter().find(|d| d.matches(&entry.word))?;
        Some(self.extract(def, entry))
    }

    /// Read one matched form's arguments and its uncovered bits out of a word.
    fn extract(&self, def: &Def, entry: &Entry) -> Decoded {
        let word = &entry.word;
        let idx = parse_idx(&entry.idx);
        let args = def
            .fields
            .iter()
            .map(|f| self.arg(f, word, idx))
            .collect();
        // Everything the form does not fix and does not name is raw.
        let uncovered = !def.covered64();
        let raw = runs_of(uncovered)
            .into_iter()
            .map(|range| RawRun {
                value: range.extract(word),
                range,
            })
            .collect();
        Decoded {
            mnemonic: def.mnemonic.clone(),
            args,
            raw,
        }
    }

    /// Resolve one argument against the word and the definitions' tables.
    fn arg(&self, field: &Field, word: &Word, idx: Option<u32>) -> Arg {
        let kind = match &field.kind {
            crate::defs::Kind::Plain { .. } => ArgKind::Plain(field.kind.value(word)),
            crate::defs::Kind::Reg { table, .. } => {
                // A bank the table has no name for keeps its number, and the
                // renderer prints it as bank<n>.
                let value = field.kind.bank(word).unwrap_or(0);
                let bank = match self.table.bank_name(table, value) {
                    Some(name) => Bank::Named(name),
                    None => Bank::Unknown(value),
                };
                ArgKind::Reg {
                    bank,
                    num: field.kind.value(word),
                }
            }
            crate::defs::Kind::Imm { signed, .. } => {
                let value = field.kind.value(word);
                // A signed immediate counts from the field's own top bit.
                let value = if *signed {
                    sign_extend(value, field.kind.width())
                } else {
                    i64::from(value)
                };
                ArgKind::Imm { value }
            }
            crate::defs::Kind::Addr { .. } => {
                // The offset is signed from the field's own width, and the
                // target counts from the branch's own index.
                let value = field.kind.value(word);
                let offset = sign_extend(value, field.kind.width());
                let target = idx.and_then(|i| u32::try_from(i64::from(i) + offset).ok());
                ArgKind::Addr { offset, target }
            }
            crate::defs::Kind::Pred { table, .. } => {
                let value = field.kind.value(word);
                // A '-' entry means the value prints nothing; a value the
                // table does not name prints its number.
                let text = match self.table.pred_name(table, value) {
                    Some(name) if name == "-" => None,
                    Some(name) => Some(name),
                    None => Some(format!("pred{value}")),
                };
                ArgKind::Pred { text }
            }
        };
        Arg {
            name: field.name.clone(),
            kind,
            status: field.status,
        }
    }
}

/// Read an input index as hex, which is what the input format lists it in.
fn parse_idx(idx: &str) -> Option<u32> {
    let body = idx
        .strip_prefix("0x")
        .or_else(|| idx.strip_prefix("0X"))
        .unwrap_or(idx);
    u32::from_str_radix(body, 16).ok()
}

/// Sign-extend a field value from its width, so a branch's top bit reads as
/// negative.
fn sign_extend(value: u32, width: u32) -> i64 {
    if width == 0 || width >= 64 {
        return i64::from(value);
    }
    let top = 1u32 << (width - 1);
    if value & top != 0 {
        // The field's top bit is set: subtract the field's whole range.
        i64::from(value) - (1i64 << width)
    } else {
        i64::from(value)
    }
}

/// One line of a disassembly, before it is rendered.
#[derive(Clone, PartialEq, Eq, Debug)]
pub enum Line {
    /// A word a definition matched.
    Instruction(Entry, Decoded),
    /// A word no definition matched.
    Unknown(Entry),
    /// The summary that closes a run of unknown words, before the instruction
    /// the stream resynced on.
    Resync {
        /// How many words the run held.
        count: usize,
        /// The index of the instruction the stream landed on.
        idx: String,
        /// Its mnemonic.
        mnemonic: String,
    },
    /// A run of unknown words that reaches the end of the input.
    ResyncEnd {
        /// How many words the run held.
        count: usize,
    },
}

/// Disassemble a whole program, grouping runs of unknown words.
///
/// Every word is decoded; an unknown one never stops the walk. A run of them
/// is printed word by word and then closed by one summary line naming the
/// instruction the stream resynced on.
pub fn disassemble(table: &Table, entries: &[Entry]) -> Vec<Line> {
    let decoder = Decoder::new(table);
    let mut lines = Vec::new();
    // Words seen since the last decoded one: the run being grouped.
    let mut pending: usize = 0;
    for entry in entries {
        match decoder.decode(entry) {
            Some(decoded) => {
                if pending > 0 {
                    lines.push(Line::Resync {
                        count: pending,
                        idx: entry.idx.clone(),
                        mnemonic: decoded.mnemonic.clone(),
                    });
                    pending = 0;
                }
                lines.push(Line::Instruction(entry.clone(), decoded));
            }
            None => {
                pending += 1;
                lines.push(Line::Unknown(entry.clone()));
            }
        }
    }
    // A run that never meets a known word still gets its summary.
    if pending > 0 {
        lines.push(Line::ResyncEnd { count: pending });
    }
    lines
}

/// Counts over a whole disassembly, for `--stats`.
#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub struct Stats {
    /// How many words fell in each class, indexed by h27-31.
    pub per_class: [usize; 32],
    /// Decoded words whose every bit is covered.
    pub full: usize,
    /// Decoded words that still carry raw bits.
    pub with_raw: usize,
    /// Words no definition matched.
    pub unknown: usize,
    /// Runs of consecutive unknown words.
    pub runs: usize,
    /// The longest such run.
    pub longest_run: usize,
}

impl Stats {
    /// Add one line to the counts.
    pub fn record(&mut self, line: &Line) {
        match line {
            Line::Instruction(entry, decoded) => {
                self.per_class[entry.word.class() as usize] += 1;
                if decoded.fully_covered() {
                    self.full += 1;
                } else {
                    self.with_raw += 1;
                }
            }
            Line::Unknown(entry) => {
                self.per_class[entry.word.class() as usize] += 1;
                self.unknown += 1;
            }
            Line::Resync { count, .. } | Line::ResyncEnd { count } => {
                self.runs += 1;
                if *count > self.longest_run {
                    self.longest_run = *count;
                }
            }
        }
    }

    /// How many words went through the decoder.
    pub fn total(&self) -> usize {
        self.per_class.iter().sum()
    }
}

/// Count a whole disassembly.
pub fn stats(lines: &[Line]) -> Stats {
    let mut stats = Stats::default();
    for line in lines {
        stats.record(line);
    }
    stats
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A small table: the end nop, a plain nop, and a branch.
    fn table() -> Table {
        Table::parse(
            "\
pred default 0 -
pred default 1 p0
pred default 2 p1
nop_end h27-31=0x1f h20-22=0 h6-8=5 h18=1 end:h18:c
nop h27-31=0x1f h20-22=0 h6-8=5 nosched:h11:c
br h27-31=0x1f h20-22=0 h6-8=1 target:l0-19:addr:c pred:h24-26:pred:c
",
        )
        .unwrap()
    }

    fn entry(idx: &str, low: &str, high: &str) -> Entry {
        Entry {
            idx: idx.to_string(),
            word: Word::parse(low, high).unwrap(),
        }
    }

    /// Decode one word at index 0, for the tests that do not care about the
    /// index.
    fn decode_word(decoder: &Decoder<'_>, word: &Word) -> Option<Decoded> {
        decoder.decode(&entry("0", "00000000", "00000000").with(word))
    }

    #[test]
    fn the_narrow_form_wins() {
        let table = table();
        let decoder = Decoder::new(&table);
        // h18 set matches nop_end, which is listed first.
        let word = Word::parse("00000000", "f8040140").unwrap();
        let decoded = decode_word(&decoder, &word).unwrap();
        assert_eq!(decoded.mnemonic, "nop_end");
        // Without h18 the broad nop takes it.
        let word = Word::parse("00000000", "f8000140").unwrap();
        assert_eq!(decode_word(&decoder, &word).unwrap().mnemonic, "nop");
    }

    #[test]
    fn an_unmatched_word_is_none() {
        let table = table();
        let decoder = Decoder::new(&table);
        // Class 0x0a, which the table knows nothing about.
        let word = Word::parse("a0000200", "50803001").unwrap();
        assert!(decode_word(&decoder, &word).is_none());
    }

    #[test]
    fn arguments_carry_their_status() {
        let table = table();
        let decoder = Decoder::new(&table);
        // (p0) br #-6: the target is l0-19, sign-extended from bit 19.
        let word = Word::parse("000ffffa", "f9000040").unwrap();
        let decoded = decode_word(&decoder, &word).unwrap();
        assert_eq!(decoded.mnemonic, "br");
        let target = decoded.args.iter().find(|a| a.name == "target").unwrap();
        // The 20-bit field sign-extends from bit 19, so the value reads -6.
        match &target.kind {
            ArgKind::Addr { offset, target: t } => {
                assert_eq!(*offset, -6);
                // At index 0 the branch lands before the program, so there
                // is no absolute target.
                assert_eq!(*t, None);
            }
            other => panic!("expected a branch target, got {other:?}"),
        }
        assert_eq!(target.status, Status::Confirmed);
        let pred = decoded.args.iter().find(|a| a.name == "pred").unwrap();
        match &pred.kind {
            ArgKind::Pred { text } => assert_eq!(text.as_deref(), Some("p0")),
            other => panic!("expected a predicate, got {other:?}"),
        }
    }

    #[test]
    fn uncovered_bits_come_back_as_runs() {
        let table = table();
        let decoder = Decoder::new(&table);
        // A plain nop: the class, the group and the op are fixed, h11 named.
        let word = Word::parse("00000000", "f8000140").unwrap();
        let decoded = decode_word(&decoder, &word).unwrap();
        assert_eq!(decoded.mnemonic, "nop");
        // The whole low word, and the high word's gaps around the fixed
        // group and op, are covered by nothing.
        assert!(!decoded.fully_covered());
        let names: Vec<String> = decoded.raw.iter().map(|r| r.range.to_string()).collect();
        assert_eq!(
            names,
            vec!["l0-31", "h0-5", "h9-10", "h12-19", "h23-26"],
            "{names:?}"
        );
        // h11 is named, so it splits the run above it.
        assert!(!names.contains(&"h11-11".to_string()), "{names:?}");
    }

    #[test]
    fn a_fully_covered_word_has_no_raw() {
        let table = Table::parse("tiny h27-31=0x1f h6-8=5 a:l0-31:g b:h0-31:g").unwrap();
        let decoder = Decoder::new(&table);
        let word = Word::parse("deadbeef", "f8000140").unwrap();
        let decoded = decode_word(&decoder, &word).unwrap();
        assert!(decoded.fully_covered());
        assert!(decoded.raw.is_empty());
    }

    #[test]
    fn raw_values_are_the_bits_they_hold() {
        let table = Table::parse("tiny h27-31=0x1f h6-8=5 a:l0-31:g").unwrap();
        let decoder = Decoder::new(&table);
        // l0-31 is covered by 'a', so only the high word's gaps are raw.
        let word = Word::parse("00000000", "f8000140").unwrap();
        let decoded = decode_word(&decoder, &word).unwrap();
        // h6-8 fixed, h0-5 and h9-31 raw; h8 is set, h6 and h7 are not.
        let low_run = decoded
            .raw
            .iter()
            .find(|r| r.range.hi == 5 && r.range.lo == 0)
            .unwrap();
        assert_eq!(low_run.value, 0);
    }

    #[test]
    fn a_run_of_unknown_words_is_grouped() {
        let table = table();
        let entries = vec![
            entry("0", "00000000", "f8000140"), // nop
            entry("1", "a0000200", "50803001"), // unknown
            entry("2", "b000480a", "a8820886"), // unknown
            entry("3", "00000006", "f9000040"), // br
        ];
        let lines = disassemble(&table, &entries);
        assert_eq!(lines.len(), 5);
        assert!(matches!(lines[0], Line::Instruction(_, _)));
        assert!(matches!(lines[1], Line::Unknown(_)));
        assert!(matches!(lines[2], Line::Unknown(_)));
        match &lines[3] {
            Line::Resync { count, idx, mnemonic } => {
                assert_eq!(*count, 2);
                assert_eq!(idx, "3");
                assert_eq!(mnemonic, "br");
            }
            other => panic!("expected a resync, got {other:?}"),
        }
        assert!(matches!(lines[4], Line::Instruction(_, _)));
    }

    #[test]
    fn a_trailing_run_still_gets_a_summary() {
        let table = table();
        let entries = vec![
            entry("0", "00000000", "f8000140"),
            entry("1", "a0000200", "50803001"),
            entry("2", "b000480a", "a8820886"),
        ];
        let lines = disassemble(&table, &entries);
        match lines.last().unwrap() {
            Line::ResyncEnd { count } => assert_eq!(*count, 2),
            other => panic!("expected a trailing resync, got {other:?}"),
        }
    }

    #[test]
    fn every_word_is_decoded_or_reported() {
        // An unknown word never stops the walk: the input keeps going.
        let table = table();
        let entries = vec![
            entry("0", "a0000200", "50803001"),
            entry("1", "00000000", "f8000140"),
        ];
        let lines = disassemble(&table, &entries);
        assert_eq!(lines.len(), 3);
        assert!(matches!(lines[0], Line::Unknown(_)));
    }

    #[test]
    fn stats_count_classes_and_runs() {
        let table = table();
        let entries = vec![
            entry("0", "00000000", "f8000140"), // class 0x1f, raw bits
            entry("1", "a0000200", "50803001"), // class 0x0a, unknown
            entry("2", "b000480a", "a8820886"), // class 0x15, unknown
            entry("3", "00000006", "f9000040"), // class 0x1f, raw bits
        ];
        let s = stats(&disassemble(&table, &entries));
        assert_eq!(s.total(), 4);
        assert_eq!(s.per_class[0x1f], 2);
        assert_eq!(s.per_class[0x0a], 1);
        assert_eq!(s.per_class[0x15], 1);
        assert_eq!(s.unknown, 2);
        assert_eq!(s.with_raw, 2);
        assert_eq!(s.full, 0);
        assert_eq!(s.runs, 1);
        assert_eq!(s.longest_run, 2);
    }
}