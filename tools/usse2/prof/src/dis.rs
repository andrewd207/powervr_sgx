// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Andrew Haines
//! Decoding words through the `usse2dis` disassembler, as an external program.
//!
//! The profiler does not decode words itself: it feeds each program's words
//! to `usse2dis` and reads back what it prints. The tool's output has one
//! line per input word, in three shapes:
//!
//! - `IDX  LOW HIGH  mnemonic arg=val, ...` -- a decoded word;
//! - `.word LOW HIGH ; class 0xNN` -- a word no definition matched;
//! - `; N unknown words, resync at ...` -- a summary line closing a run.
//!
//! The summaries are the only lines that are not a word, and they are the
//! only ones starting with `;`, so the parser below drops them and keeps one
//! mnemonic (or `None`) per input word, in order.
//!
//! The disassembler reads `IDX LOW HIGH` lines and skips everything else, so
//! the words are fed through standard input with their own indices. The
//! definitions file is passed with `--defs`, since the disassembler does not
//! know where the profiler's copy lives.

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};

use crate::words::Word;

/// Where the disassembler and its definitions live.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Dis {
    /// The usse2dis binary.
    pub bin: PathBuf,
    /// The definitions file.
    pub defs: PathBuf,
}

/// The mnemonic of one word, or `None` when no definition matched it.
pub type Mnemonics = Vec<Option<String>>;

impl Dis {
    /// Decode a whole program, one mnemonic per word, in the input's order.
    ///
    /// A failure to run the tool, or output that does not line up with the
    /// input, is an error: the counts would be wrong without saying so.
    pub fn decode(&self, words: &[Word]) -> Result<Mnemonics, String> {
        let mut child = Command::new(&self.bin)
            .arg("--defs")
            .arg(&self.defs)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|e| format!("cannot run {}: {e}", self.bin.display()))?;
        {
            let mut stdin = child
                .stdin
                .take()
                .ok_or_else(|| "cannot open the disassembler's stdin".to_string())?;
            // One indexed line per word; usse2dis reads these and skips
            // anything else.
            for (idx, word) in words.iter().enumerate() {
                writeln!(stdin, "{idx:04x} {:08x} {:08x}", word.low, word.high)
                    .map_err(|e| format!("cannot write to the disassembler: {e}"))?;
            }
        }
        let out = child
            .wait_with_output()
            .map_err(|e| format!("cannot wait for the disassembler: {e}"))?;
        if !out.status.success() {
            let msg = String::from_utf8_lossy(&out.stderr);
            return Err(format!(
                "{} failed ({}): {}",
                self.bin.display(),
                out.status,
                msg.trim()
            ));
        }
        let text = String::from_utf8_lossy(&out.stdout).into_owned();
        parse(&text, words.len())
    }
}

/// Read the disassembler's text back into one mnemonic per input word.
///
/// A line that is not a word -- a `;` summary -- is dropped; a `.word`
/// carries no mnemonic. The result must hold exactly one entry per input
/// word, in order, or the output did not come from this input and the error
/// says so.
fn parse(text: &str, n_words: usize) -> Result<Mnemonics, String> {
    let mut out: Mnemonics = Vec::new();
    for (lineno, raw) in text.lines().enumerate() {
        let trimmed = raw.trim();
        if trimmed.is_empty() {
            continue;
        }
        // A summary line closes a run of unknown words; it is not a word.
        if trimmed.starts_with(';') {
            continue;
        }
        let mnemonic = if trimmed.starts_with(".word") {
            // `.word LOW HIGH ; class 0xNN`: no definition matched, so the
            // word has no mnemonic. Its class is the word's own top bits,
            // which words.rs reads without decoding anything.
            None
        } else {
            // `IDX  LOW HIGH  mnemonic args...`: the mnemonic is the fourth
            // field. Arguments follow but are not needed here.
            let mut fields = trimmed.split_whitespace();
            match (fields.next(), fields.next(), fields.next(), fields.next()) {
                (Some(_idx), Some(_low), Some(_high), Some(mnemonic)) => {
                    Some(mnemonic.to_string())
                }
                _ => {
                    return Err(format!(
                        "line {}: does not look like a disassembly: {trimmed}",
                        lineno + 1
                    ));
                }
            }
        };
        out.push(mnemonic);
    }
    if out.len() != n_words {
        return Err(format!(
            "the disassembler returned {} words for {} input words",
            out.len(),
            n_words
        ));
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_decoded_line_yields_its_mnemonic() {
        let text = "0000  e0000480 5081000a  or pa0~, sa9~, #0~\n";
        let out = parse(text, 1).unwrap();
        assert_eq!(out, vec![Some("or".to_string())]);
    }

    #[test]
    fn an_unknown_word_carries_no_mnemonic() {
        let text = ".word a1491105 10a00086 ; class 0x02\n";
        let out = parse(text, 1).unwrap();
        assert_eq!(out, vec![None]);
    }

    #[test]
    fn a_resync_summary_is_not_a_word() {
        let text = "; 2 unknown words, resync at IDX 0002 pck\n";
        let out = parse(text, 0).unwrap();
        assert!(out.is_empty());
    }

    #[test]
    fn summaries_are_dropped_and_words_kept_in_order() {
        let text = "\
0000  00000000 f8000140  nop
.word aaaa0000 bbbb0000 ; class 0x01
; 1 unknown words, resync at IDX 0002 or
0002  e0000480 5081000a  or
";
        let out = parse(text, 3).unwrap();
        assert_eq!(out.len(), 3);
        assert_eq!(out[0].as_deref(), Some("nop"));
        assert_eq!(out[1], None);
        assert_eq!(out[2].as_deref(), Some("or"));
    }

    #[test]
    fn a_wrong_line_count_is_an_error() {
        let text = "0000  00000000 f8000140  nop\n";
        assert!(parse(text, 2).is_err());
    }

    #[test]
    fn a_line_that_is_not_a_word_is_an_error() {
        let text = "garbage line\n";
        assert!(parse(text, 1).is_err());
    }

    #[test]
    fn a_mnemonic_with_no_arguments_is_still_read() {
        // `nop` prints with no args, so the line holds exactly four fields.
        let text = "0000  00000000 f8000140  nop\n";
        let out = parse(text, 1).unwrap();
        assert_eq!(out[0].as_deref(), Some("nop"));
    }

    #[test]
    fn an_empty_program_decodes_to_nothing() {
        let out = parse("", 0).unwrap();
        assert!(out.is_empty());
    }
}