// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! The cost model: what one instruction word is worth in cycles.
//!
//! The hardware's timing is not in this repository, so every number here is a
//! guess and the file says so. The model is a text file of
//! `MNEMONIC_OR_CLASS CYCLES # note` lines, shipped as `usse2.cost` beside
//! the tool, so a reader can change a value without rebuilding.
//!
//! A mnemonic names one form; a class names every word whose h27-31 is that
//! class, written `class 0x1c`. The first matching line wins, mnemonic
//! before class, so a form may be priced differently from the class it sits
//! in. Nothing that matches no line costs the default, which is 1 -- one word
//! per cycle -- until the file is edited.

use std::collections::BTreeMap;
use std::fs;
use std::path::Path;

/// The cost of a word no line of the model names.
pub const DEFAULT_CYCLES: u32 = 1;

/// One line of the cost file.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Cost {
    /// The mnemonic or `class 0xNN` it names.
    pub key: String,
    /// The cycles the line gives.
    pub cycles: u32,
    /// The line's note, which says whether the number is a guess.
    pub note: String,
}

/// The whole cost model.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Model {
    /// The lines, in file order; the first match wins.
    pub lines: Vec<Cost>,
    /// The same lines, keyed for a quick lookup.
    pub by_key: BTreeMap<String, u32>,
}

impl Model {
    /// Read and parse a cost file.
    pub fn load(path: &Path) -> Result<Model, String> {
        let text = fs::read_to_string(path)
            .map_err(|e| format!("cannot read {}: {e}", path.display()))?;
        Model::parse(&text)
    }

    /// Parse a cost file's text.
    ///
    /// A line is `KEY CYCLES # note`, where the key is one word or a class
    /// written `class 0xNN` -- two words, so the class's number is the last
    /// token and everything before it is the key. `#` and everything after it
    /// is the note, and a line with no note is read as one with an empty
    /// note. A blank line or a line starting with `#` is a comment.
    pub fn parse(text: &str) -> Result<Model, String> {
        let mut model = Model::default();
        for (i, raw) in text.lines().enumerate() {
            let trimmed = raw.trim();
            if trimmed.is_empty() || trimmed.starts_with('#') {
                continue;
            }
            // The note is everything from the first '#'.
            let (body, note) = match trimmed.split_once('#') {
                Some((body, note)) => (body.trim(), note.trim().to_string()),
                None => (trimmed, String::new()),
            };
            let mut words: Vec<&str> = body.split_whitespace().collect();
            if words.len() < 2 {
                return Err(format!("line {}: a cost line has no cycle count", i + 1));
            }
            // The cycles are the last token; a class key ends in its number.
            let cycles_token = words.pop().unwrap();
            let key = words.join(" ");
            let cycles: u32 = cycles_token.parse().map_err(|_| {
                format!("line {}: {key} has a bad cycle count", i + 1)
            })?;
            if key.is_empty() {
                return Err(format!("line {}: a cost line has no key", i + 1));
            }
            // The first line naming a key wins, so a later one is dropped.
            model.by_key.entry(key.clone()).or_insert(cycles);
            model.lines.push(Cost { key, cycles, note });
        }
        Ok(model)
    }

    /// The model's default file, written out.
    ///
    /// Every number is a guess and every one is 1: the SGX544's timing is not
    /// in this repository, so this is the flat "one word, one cycle" estimate
    /// the reader is meant to refine. The classes listed are the ones the
    /// corpus holds, each priced as a single word.
    pub const DEFAULT: &'static str = "\
# usse2.cost -- what one instruction word costs, in cycles.
#
# One line per entry:
#
#   MNEMONIC_OR_CLASS CYCLES # note
#
# A key is a mnemonic from usse2.def, or a whole class written 'class 0xNN'.
# The first line naming a key wins, so a form may be priced differently from
# the class it sits in. A word no line names costs the default, 1.
#
# EVERY NUMBER BELOW IS A GUESS. The hardware's timing is not in this
# repository and none of these values was measured. They are the flat
# 'one word, one cycle' estimate; raise the dearer forms (a texture read, a
# transcendental) when you have a reason to.

# The default, for a word no line names.
default 1 # guess: one word, one cycle

# The classes the corpus holds, each priced as a single word.
class 0x01 1 # guess
class 0x02 1 # guess
class 0x03 1 # guess: a dot product
class 0x06 1 # guess: a scalar function
class 0x07 1 # guess
class 0x08 1 # guess: the colour pack
class 0x09 1 # guess: a test
class 0x0a 1 # guess: an ALU word
class 0x0f 1 # guess: a test mask
class 0x1c 1 # guess: a texture read -- raise this
class 0x1d 1 # guess: a load
class 0x1e 1 # guess: a store
class 0x1f 1 # guess: nop, branch, limm
";

    /// The cost of one word, by mnemonic then class.
    pub fn cost_of(&self, mnemonic: Option<&str>, class: u8) -> u32 {
        if let Some(name) = mnemonic {
            if let Some(cycles) = self.by_key.get(name) {
                return *cycles;
            }
        }
        let class_key = format!("class 0x{:02x}", class);
        if let Some(cycles) = self.by_key.get(&class_key) {
            return *cycles;
        }
        self.by_key
            .get("default")
            .copied()
            .unwrap_or(DEFAULT_CYCLES)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_cost_line_is_read() {
        let model = Model::parse("fma 2 # guess: a pair\n").unwrap();
        assert_eq!(model.cost_of(Some("fma"), 0x00), 2);
    }

    #[test]
    fn a_class_line_is_read() {
        let model = Model::parse("class 0x1c 4 # guess\n").unwrap();
        assert_eq!(model.cost_of(Some("smp"), 0x1c), 4);
        // A mnemonic the model does not name falls through to its class.
        assert_eq!(model.cost_of(None, 0x1c), 4);
    }

    #[test]
    fn the_mnemonic_wins_over_the_class() {
        let model = Model::parse("class 0x06 3\nfrcp 1\n").unwrap();
        assert_eq!(model.cost_of(Some("frcp"), 0x06), 1);
        assert_eq!(model.cost_of(Some("other"), 0x06), 3);
    }

    #[test]
    fn a_word_no_line_names_costs_the_default() {
        let model = Model::parse("").unwrap();
        assert_eq!(model.cost_of(None, 0x1c), DEFAULT_CYCLES);
        let model = Model::parse("default 2 # guess\n").unwrap();
        assert_eq!(model.cost_of(Some("nothing"), 0x1c), 2);
    }

    #[test]
    fn the_first_line_for_a_key_wins() {
        let model = Model::parse("fma 2\nfma 5\n").unwrap();
        assert_eq!(model.cost_of(Some("fma"), 0x00), 2);
    }

    #[test]
    fn a_bad_line_is_named() {
        // No cycles at all.
        assert!(Model::parse("fma\n").is_err());
        // The cycles are not a number.
        assert!(Model::parse("fma two\n").is_err());
        // A key of nothing but the cycles.
        assert!(Model::parse("2\n").is_err());
        // A key with a note but no cycle count is still malformed: the
        // format is KEY CYCLES [# note].
        assert!(Model::parse("2 # odd\n").is_err());
    }

    #[test]
    fn a_line_with_a_note_parses() {
        let model = Model::parse("fma 2 # a pair\n").unwrap();
        assert_eq!(model.lines.len(), 1);
        assert_eq!(model.lines[0].note, "a pair");
    }

    #[test]
    fn a_comment_is_skipped() {
        let model = Model::parse("# a comment\n\nfma 1\n").unwrap();
        assert_eq!(model.lines.len(), 1);
    }

    #[test]
    fn the_default_file_parses_and_is_one_per_word() {
        let model = Model::parse(Model::DEFAULT).unwrap();
        // The default and the classes the corpus holds are all 1.
        assert_eq!(model.cost_of(None, 0x1c), 1);
        assert_eq!(model.cost_of(Some("nothing"), 0x00), 1);
        assert_eq!(model.cost_of(None, 0x0a), 1);
    }

    #[test]
    fn every_line_of_the_default_is_marked_a_guess() {
        let model = Model::parse(Model::DEFAULT).unwrap();
        for line in &model.lines {
            assert!(
                line.note.contains("guess"),
                "'{}' has no guess marker: '{}'",
                line.key,
                line.note
            );
        }
    }
}