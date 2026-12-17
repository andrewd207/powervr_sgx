// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! Reading the word lists out of a usse2c output file.
//!
//! A usse2c run leaves one `NAME.txt` per shader: header lines (`name`,
//! `stage`, `ok`, `hwstatus`, `log`), then the main program as a `main N`
//! line and `idx lo hi` rows, then the secondary update program the same
//! way (`sec N`), then libusc's parameter block (`param`) and the start of
//! its result block (`hdr`). This module pulls the two word lists and the
//! header facts out; everything else in the file is skipped.
//!
//! Only the words matter to the profiler. A word is one row of exactly three
//! fields whose last two are hex, so a `param` row -- which carries more --
//! is not one and is skipped.

use std::fs;
use std::path::Path;

/// One 64-bit instruction word, in the order the compiler stored it.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Word {
    /// The half stored first.
    pub low: u32,
    /// The half stored second.
    pub high: u32,
}

impl Word {
    /// Parse the two hex halves, with or without a `0x` prefix.
    pub fn parse(low: &str, high: &str) -> Result<Word, String> {
        Ok(Word {
            low: parse_hex(low, 8)?,
            high: parse_hex(high, 8)?,
        })
    }

    /// The instruction class, h27-31 -- the primary opcode.
    ///
    /// The class is the word's own top bits, a fact of the ISA layout that
    /// [usse2-isa.md](../../../docs/porting/cores/usse2-isa.md) records; the
    /// disassembler's `.word` lines quote the same value, so this reads the
    /// same number without decoding anything.
    pub fn class(self) -> u8 {
        (self.high >> 27) as u8 & 0x1f
    }

    /// The class as it prints in the report, `class 0x1c`.
    pub fn class_label(self) -> String {
        format!("0x{:02x}", self.class())
    }
}

/// Parse one hex half-word, allowing a `0x` prefix and up to `digits` digits.
fn parse_hex(text: &str, digits: u32) -> Result<u32, String> {
    let body = text
        .strip_prefix("0x")
        .or_else(|| strip_prefix_any(text, "0X"))
        .unwrap_or(text);
    if body.is_empty() || body.len() as u32 > digits {
        return Err(format!("'{text}' is not a {digits}-digit hex value"));
    }
    u32::from_str_radix(body, 16).map_err(|_| format!("'{text}' is not hex"))
}

/// Strip a prefix, spelled either way; `unwrap_or` keeps the text when it is
/// already the other spelling.
fn strip_prefix_any<'a>(text: &'a str, prefix: &str) -> Option<&'a str> {
    if text.len() >= prefix.len() && &text.as_bytes()[..prefix.len()] == prefix.as_bytes() {
        Some(&text[prefix.len()..])
    } else {
        None
    }
}

/// One program: the words, in the order the compiler listed them.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Program {
    /// The words, index order.
    pub words: Vec<Word>,
}

/// What one usse2c output file said about the shader itself.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Header {
    /// The shader's name, from the `name` line.
    pub name: Option<String>,
    /// Its stage: `frag` or `vert`.
    pub stage: Option<String>,
    /// Whether the compile succeeded (`ok`), when the file said.
    pub ok: Option<bool>,
    /// Whether libusc's hardware compile succeeded (`hwstatus` == 0).
    pub hw_ok: Option<bool>,
    /// The compile's info log, when it failed.
    pub log: Option<String>,
}

/// A whole usse2c output file: the header facts and the two programs.
#[derive(Clone, PartialEq, Eq, Debug, Default)]
pub struct Output {
    /// What the file's header lines said.
    pub header: Header,
    /// The main program.
    pub main: Program,
    /// The secondary update program.
    pub sec: Program,
}

impl Output {
    /// Read and parse one usse2c output file.
    pub fn load(path: &Path) -> Result<Output, String> {
        let text = fs::read_to_string(path)
            .map_err(|e| format!("cannot read {}: {e}", path.display()))?;
        Ok(parse(&text))
    }

    /// Every word of the file, main first, for the totals.
    pub fn all_words(&self) -> Vec<Word> {
        let mut words = self.main.words.clone();
        words.extend(self.sec.words.iter().copied());
        words
    }
}

/// Which section a `main`/`sec` row opens.
const MAIN: &str = "main";
const SECONDARY: &str = "sec";

/// The section a word row belongs to, by number: the borrows are separate.
const SECTION_MAIN: u8 = 0;
const SECTION_SECONDARY: u8 = 1;

/// Parse a usse2c output file's text.
///
/// A line is one of three shapes: a two-field header fact (`name demo`,
/// `ok 1`, `hwstatus 0`), a section marker (`main N`, `sec N`), or a three-
/// field word row (`idx lo hi`) whose last two fields are hex. The header
/// facts and the section markers are told apart from the word rows by their
/// field count, so a `log` line with a three-word message is still a header,
/// not a word.
pub fn parse(text: &str) -> Output {
    let mut out = Output::default();
    // Which program the word rows go into: nothing until a section marker
    // opens one. The two programs are collected separately so a word with no
    // section yet is skipped rather than guessed at.
    let mut into: Option<u8> = None;
    for line in text.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let fields: Vec<&str> = trimmed.split_whitespace().collect();
        match fields.len() {
            // A section marker: 'main N' or 'sec N'. The count is not
            // trusted -- the rows themselves decide how many words a program
            // has.
            2 if fields[0] == MAIN || fields[0] == SECONDARY => {
                into = Some(if fields[0] == MAIN {
                    SECTION_MAIN
                } else {
                    SECTION_SECONDARY
                });
            }
            // A word row: 'idx lo hi', three fields, the last two hex. It
            // belongs to the section the last marker opened; with no section
            // yet it is skipped.
            3 if into.is_some() => {
                if let (Some(section), Ok(word)) = (into, Word::parse(fields[1], fields[2])) {
                    let list = if section == SECTION_MAIN {
                        &mut out.main.words
                    } else {
                        &mut out.sec.words
                    };
                    list.push(word);
                }
            }
            // Everything else is a header line: a tag and the rest of it.
            _ => {
                if let Some(tag) = fields.first() {
                    let rest = fields[1..].join(" ");
                    match *tag {
                        "name" => out.header.name = Some(rest),
                        "stage" => out.header.stage = Some(rest),
                        "ok" => out.header.ok = (rest == "1").then_some(true).or(Some(false)),
                        "hwstatus" => {
                            out.header.hw_ok = (rest == "0").then_some(true).or(Some(false))
                        }
                        "log" => out.header.log = Some(rest),
                        _ => {}
                    }
                }
            }
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = "\
name demo
stage frag
ok 1
hwstatus 0
main 3
0000 5000010c 00a30186
0001 5040110c 00a30186
0002 a01d8002 40800c3e
sec 1
0000 00000000 f8000940
param 000 00020104 00000040 00000000
hdr 000 00000040 00000001
";

    #[test]
    fn a_file_splits_into_its_two_programs() {
        let out = parse(SAMPLE);
        assert_eq!(out.main.words.len(), 3);
        assert_eq!(out.sec.words.len(), 1);
        // The param and hdr rows are not words.
        assert_eq!(out.all_words().len(), 4);
    }

    #[test]
    fn the_header_facts_come_out() {
        let out = parse(SAMPLE);
        assert_eq!(out.header.name.as_deref(), Some("demo"));
        assert_eq!(out.header.stage.as_deref(), Some("frag"));
        assert_eq!(out.header.ok, Some(true));
        assert_eq!(out.header.hw_ok, Some(true));
    }

    #[test]
    fn a_failed_compile_says_so() {
        let text = "name demo\nstage frag\nok 0\nlog Compile failed.\n";
        let out = parse(text);
        assert_eq!(out.header.ok, Some(false));
        assert!(out.header.log.is_some());
        assert!(out.main.words.is_empty() && out.sec.words.is_empty());
    }

    #[test]
    fn a_word_with_no_section_is_not_guessed() {
        // A bare word list carries no main/sec marker, so nothing reads it.
        let out = parse("0000 5000010c 00a30186\n");
        assert!(out.main.words.is_empty());
    }

    #[test]
    fn a_class_is_the_words_top_bits() {
        // h27-31 of the high half: 0x5081000a >> 27 = 0x0a.
        let word = Word {
            low: 0,
            high: 0x5081_000a,
        };
        assert_eq!(word.class(), 0x0a);
        assert_eq!(word.class_label(), "0x0a");
        let word = Word {
            low: 0,
            high: 0x4080_0c3e,
        };
        assert_eq!(word.class(), 0x08);
    }

    #[test]
    fn a_word_parses_its_two_halves() {
        let word = Word::parse("e0000480", "5081000a").unwrap();
        assert_eq!(word.low, 0xe000_0480);
        assert_eq!(word.high, 0x5081_000a);
        assert!(Word::parse("zz", "5081000a").is_err());
    }
}