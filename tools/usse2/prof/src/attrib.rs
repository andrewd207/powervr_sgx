//! Attribution: which words belong to which source line, by deletion.
//!
//! The compiler is a black box with one input (the source) and one output
//! (the program's words), so the only way to say which word came from which
//! line is to change one line and watch the words. Delete a statement line,
//! recompile, and the words that are gone were that line's; the words that
//! stayed belong to the rest of the shader and are shared.
//!
//! Deletion alone is too blunt: taking a declaration out stops the lines that
//! read it from compiling, so the variant fails and says nothing. Each
//! candidate is therefore tried two ways -- deleted, and neutralised to a
//! value the following lines still accept -- and the file records which of
//! the two worked. A word present in the base and gone from a variant is
//! that variant's line's own; a word present in several variants is shared,
//! and the report says so rather than splitting it.
//!
//! The word lists are compared by content, not by index: deleting a line
//! renumbers everything after it, so the same instruction sits at a
//! different index in the variant. A multiset of (low, high) pairs is the
//! comparison, and a word that appears twice is counted twice.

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

/// One variant: the source with one line changed, and what it compiled to.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Variant {
    /// The line number that was changed.
    pub line: usize,
    /// How it was changed.
    pub edit: Edit,
    /// Whether the compile produced a program at all.
    pub compiled: bool,
    /// What the compiler said when it failed, when it failed.
    pub log: Option<String>,
    /// The words the variant compiled to, both programs together.
    pub words: Vec<Word>,
}

impl Variant {
    /// Whether this variant is worth comparing against the base.
    pub fn usable(&self) -> bool {
        self.compiled
    }
}

/// The words a line owns, and the ones it shares.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Attribution {
    /// The line number.
    pub line: usize,
    /// The edit that produced it.
    pub edit: Edit,
    /// The words that disappeared with this line: its own.
    pub own: Vec<Word>,
    /// The words that disappeared here but also under another line: shared.
    pub shared: Vec<Word>,
    /// Whether the variant compiled; a line that does not is unattributable.
    pub compiled: bool,
    /// The compiler's complaint when the variant did not compile.
    pub log: Option<String>,
}

/// What every line of the source was found to own.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Profile {
    /// The base program, before any line was taken out.
    pub base: Output,
    /// One entry per candidate line, in source order.
    pub lines: Vec<Attribution>,
}

/// The multiset of words: each distinct word with how many times it occurs.
pub type Multiset = BTreeMap<(u32, u32), usize>;

/// Turn a word list into a multiset.
pub fn multiset(words: &[Word]) -> Multiset {
    let mut out: Multiset = BTreeMap::new();
    for word in words {
        *out.entry((word.low, word.high)).or_insert(0) += 1;
    }
    out
}

/// The words in `from` that are not in `to`, as many times as they occur in
/// each.
///
/// This is the deletion test: `from` is the base, `to` the variant with one
/// line gone, and what is missing is what that line owned.
pub fn removed(from: &Multiset, to: &Multiset) -> Vec<Word> {
    let mut out = Vec::new();
    for (key, count) in from {
        let left = count.saturating_sub(to.get(key).copied().unwrap_or(0));
        for _ in 0..left {
            out.push(Word {
                low: key.0,
                high: key.1,
            });
        }
    }
    out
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

/// Attribute one line against the base.
///
/// `base` is the whole shader; `variant` is the same shader with one line
/// changed. A variant that did not compile attributes nothing and keeps the
/// compiler's log, so the report can say why the line is blind.
pub fn attribute(base: &Multiset, variant: &Variant) -> Attribution {
    let mut att = Attribution {
        line: variant.line,
        edit: variant.edit,
        own: Vec::new(),
        shared: Vec::new(),
        compiled: variant.compiled,
        log: variant.log.clone(),
    };
    if variant.usable() {
        att.own = removed(base, &multiset(&variant.words));
    }
    att
}

/// Split each line's own words into its own and the words other lines also
/// took out.
///
/// Two lines that both feed one instruction both lose it when either is
/// removed, so the instruction is not either line's alone; it is reported as
/// shared and the lines that hold it are named.
pub fn resolve_shared(profile: &mut Profile) {
    // How many lines took out each word.
    let mut holders: BTreeMap<(u32, u32), Vec<usize>> = BTreeMap::new();
    for att in &profile.lines {
        for word in &att.own {
            holders.entry((word.low, word.high)).or_default().push(att.line);
        }
    }
    for att in &mut profile.lines {
        let mut own = Vec::new();
        let mut shared = Vec::new();
        for word in std::mem::take(&mut att.own) {
            match holders.get(&(word.low, word.high)) {
                Some(lines) if lines.len() > 1 => shared.push(word),
                _ => own.push(word),
            }
        }
        att.own = own;
        att.shared = shared;
    }
}

/// The words of the base that no line took out.
///
/// A word that survives every deletion belongs to the shader as a whole --
/// the prologue, the output pack, or a line the tool could not change -- so
/// it is listed rather than dropped.
pub fn unattributed(profile: &Profile) -> Vec<Word> {
    let base = multiset(&all_words(&profile.base));
    // Words every line owns are subtracted; a word only some lines own stays.
    let mut left = base;
    for att in &profile.lines {
        if !att.compiled {
            continue;
        }
        for word in &att.own {
            let key = (word.low, word.high);
            if let Some(count) = left.get_mut(&key) {
                *count = count.saturating_sub(1);
            }
        }
    }
    let mut out = Vec::new();
    for (key, count) in &left {
        for _ in 0..*count {
            out.push(Word {
                low: key.0,
                high: key.1,
            });
        }
    }
    out
}

/// The lines that hold a word, for the report's shared note.
pub fn holders_of(profile: &Profile, word: &Word) -> Vec<usize> {
    profile
        .lines
        .iter()
        .filter(|att| att.own.contains(word) || att.shared.contains(word))
        .map(|att| att.line)
        .collect()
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

    #[test]
    fn a_multiset_counts_repeats() {
        let words = vec![word(1, 2), word(1, 2), word(3, 4)];
        let set = multiset(&words);
        assert_eq!(set[&(1, 2)], 2);
        assert_eq!(set[&(3, 4)], 1);
    }

    #[test]
    fn removed_finds_the_words_that_vanished() {
        let base = multiset(&[word(1, 2), word(3, 4), word(5, 6)]);
        let variant = multiset(&[word(3, 4)]);
        let gone = removed(&base, &variant);
        assert_eq!(gone.len(), 2);
        assert!(gone.contains(&word(1, 2)));
        assert!(gone.contains(&word(5, 6)));
    }

    #[test]
    fn removed_keeps_the_copies_that_survive() {
        // Two identical words, one still there: one is the line's own.
        let base = multiset(&[word(1, 2), word(1, 2)]);
        let variant = multiset(&[word(1, 2)]);
        assert_eq!(removed(&base, &variant).len(), 1);
    }

    #[test]
    fn a_line_that_did_not_compile_owns_nothing() {
        let base = multiset(&[word(1, 2)]);
        let variant = Variant {
            line: 5,
            edit: Edit::Delete,
            compiled: false,
            log: Some("no".to_string()),
            words: vec![],
        };
        let att = attribute(&base, &variant);
        assert!(!att.compiled);
        assert!(att.own.is_empty());
        assert!(att.log.is_some());
    }

    #[test]
    fn a_word_two_lines_take_out_is_shared() {
        let mut profile = Profile {
            base: output(
                "name x\nstage frag\nok 1\nhwstatus 0\nmain 2\n0000 11111111 22222222\n0001 33333333 44444444\nsec 0\n",
            ),
            lines: vec![
                Attribution {
                    line: 5,
                    edit: Edit::Delete,
                    own: vec![word(1, 2)],
                    shared: vec![],
                    compiled: true,
                    log: None,
                },
                Attribution {
                    line: 6,
                    edit: Edit::Neutralise,
                    own: vec![word(1, 2)],
                    shared: vec![],
                    compiled: true,
                    log: None,
                },
            ],
        };
        resolve_shared(&mut profile);
        assert!(profile.lines[0].own.is_empty());
        assert_eq!(profile.lines[0].shared, vec![word(1, 2)]);
        assert_eq!(profile.lines[1].shared, vec![word(1, 2)]);
    }

    #[test]
    fn a_word_one_line_takes_out_is_its_own() {
        let mut profile = Profile {
            base: Output::default(),
            lines: vec![Attribution {
                line: 5,
                edit: Edit::Delete,
                own: vec![word(9, 9)],
                shared: vec![],
                compiled: true,
                log: None,
            }],
        };
        resolve_shared(&mut profile);
        assert_eq!(profile.lines[0].own, vec![word(9, 9)]);
        assert!(profile.lines[0].shared.is_empty());
    }

    #[test]
    fn unattributed_keeps_what_no_line_explains() {
        let profile = Profile {
            base: output(
                "name x\nstage frag\nok 1\nhwstatus 0\nmain 2\n0000 00000001 00000002\n0001 00000003 00000004\nsec 0\n",
            ),
            lines: vec![Attribution {
                line: 5,
                edit: Edit::Delete,
                own: vec![word(1, 2)],
                shared: vec![],
                compiled: true,
                log: None,
            }],
        };
        let left = unattributed(&profile);
        assert_eq!(left, vec![word(3, 4)]);
    }

    #[test]
    fn the_holders_of_a_word_are_named() {
        let profile = Profile {
            base: Output::default(),
            lines: vec![
                Attribution {
                    line: 5,
                    edit: Edit::Delete,
                    own: vec![word(1, 2)],
                    shared: vec![],
                    compiled: true,
                    log: None,
                },
                Attribution {
                    line: 6,
                    edit: Edit::Delete,
                    own: vec![],
                    shared: vec![word(1, 2)],
                    compiled: true,
                    log: None,
                },
            ],
        };
        assert_eq!(holders_of(&profile, &word(1, 2)), vec![5, 6]);
    }

    #[test]
    fn compiled_reads_the_header() {
        assert!(compiled(&output("ok 1\nhwstatus 0\n")));
        assert!(!compiled(&output("ok 0\nlog bad\n")));
        // A file with no header says nothing either way.
        assert!(!compiled(&output("name x\n")));
    }

    #[test]
    fn an_edit_says_how_it_was_done() {
        assert_eq!(Edit::Delete.label(), "deleted");
        assert_eq!(Edit::Neutralise.label(), "neutralised");
    }
}