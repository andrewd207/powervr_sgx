// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Joseph Telaak
//! Attribution: which words belong to which source line, by neutralisation.
//!
//! The compiler is a black box with one input (the source) and one output
//! (the program's words), so the only way to say which word came from which
//! line is to change one line and watch the words. Neutralise a statement
//! line, recompile, and the operations that are gone were that line's; the
//! operations that stayed belong to the rest of the shader.
//!
//! The comparison is by **operation**, not by exact word. Neutralising a line
//! makes the compiler renumber the registers of every other word that depends
//! on it, so the exact words change even when the operations do not; a diff of
//! exact words would call the whole program shared. The decoded mnemonic (the
//! operation) is stable under that renumbering, so the multiset of mnemonics
//! is what is compared: the mnemonics that disappear when one line is
//! neutralised are that line's.
//!
//! A line is neutralised by **substitution**, not deletion: its right-hand
//! side becomes a fresh uniform of the same type, so the lines that read the
//! variable still compile and still use it. The output line is not
//! neutralised -- it is the shader's defining write -- so the pack it writes
//! is never removed by any variant and is attributed to it as leftover.
//!
//! The line that owns an operation is the one whose neutralisation removes it
//! while removing the fewest *other* operations: the most specific remover.
//! When two lines are equally specific, the operation is ambiguous and is
//! reported as shared rather than guessed at.
//!
//! The word lists are still compared by content, not by index: neutralising a
//! line renumbers everything after it, so the same instruction sits at a
//! different index in the variant. A multiset counts each operation as many
//! times as it occurs.

use std::collections::BTreeMap;

use crate::words::{Output, Word};

/// How a candidate line was taken out of the source.
#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub enum Edit {
    /// The line is gone.
    #[default]
    Delete,
    /// The line's statement was replaced by a neutral one.
    Neutralise,
}

impl Edit {
    /// How the edit prints in the report.
    pub fn label(self) -> &'static str {
        match self {
            Edit::Delete => "deleted",
            Edit::Neutralise => "neutralised",
        }
    }
}

/// The words of a usse2c output file, both programs in order.
pub fn all_words(out: &Output) -> Vec<Word> {
    out.all_words()
}

/// Whether a variant's compile succeeded.
///
/// The harness writes `ok 1` only when the GLSL compiler accepted the source
/// and libusc's hardware compile went through, so the flag and the presence
/// of a `hwstatus` line agree; either is enough here.
pub fn compiled(out: &Output) -> bool {
    out.header.ok == Some(true) || out.header.hw_ok == Some(true)
}

/// The multiset of operations: each distinct mnemonic with how many words
/// carry it. A word the disassembler did not match carries the key
/// [`.word`](NO_MNEMONIC).
pub type MnemonicMultiset = BTreeMap<String, usize>;

/// The key a word with no decoded mnemonic carries, so that unknown words are
/// still counted (and still diffed) rather than dropped.
pub const NO_MNEMONIC: &str = ".word";

/// Build a mnemonic multiset from a word list's aligned mnemonics.
pub fn mnemonic_multiset(mnemonics: &[Option<String>]) -> MnemonicMultiset {
    let mut out: MnemonicMultiset = BTreeMap::new();
    for m in mnemonics {
        let key = m.clone().unwrap_or_else(|| NO_MNEMONIC.to_string());
        *out.entry(key).or_insert(0) += 1;
    }
    out
}

/// The operations in `from` that are not in `to`, as many times as they occur
/// in each.
///
/// This is the neutralisation test: `from` is the base, `to` the variant with
/// one line substituted, and what is missing is what that line owned.
pub fn ms_removed(from: &MnemonicMultiset, to: &MnemonicMultiset) -> MnemonicMultiset {
    let mut out: MnemonicMultiset = BTreeMap::new();
    for (key, count) in from {
        let left = count.saturating_sub(to.get(key).copied().unwrap_or(0));
        if left > 0 {
            out.insert(key.clone(), left);
        }
    }
    out
}

/// One line's attribution: the words it owns, and whether its variant could
/// be compiled at all.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct LineAttribution {
    /// The line number.
    pub line: usize,
    /// The words this line owns.
    pub own: Vec<Word>,
    /// Whether the neutralised variant compiled; a line whose variant did not
    /// compile owns nothing and keeps the compiler's complaint.
    pub compiled: bool,
    /// The compiler's complaint when the variant did not compile.
    pub log: Option<String>,
}

/// The class of the colour pack, h27-31 == 0x08. A leftover word of this
/// class is the shader's output pack and belongs to the output line.
const PACK_CLASS: u8 = 0x08;

/// Attribute the base words to the neutralised lines, by operation.
///
/// `base_words` and `base_mnemonics` are aligned, one mnemonic per word.
/// `removed` maps each neutralised line number to the mnemonic multiset its
/// neutralisation took out of the base. `output_line` is the line that writes
/// the shader output, which owns any leftover pack; when it is `None` the
/// leftover pack is reported as shared instead.
///
/// The rule, per distinct base operation:
///
/// - no neutralised line removed it -- it is intrinsic (the output pack, or a
///   prologue word). A pack goes to the output line; anything else is shared.
/// - one line removed it most specifically (the fewest other operations taken
///   out alongside it) -- that line owns it, up to how many it removed; any
///   leftover follows the intrinsic rule above.
/// - two lines tied on specificity -- the operation is ambiguous and shared.
///
/// The return is the per-line ownership and the global shared words; every
/// base word ends up in exactly one of them, so the cycles add up.
pub fn attribute_lines(
    base_words: &[Word],
    base_mnemonics: &[Option<String>],
    removed: &BTreeMap<usize, MnemonicMultiset>,
    output_line: Option<usize>,
) -> (Vec<LineAttribution>, Vec<Word>) {
    let base_ms = mnemonic_multiset(base_mnemonics);

    // For each distinct base operation, who owns it and how many it claims.
    // The claim is how many of that operation the owner's neutralisation
    // removed; the rest is leftover.
    let mut owner_of: BTreeMap<String, Option<usize>> = BTreeMap::new();
    let mut claim_of: BTreeMap<String, usize> = BTreeMap::new();
    let mut ambiguous: BTreeMap<String, ()> = BTreeMap::new();
    for (m, _count) in &base_ms {
        // The lines whose neutralisation removed at least one of this op.
        let removers: Vec<(usize, usize)> = removed
            .iter()
            .filter_map(|(line, rm)| {
                let n = rm.get(m).copied().unwrap_or(0);
                (n > 0).then_some((*line, n))
            })
            .collect();
        if removers.is_empty() {
            // Intrinsic: nobody removed it.
            continue;
        }
        // The most specific remover: the one that removed the fewest distinct
        // operations in total.
        let min_size = removers
            .iter()
            .map(|(line, _)| removed[line].len())
            .min()
            .unwrap_or(0);
        let winners: Vec<usize> = removers
            .iter()
            .filter(|(line, _)| removed[line].len() == min_size)
            .map(|(line, _)| *line)
            .collect();
        if winners.len() == 1 {
            // The owner claims as many of this operation as its own
            // neutralisation removed; look that count up by line, not by
            // position in the winner list.
            let owner = winners[0];
            let claim = removed
                .get(&owner)
                .and_then(|rm| rm.get(m))
                .copied()
                .unwrap_or(0);
            owner_of.insert(m.clone(), Some(owner));
            claim_of.insert(m.clone(), claim);
        } else {
            // A tie: ambiguous, shared.
            ambiguous.insert(m.clone(), ());
        }
    }

    // Walk the base words in order, assigning each to its owner up to the
    // claim, then to the leftover destination.
    let mut own: BTreeMap<usize, Vec<Word>> = BTreeMap::new();
    let mut shared: Vec<Word> = Vec::new();
    // How many of each operation each owner has already been given.
    let mut given: BTreeMap<(usize, String), usize> = BTreeMap::new();

    for (word, mnemonic) in base_words.iter().zip(base_mnemonics.iter()) {
        let m = mnemonic.clone().unwrap_or_else(|| NO_MNEMONIC.to_string());
        if ambiguous.contains_key(&m) {
            shared.push(*word);
            continue;
        }
        match owner_of.get(&m) {
            Some(Some(owner)) => {
                let claim = claim_of.get(&m).copied().unwrap_or(0);
                let used = given.get(&(*owner, m.clone())).copied().unwrap_or(0);
                if used < claim {
                    own.entry(*owner).or_default().push(*word);
                    given.insert((*owner, m.clone()), used + 1);
                } else {
                    // Over the claim: leftover.
                    push_leftover(*word, output_line, &mut own, &mut shared);
                }
            }
            // Intrinsic (no owner): leftover.
            _ => {
                push_leftover(*word, output_line, &mut own, &mut shared);
            }
        }
    }

    // Collect the per-line attributions for the lines that were neutralised
    // plus the output line.
    let mut lines: Vec<usize> = removed.keys().copied().collect();
    if let Some(out_line) = output_line {
        if !lines.contains(&out_line) {
            lines.push(out_line);
        }
    }
    lines.sort();
    let attributions = lines
        .into_iter()
        .map(|line| LineAttribution {
            line,
            own: own.remove(&line).unwrap_or_default(),
            compiled: true,
            log: None,
        })
        .collect();
    (attributions, shared)
}

/// Send one leftover word to the output line when it is a pack, else to the
/// shared pile. The output line owns the pack it writes; anything else that
/// no line removed is intrinsic and shared.
fn push_leftover(
    word: Word,
    output_line: Option<usize>,
    own: &mut BTreeMap<usize, Vec<Word>>,
    shared: &mut Vec<Word>,
) {
    if let Some(out_line) = output_line {
        if word.class() == PACK_CLASS {
            own.entry(out_line).or_default().push(word);
            return;
        }
    }
    shared.push(word);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn word(low: u32, high: u32) -> Word {
        Word { low, high }
    }

    fn output(text: &str) -> Output {
        crate::words::parse(text)
    }

    // The multiset diff the coordinator asked for a unit test of.

    #[test]
    fn a_mnemonic_multiset_counts_repeats() {
        let ms = mnemonic_multiset(&[
            Some("fmul".to_string()),
            Some("fmul".to_string()),
            Some("pck".to_string()),
        ]);
        assert_eq!(ms["fmul"], 2);
        assert_eq!(ms["pck"], 1);
    }

    #[test]
    fn an_unknown_word_is_counted_under_its_placeholder() {
        let ms = mnemonic_multiset(&[None, Some("pck".to_string())]);
        assert_eq!(ms[NO_MNEMONIC], 1);
        assert_eq!(ms["pck"], 1);
    }

    #[test]
    fn ms_removed_finds_the_operations_that_vanished() {
        let base: MnemonicMultiset =
            [("fmul".to_string(), 1), ("fdp4".to_string(), 1), ("pck".to_string(), 2)]
                .into_iter()
                .collect();
        let variant: MnemonicMultiset =
            [("fdp4".to_string(), 1), ("pck".to_string(), 2)].into_iter().collect();
        let gone = ms_removed(&base, &variant);
        assert_eq!(gone.get("fmul"), Some(&1));
        // fdp4 and pck survived, so they are not removed.
        assert_eq!(gone.get("fdp4"), None);
        assert_eq!(gone.get("pck"), None);
    }

    #[test]
    fn ms_removed_keeps_the_copies_that_survive() {
        // Two pcks, one still there: one is removed.
        let base: MnemonicMultiset = [("pck".to_string(), 2)].into_iter().collect();
        let variant: MnemonicMultiset = [("pck".to_string(), 1)].into_iter().collect();
        assert_eq!(ms_removed(&base, &variant).get("pck"), Some(&1));
    }

    #[test]
    fn ms_removed_of_nothing_is_empty() {
        let base: MnemonicMultiset = [("fmul".to_string(), 1)].into_iter().collect();
        assert!(ms_removed(&base, &base).is_empty());
    }

    // The attribution rule.

    /// A base like p.glsl's: fmul, fdp4, ffract, fadd, nop, pck, pck, with
    /// two neutralised lines and a cascade line.
    fn p_base() -> (Vec<Word>, Vec<Option<String>>) {
        let words = vec![
            word(0, 0xf800_0940), // nop
            word(0xaf99_8002, 0x40c0_0dbc), // pck (conversion)
            word(0xcf44_017c, 0x08a4_4f84), // fmul
            word(0x0f11_a23d, 0x1891_8880), // fdp4
            word(0x0f44_2f7d, 0x08a4_4f84), // ffract
            word(0x0f04_1f7c, 0x08a4_0784), // fadd
            word(0x201d_bc00, 0x4081_0c3e), // pck (output)
        ];
        let mnemonics = vec![
            Some("nop".to_string()),
            Some("pck".to_string()),
            Some("fmul".to_string()),
            Some("fdp4".to_string()),
            Some("ffract".to_string()),
            Some("fadd".to_string()),
            Some("pck".to_string()),
        ];
        (words, mnemonics)
    }

    #[test]
    fn the_most_specific_remover_owns_an_operation() {
        let (words, mnemonics) = p_base();
        // Line 1 removes only fmul; line 3 removes everything (the cascade).
        let mut removed: BTreeMap<usize, MnemonicMultiset> = BTreeMap::new();
        removed.insert(
            1,
            [("fmul".to_string(), 1)].into_iter().collect(),
        );
        removed.insert(
            3,
            [
                ("fmul".to_string(), 1),
                ("fdp4".to_string(), 1),
                ("ffract".to_string(), 1),
                ("fadd".to_string(), 1),
                ("nop".to_string(), 1),
                ("pck".to_string(), 1),
            ]
            .into_iter()
            .collect(),
        );
        let (attributions, shared) = attribute_lines(&words, &mnemonics, &removed, Some(4));
        // fmul belongs to line 1, the specific remover, not line 3.
        let line1 = attributions.iter().find(|a| a.line == 1).unwrap();
        assert!(line1.own.iter().any(|w| w.high == 0x08a4_4f84 && w.low == 0xcf44_017c));
        // ffract, fadd, nop belong to line 3 (only it removed them).
        let line3 = attributions.iter().find(|a| a.line == 3).unwrap();
        assert!(line3.own.iter().any(|w| w.high == 0x08a4_4f84 && w.low == 0x0f44_2f7d)); // ffract
        assert!(line3.own.iter().any(|w| w.high == 0x08a4_0784)); // fadd
        // The output pack (the leftover) belongs to the output line 4.
        let line4 = attributions.iter().find(|a| a.line == 4).unwrap();
        assert_eq!(line4.own.len(), 1);
        assert_eq!(line4.own[0].low, 0x201d_bc00);
        // Nothing is left unaccounted.
        assert!(shared.is_empty());
    }

    #[test]
    fn a_tie_is_reported_shared() {
        let (words, mnemonics) = p_base();
        // Two lines each remove exactly fmul and nothing else: a tie.
        let mut removed: BTreeMap<usize, MnemonicMultiset> = BTreeMap::new();
        removed.insert(1, [("fmul".to_string(), 1)].into_iter().collect());
        removed.insert(2, [("fmul".to_string(), 1)].into_iter().collect());
        let (_attributions, shared) = attribute_lines(&words, &mnemonics, &removed, None);
        // fmul is ambiguous; the rest is intrinsic (no remover) and, with no
        // output line, shared.
        assert!(shared.iter().any(|w| w.low == 0xcf44_017c)); // fmul
    }

    #[test]
    fn a_word_no_line_removes_is_intrinsic_to_the_output_line() {
        let (words, mnemonics) = p_base();
        // No line removes anything: everything is intrinsic. The pack goes to
        // the output line; the rest is shared.
        let removed: BTreeMap<usize, MnemonicMultiset> = BTreeMap::new();
        let (attributions, shared) = attribute_lines(&words, &mnemonics, &removed, Some(4));
        let line4 = attributions.iter().find(|a| a.line == 4).unwrap();
        // The output pack is attributed to line 4.
        assert!(line4.own.iter().any(|w| w.low == 0x201d_bc00));
        // The conversion pack is also a pack, so it too goes to line 4; the
        // non-pack words are shared.
        assert!(shared.iter().any(|w| w.high == 0x08a4_4f84)); // fmul
    }

    #[test]
    fn compiled_reads_the_header() {
        assert!(compiled(&output("ok 1\nhwstatus 0\n")));
        assert!(!compiled(&output("ok 0\nlog bad\n")));
        assert!(!compiled(&output("name x\n")));
    }

    #[test]
    fn an_edit_says_how_it_was_done() {
        assert_eq!(Edit::Delete.label(), "deleted");
        assert_eq!(Edit::Neutralise.label(), "neutralised");
    }

    #[test]
    fn all_words_merges_both_programs() {
        let out = output("name x\nmain 1\n0000 11111111 22222222\nsec 1\n0000 33333333 44444444\n");
        assert_eq!(all_words(&out).len(), 2);
    }
}