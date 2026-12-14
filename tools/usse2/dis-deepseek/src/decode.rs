//! Matching the definitions against a word and decoding it.
//!
//! The definitions are tried in file order; the first whose fixed bits all
//! match wins. Every bit a form neither fixes nor names is collected as raw
//! bits, so no bit is ever dropped. A word no form matches is `Unknown`.

use crate::bits::{Side, Word};
use crate::defs::{ArgDef, Def, Status};

/// A decoded argument, ready to print.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ArgValue {
    /// The argument's name.
    pub name: String,
    /// The value read from the word.
    pub value: u64,
    /// How well the page backs the argument.
    pub status: Status,
}

/// A run of adjacent bits no argument and no fixed value covered.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RawRun {
    /// The half-word.
    pub side: Side,
    /// The lowest bit of the run.
    pub lo: u8,
    /// The highest bit of the run.
    pub hi: u8,
    /// The bits, right-aligned to `lo`.
    pub value: u64,
}

/// The line for one word, without its `IDX LOW HIGH` prefix.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Decoded {
    /// A form matched.
    Insn {
        /// The mnemonic that matched.
        mnemonic: String,
        /// Its arguments, in the definition's order.
        args: Vec<ArgValue>,
        /// The bits nothing covered.
        raw: Vec<RawRun>,
        /// The index of the definition in the table.
        def_index: usize,
    },
    /// No form matched; the word is printed as `.word`.
    Unknown {
        /// The class field (h27-31).
        class: u8,
    },
}

/// A whole instruction table.
#[derive(Debug, Clone, Default)]
pub struct Table {
    defs: Vec<Def>,
}

impl Table {
    /// Build a table from parsed definitions.
    pub fn new(defs: Vec<Def>) -> Table {
        Table { defs }
    }

    /// The definitions, in match order.
    pub fn defs(&self) -> &[Def] {
        &self.defs
    }

    /// Find the first definition whose fixed bits match, and decode the word with it.
    pub fn decode(&self, w: &Word) -> Decoded {
        match self.defs.iter().position(|d| d.matches(w)) {
            Some(def_index) => {
                let d = &self.defs[def_index];
                Decoded::Insn {
                    mnemonic: d.mnemonic.clone(),
                    args: extract_args(d, w),
                    raw: raw_runs(d, w),
                    def_index,
                }
            }
            None => Decoded::Unknown { class: class_of(w) },
        }
    }
}

/// The class field: h27-31 of the high word.
pub fn class_of(w: &Word) -> u8 {
    (w.high >> 27) as u8 & 0x1f
}

/// Read every argument of a form.
pub fn extract_args(d: &Def, w: &Word) -> Vec<ArgValue> {
    d.args.iter().map(|a| read_arg(a, w)).collect()
}

fn read_arg(a: &ArgDef, w: &Word) -> ArgValue {
    let mut value = a.extract(w);
    if a.invert {
        // A one-bit field read as its inverse.
        value ^= 1;
    }
    ArgValue { name: a.name.clone(), value, status: a.status }
}

/// The bits of a word that the form's fixed values and arguments leave unnamed.
pub fn raw_runs(d: &Def, w: &Word) -> Vec<RawRun> {
    let mut covered = [[false; 32]; 2];
    for f in &d.fixed {
        for n in f.range.lo..=f.range.hi {
            covered[side_index(f.range.side)][usize::from(n)] = true;
        }
    }
    for a in &d.args {
        for (side, n) in a.bits() {
            covered[side_index(side)][usize::from(n)] = true;
        }
    }
    let mut runs = Vec::new();
    for side in [Side::Low, Side::High] {
        let mut n = 0u8;
        while n < 32 {
            if covered[side_index(side)][usize::from(n)] {
                n += 1;
                continue;
            }
            // The run starts here; extend it while the next bit is also free.
            let lo = n;
            while n < 32 && !covered[side_index(side)][usize::from(n)] {
                n += 1;
            }
            let hi = n - 1;
            let width = u32::from(hi - lo) + 1;
            let value = (w.half(side) >> lo) & (u32::MAX >> (32 - width));
            runs.push(RawRun { side, lo, hi, value: u64::from(value) });
        }
    }
    runs
}

fn side_index(side: Side) -> usize {
    match side {
        Side::Low => 0,
        Side::High => 1,
    }
}

/// A body of words from a file: the `IDX LOW HIGH` lines, in order.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Words {
    /// The words, each with its printed index.
    pub items: Vec<(String, Word)>,
}

/// The result of decoding a whole body.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Listing {
    /// One entry per word, in order.
    pub lines: Vec<ListingLine>,
}

/// One output line of a listing: a decoded word, an unknown word, or a resync note.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ListingLine {
    /// A word decoded by some form.
    Word {
        /// The printed index.
        idx: String,
        /// The word.
        word: Word,
        /// How it decoded.
        decoded: Decoded,
    },
    /// A word no form matches.
    Unknown {
        /// The printed index.
        idx: String,
        /// The word.
        word: Word,
        /// The run of unknown words this one belongs to, and how many it has.
        run: RunInfo,
    },
}

/// Where an unknown run ends: the next word a form decodes, if any.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RunInfo {
    /// The number of words in the whole run (this line is in a run of `len`).
    pub len: usize,
    /// The index of the word after the run and its mnemonic, when one decodes.
    pub resync: Option<(String, String)>,
}

/// A run of consecutive unknown words, as counted by [`decode_words`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct UnknownRun {
    /// The index of the run's first unknown word.
    pub start: String,
    /// How many words it holds.
    pub len: usize,
    /// The index of the word that resynced, and its mnemonic, if any.
    pub resync: Option<(String, String)>,
}

/// Counts for `--stats`.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Stats {
    /// Words per class (h27-31), filled to 32 in `decode_words`.
    pub classes: [usize; 32],
    /// Decoded words whose every bit was covered.
    pub fully_covered: usize,
    /// Decoded words with at least one raw bit.
    pub with_raw: usize,
    /// Words no form matched.
    pub unknown: usize,
    /// Runs of consecutive unknown words.
    pub unknown_runs: Vec<UnknownRun>,
}

impl Stats {
    /// The longest run of unknown words.
    pub fn longest_unknown_run(&self) -> usize {
        self.unknown_runs.iter().map(|r| r.len).max().unwrap_or(0)
    }
}

/// Decode every word in order.
///
/// Every word is 64 bits wide, so an unknown word never stops the scan: the
/// decoder carries on with the next word and finds the next form it knows.
/// A run of unknown words is followed by one summary (`; N unknown words,
/// resync at IDX mnemonic`), which the formatter prints before the next
/// decoded instruction.
pub fn decode_words(table: &Table, words: &[(String, Word)]) -> (Listing, Stats) {
    let mut decoded: Vec<Option<Decoded>> = Vec::with_capacity(words.len());
    let mut stats = Stats::default();
    for (_, w) in words {
        stats.classes[usize::from(class_of(w))] += 1;
        let d = table.decode(w);
        match &d {
            Decoded::Insn { raw, .. } if raw.is_empty() => stats.fully_covered += 1,
            Decoded::Insn { .. } => stats.with_raw += 1,
            Decoded::Unknown { .. } => stats.unknown += 1,
        }
        decoded.push(Some(d));
    }
    // Find each run of unknown words and the word that ends it.
    let mut run_info: Vec<Option<RunInfo>> = vec![None; words.len()];
    let mut runs: Vec<UnknownRun> = Vec::new();
    let mut i = 0;
    while i < words.len() {
        if !matches!(decoded[i], Some(Decoded::Unknown { .. })) {
            i += 1;
            continue;
        }
        let start = i;
        while i < words.len() && matches!(decoded[i], Some(Decoded::Unknown { .. })) {
            i += 1;
        }
        let len = i - start;
        // The word after the run: the resync point, when it decodes.
        let resync = match (words.get(i), decoded.get(i)) {
            (Some((idx, _)), Some(Some(Decoded::Insn { mnemonic, .. }))) => {
                Some((idx.clone(), mnemonic.clone()))
            }
            _ => None,
        };
        for slot in &mut run_info[start..i] {
            *slot = Some(RunInfo { len, resync: resync.clone() });
        }
        runs.push(UnknownRun { start: words[start].0.clone(), len, resync });
    }
    stats.unknown_runs = runs;
    let mut lines = Vec::with_capacity(words.len());
    for (i, (idx, word)) in words.iter().enumerate() {
        let d = decoded[i].take().expect("decoded once");
        match d {
            Decoded::Unknown { .. } => lines.push(ListingLine::Unknown {
                idx: idx.clone(),
                word: *word,
                run: run_info[i].clone().expect("unknown words are in a run"),
            }),
            d => lines.push(ListingLine::Word { idx: idx.clone(), word: *word, decoded: d }),
        }
    }
    (Listing { lines }, stats)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bits::parse_range;
    use crate::defs;

    fn table() -> Table {
        let text = "\
op20  h27-31=0x14 dst:l21-27:c
nop   h27-31=0x1f h6-8=5 h20-22=0 end:h18:c
nop   h27-31=0x1f h6-8=5
";
        Table::new(defs::parse(text).unwrap())
    }

    fn word(low: u32, high: u32) -> Word {
        Word::new(low, high)
    }

    #[test]
    fn first_match_wins() {
        // A discard's nop: h23 (skipinv) set, h18 clear.
        let w = word(0, 0xf800_0140);
        let Decoded::Insn { def_index, args, .. } = table().decode(&w) else { panic!() };
        assert_eq!(args[0].value, 0);
        // The limited form (def 1) comes before the bare one (def 2).
        assert_eq!(def_index, 1);
        let t = Table::new(defs::parse("a h27-31=0x1f h20-22=0 h6-8=5 end:h18:c\nb h27-31=0x1f h20-22=0 h6-8=5\n").unwrap());
        let Decoded::Insn { mnemonic, .. } = t.decode(&word(0, 0xf800_0140)) else { panic!() };
        assert_eq!(mnemonic, "a");
    }

    #[test]
    fn unnamed_bits_are_raw() {
        let t = table();
        // The limited nop (def 1): only the end argument.
        let w = word(0, 0xf804_0140);
        let Decoded::Insn { args, raw, def_index, .. } = t.decode(&w) else { panic!() };
        assert_eq!(def_index, 1);
        assert_eq!(args[0].value, 1);
        // h0-5, h9-17 and h19-26 are unnamed; the whole low word too.
        let spans: Vec<(Side, u8, u8)> = raw.iter().map(|r| (r.side, r.lo, r.hi)).collect();
        assert_eq!(
            spans,
            vec![
                (Side::Low, 0, 31),
                (Side::High, 0, 5),
                (Side::High, 9, 17),
                (Side::High, 19, 19),
                (Side::High, 23, 26),
            ]
        );
        // f8040140: bits 9-17 hold 0x02, bit 19 (nosched) is 0, bits 23-26 0x02.
        assert_eq!(raw[2].value, 0);
        assert_eq!(raw[3].value, 0);
        assert_eq!(raw[4].value, 0);
    }

    #[test]
    fn unknown_words_and_resync() {
        let t = table();
        let words = vec![
            ("0".to_string(), word(0, 0xf804_0140)),
            ("1".to_string(), word(0, 0x6000_0000)), // class 0x0c
            ("2".to_string(), word(0, 0x6800_0000)), // class 0x0d, no form
            ("3".to_string(), word(0, 0x1200_0000)), // class 0x09: no form
            ("4".to_string(), word(0, 0xa000_0000)), // class 0x14: op20
        ];
        let (listing, stats) = decode_words(&t, &words);
        assert_eq!(stats.classes[0x1f], 1);
        assert_eq!(stats.unknown, 3);
        assert_eq!(stats.unknown_runs.len(), 1);
        assert_eq!(stats.longest_unknown_run(), 3);
        let r = &stats.unknown_runs[0];
        assert_eq!(r.start, "1");
        assert_eq!(r.resync, Some(("4".to_string(), "op20".to_string())));
        for line in &listing.lines[1..4] {
            match line {
                ListingLine::Unknown { run, .. } => {
                    assert_eq!(run.len, 3);
                    assert_eq!(run.resync.as_ref().unwrap().0, "4");
                }
                other => panic!("{other:?}"),
            }
        }
    }

    #[test]
    fn trailing_unknown_run_has_no_resync() {
        let t = table();
        let words = vec![
            ("0".to_string(), word(0, 0x2000_0000)),
            ("1".to_string(), word(0, 0x2000_0000)),
        ];
        let (_, stats) = decode_words(&t, &words);
        assert_eq!(stats.unknown_runs.len(), 1);
        assert_eq!(stats.unknown_runs[0].resync, None);
    }

    #[test]
    fn class_is_h27_to_h31() {
        assert_eq!(class_of(&word(0, 0xffff_ffff)), 0x1f);
        assert_eq!(class_of(&word(0, 0x0800_0000)), 0x01);
        assert_eq!(class_of(&word(0xffff_ffff, 0x07ff_ffff)), 0);
        assert_eq!(parse_range("h27-31").is_some(), true);
    }
}

impl Stats {
    /// Add another file's counts to this one.
    pub fn add(&mut self, other: &Stats) {
        for (a, b) in self.classes.iter_mut().zip(other.classes) {
            *a += b;
        }
        self.fully_covered += other.fully_covered;
        self.with_raw += other.with_raw;
        self.unknown += other.unknown;
        self.unknown_runs.extend(other.unknown_runs.iter().cloned());
    }
}
